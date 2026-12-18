#include <SDL3/SDL_events.h>
#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_keycode.h>
#include <SDL3/SDL_mouse.h>
#include <SDL3/SDL_platform.h>
#include <SDL3/SDL_stdinc.h>
#include <SDL3/SDL_timer.h>
#include <SDL3/SDL_video.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "fake_port.h"
#include "fake_sample_source.h"
#include "gpu_test_environment.h"
#include "lux/desktop_ui/desktop_ui.h"
#include "lux/desktop_ui/desktop_window.h"
#include "lux/desktop_ui/desktop_window_access.h"
#include "lux/desktop_ui/draw_list.h"
#include "lux/desktop_ui/layout.h"
#include "lux/desktop_ui/style.h"
#include "penumbra/desktop/caption_preferences.h"
#include "penumbra/desktop/desktop_port.h"
#include "penumbra/desktop/desktop_window_control.h"
#include "penumbra/desktop/video/presenter_selection.h"
#include "penumbra/desktop/video/sdl_session.h"
#include "penumbra/desktop/video/window_presenter.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"
#include "player_fixture.h"
#include "test_frames.h"
#include "umbra/base/error_catalogue.h"
#include "umbra/base/test_support/fake_tick_clock.h"
#include "umbra/base/time_ticks.h"
#include "umbra/pipeline/cmcd_options.h"
#include "umbra/pipeline/sample_source.h"
#include "umbra/player/observability.h"
#include "umbra/player/player.h"
#include "umbra/player/player_access.h"
#include "umbra/player/settings_access.h"
#include "umbra/player/source_router.h"
#include "umbra/player/text_track.h"
#include "umbra/settings/store.h"
#include "umbra/ui/driver.h"
#include "umbra/ui/input.h"
#include "umbra/ui/state.h"
#include "umbra/ui/types.h"
#include "umbra/ui/view_model.h"

#ifdef __APPLE__
#include <CoreFoundation/CFNotificationCenter.h>
#include <MacTypes.h>
#include <MediaAccessibility/MACaptionAppearance.h>

#include <atomic>
#include <mutex>

#include "absl/strings/str_cat.h"
#include "penumbra/desktop/caption_preferences_mac.h"
#include "penumbra/desktop/video/presenter.h"
#endif

namespace lux::desktop_ui {
namespace {

void KeepOnTop() {
  int count = 0;
  SDL_Window** const windows = SDL_GetWindows(&count);
  if (windows == nullptr) {
    return;
  }
  for (SDL_Window* const window :
       std::span<SDL_Window* const>(windows, static_cast<std::size_t>(count))) {
    SDL_SetWindowAlwaysOnTop(window, true);
    SDL_RaiseWindow(window);
  }
  SDL_free(static_cast<void*>(windows));
}

SDL_Window* OnlyWindow() {
  int count = 0;
  const std::unique_ptr<SDL_Window*, void (*)(void*)> windows(
      SDL_GetWindows(&count), &SDL_free);
  return windows != nullptr && count == 1 ? *windows : nullptr;
}

class DesktopWindowLifetimeTest : public ::testing::Test {
 protected:
  void SetUp() override {
    if (std::string_view(SDL_GetPlatform()) == "Linux") {
      SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
    }
    penumbra::desktop::DesktopPortOptions port_options;
    port_options.presenter_preference = preference_;
    auto port = penumbra::desktop::CreatePort(std::move(port_options));
    ASSERT_TRUE(port.ok()) << port.status();
    umbra::player::PlayerOptions options;
    options.post_task = [this](std::function<void()> task,
                               std::chrono::microseconds delay) {
      tasks_.push_back(
          {.due = clock_.NowTicks() + absl::Microseconds(delay.count()),
           .run = std::move(task)});
    };
    options.trace_sink = [this](const umbra::player::TraceRecord& record) {
      traces_.push_back(record.name);
    };
    options.runs_on_sequence = [this] { return on_sequence_; };
    player_ = umbra::player::internal::PlayerAccess::CreateWithPort(
        std::move(options), std::move(*port));
    ASSERT_NE(player_, nullptr);
    port_ = umbra::player::internal::PlayerAccess::GetPort(*player_);
    window_ = internal::DesktopWindowAccess::Create(*player_, {}, clock_);
    if (window_ == nullptr) {
      if (penumbra::desktop::testing::GpuRequired()) {
        FAIL() << "Desktop window unavailable";
      }
      GTEST_SKIP() << "Desktop window unavailable";
    }
  }

  std::unique_ptr<penumbra::VideoSink> CreateSink() {
    auto sink = port_->CreateVideoSink(penumbra::OutputMode::kTexture);
    if (!sink.ok()) {
      if (penumbra::desktop::testing::GpuRequired()) {
        ADD_FAILURE() << sink.status();
      }
      return nullptr;
    }
    return std::move(*sink);
  }

  bool WaitUntilOnScreen() {
    SDL_Window* const window = OnlyWindow();
    constexpr std::uint64_t kVisibilityTimeoutNs = 2'000'000'000;
    const std::uint64_t deadline = SDL_GetTicksNS() + kVisibilityTimeoutNs;
    do {
      if (!window_->PumpEvents()) {
        return false;
      }
    } while (!penumbra::desktop::IsWindowOnScreen(window) &&
             SDL_GetTicksNS() < deadline);
    return penumbra::desktop::IsWindowOnScreen(window);
  }

  void RunPendingTasks() {
    for (;;) {
      const auto due = std::ranges::find_if(tasks_, [this](const Task& task) {
        return task.due <= clock_.NowTicks();
      });
      if (due == tasks_.end()) {
        return;
      }
      const std::function<void()> run = std::move(due->run);
      tasks_.erase(due);
      run();
    }
  }

  void PressRight() {
    SDL_Event event{};
    event.type = SDL_EVENT_KEY_DOWN;
    event.key.key = SDLK_RIGHT;
    event.key.down = true;
    ASSERT_TRUE(SDL_PushEvent(&event));
    ASSERT_TRUE(window_->PumpEvents());
    static_cast<void>(window_->RenderFrame());
  }

  struct Task {
    umbra::base::TimeTicks due;
    std::function<void()> run;
  };

  penumbra::desktop::PresenterPreference preference_ =
      penumbra::desktop::PresenterPreference::kSdlGpu;
  umbra::base::FakeTickClock clock_;
  std::vector<Task> tasks_;
  std::vector<std::string> traces_;
  std::unique_ptr<umbra::player::Player> player_;
  std::shared_ptr<penumbra::Port> port_;
  std::unique_ptr<DesktopWindow> window_;
  bool on_sequence_ = true;
};

TEST_F(DesktopWindowLifetimeTest, SinkReleaseClearsUiAndAllowsRecreation) {
  auto sink = CreateSink();
  if (sink == nullptr) {
    GTEST_SKIP() << "Windowed GPU presenter unavailable";
  }
  static_cast<void>(window_->RenderFrame());
  EXPECT_TRUE(sink->Stop().ok());
  EXPECT_FALSE(window_->RenderFrame());
  sink.reset();
  for (int i = 0; i < 2; ++i) {
    sink = CreateSink();
    ASSERT_NE(sink, nullptr);
    static_cast<void>(window_->RenderFrame());
    sink.reset();
    EXPECT_FALSE(window_->RenderFrame());
    SDL_Event event{};
    event.type = SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED;
    ASSERT_TRUE(SDL_PushEvent(&event));
    EXPECT_TRUE(window_->PumpEvents());
  }
}

TEST_F(DesktopWindowLifetimeTest, CueListenerCanDestroyWindowDuringFrame) {
  auto sink = CreateSink();
  if (sink == nullptr) {
    GTEST_SKIP() << "Windowed GPU presenter unavailable";
  }
  auto track = player_->AddTextTrack(umbra::player::TextTrackKind::kCaptions,
                                     "captions", "en");
  umbra::player::TextCue cue;
  cue.id = 1;
  cue.start_time = 0;
  cue.end_time = 1;
  ASSERT_TRUE(track->AddCue(std::move(cue)));
  track->set_mode(umbra::player::TextTrackMode::kShowing);
  ASSERT_EQ(track->active_cues().size(), 1U);
  track->Update(2);
  ASSERT_TRUE(track->active_cues().empty());
  int callbacks = 0;
  auto subscription = track->AddCueChangeListener([&] {
    ++callbacks;
    window_.reset();
  });
  DesktopWindow* window = window_.get();
  EXPECT_FALSE(window->RenderFrame());
  EXPECT_EQ(callbacks, 1);
  EXPECT_EQ(window_, nullptr);
  EXPECT_TRUE(subscription.active());
}

TEST_F(DesktopWindowLifetimeTest, DetachKeepsLiveSinkWindowAndIgnoresOldSink) {
  auto old_sink = CreateSink();
  if (old_sink == nullptr) {
    GTEST_SKIP() << "Windowed GPU presenter unavailable";
  }
  EXPECT_EQ(DesktopWindow::Create(*player_), nullptr);
  window_.reset();
  EXPECT_FALSE(port_->CreateVideoSink(penumbra::OutputMode::kTexture).ok());
  window_ = DesktopWindow::Create(*player_);
  ASSERT_NE(window_, nullptr);
  auto new_sink = CreateSink();
  ASSERT_NE(new_sink, nullptr);
  old_sink.reset();
  static_cast<void>(window_->RenderFrame());
  EXPECT_TRUE(new_sink->Stop().ok());
  EXPECT_FALSE(window_->RenderFrame());
}

TEST_F(DesktopWindowLifetimeTest, SinkReleaseNotifiesAndDetachRetainsWindow) {
  window_.reset();
  struct Lifetime {
    std::unique_ptr<penumbra::desktop::SdlVideoSession> session;
    std::unique_ptr<penumbra::desktop::SdlWindow> window;
  };
  auto session = penumbra::desktop::SdlVideoSession::Create(
      penumbra::desktop::SessionMode::kWindowed);
  ASSERT_TRUE(session.ok()) << session.status();
  auto window = penumbra::desktop::SdlWindow::Create(
      **session, "Test", {.width = 320, .height = 180});
  ASSERT_TRUE(window.ok()) << window.status();
  auto lifetime = std::make_shared<Lifetime>(
      Lifetime{.session = std::move(*session), .window = std::move(*window)});
  const std::weak_ptr<Lifetime> weak = lifetime;
  auto* control = penumbra::desktop::GetDesktopWindowControl(*port_);
  ASSERT_NE(control, nullptr);
  class Observer final : public penumbra::desktop::DesktopWindowObserver {
   public:
    void PresenterAttached([[maybe_unused]] penumbra::desktop::WindowPresenter&
                               presenter) override {
      ++attachments;
    }
    void PresenterReleased() noexcept override { ++releases; }

    int attachments = 0;
    int releases = 0;
  } observer;
  ASSERT_TRUE(
      control->AttachWindow(lifetime->window->get(), lifetime, observer));
  auto sink = CreateSink();
  if (sink == nullptr) {
    GTEST_SKIP() << "Windowed GPU presenter unavailable";
  }
  EXPECT_EQ(observer.attachments, 1);
  EXPECT_EQ(observer.releases, 0);
  ASSERT_TRUE(sink->Stop().ok());
  EXPECT_EQ(observer.releases, 1);
  sink.reset();
  EXPECT_EQ(observer.releases, 1);
  sink = CreateSink();
  ASSERT_NE(sink, nullptr);
  EXPECT_EQ(observer.attachments, 2);
  control->DetachWindow(lifetime->window->get());
  lifetime.reset();
  EXPECT_FALSE(weak.expired());
  sink.reset();
  EXPECT_EQ(observer.releases, 1);
  EXPECT_TRUE(weak.expired());
}

TEST_F(DesktopWindowLifetimeTest, PlayerMayBeDestroyedBeforeWindow) {
  auto sink = CreateSink();
  if (sink == nullptr) {
    GTEST_SKIP() << "Windowed GPU presenter unavailable";
  }
  player_.reset();
  window_.reset();
  EXPECT_FALSE(port_->CreateVideoSink(penumbra::OutputMode::kTexture).ok());
  sink.reset();
}

TEST_F(DesktopWindowLifetimeTest, KeyboardMuteControlsPlayer) {
  auto sink = CreateSink();
  if (sink == nullptr) {
    GTEST_SKIP() << "Windowed GPU presenter unavailable";
  }
  static_cast<void>(window_->RenderFrame());
  ASSERT_FALSE(player_->muted());

  SDL_Event event{};
  event.type = SDL_EVENT_KEY_DOWN;
  event.key.key = SDLK_M;
  event.key.down = true;
  ASSERT_TRUE(SDL_PushEvent(&event));
  ASSERT_TRUE(window_->PumpEvents());
  EXPECT_TRUE(player_->muted());

  ASSERT_TRUE(SDL_PushEvent(&event));
  ASSERT_TRUE(window_->PumpEvents());
  EXPECT_FALSE(player_->muted());
}

TEST_F(DesktopWindowLifetimeTest, KeyboardCCyclesCaptions) {
  auto sink = CreateSink();
  if (sink == nullptr) {
    GTEST_SKIP() << "Windowed GPU presenter unavailable";
  }
  auto track = player_->AddTextTrack(umbra::player::TextTrackKind::kCaptions,
                                     "English captions", "en");
  static_cast<void>(window_->RenderFrame());
  using umbra::player::TextTrackMode;
  ASSERT_EQ(track->mode(), TextTrackMode::kDisabled);

  SDL_Event event{};
  event.type = SDL_EVENT_KEY_DOWN;
  event.key.key = SDLK_C;
  event.key.down = true;
  ASSERT_TRUE(SDL_PushEvent(&event));
  ASSERT_TRUE(window_->PumpEvents());
  EXPECT_EQ(track->mode(), TextTrackMode::kShowing);

  ASSERT_TRUE(SDL_PushEvent(&event));
  ASSERT_TRUE(window_->PumpEvents());
  EXPECT_EQ(track->mode(), TextTrackMode::kDisabled);
}

TEST_F(DesktopWindowLifetimeTest, RefreshesShowingCuesAndUserPreferences) {
  auto sink = CreateSink();
  if (sink == nullptr) {
    GTEST_SKIP() << "Windowed GPU presenter unavailable";
  }
  class FrameSource final : public penumbra::VideoFrameSource {
   public:
    std::optional<penumbra::DecodedVideoFrame> TakeDueFrame(
        penumbra::MediaTime time) noexcept override {
      last_time = time;
      ++calls;
      return std::nullopt;
    }
    penumbra::MediaTime last_time = penumbra::MediaTime::Unknown();
    int calls = 0;
  };
  auto frames = std::make_shared<FrameSource>();
  ASSERT_TRUE(sink->Start(frames).ok());
  KeepOnTop();
  if (!WaitUntilOnScreen()) {
    GTEST_SKIP() << "The test window is covered";
  }
  auto track = player_->AddTextTrack(umbra::player::TextTrackKind::kCaptions,
                                     "captions", "en");
  umbra::player::TextCue cue;
  cue.id = 1;
  cue.start_time = 0;
  cue.end_time = 10;
  umbra::player::StyledTextRun run;
  run.text = "A";
  run.font_size = 20;
  cue.runs.push_back(run);
  ASSERT_TRUE(track->AddCue(cue));
  track->set_mode(umbra::player::TextTrackMode::kShowing);
  ASSERT_TRUE(umbra::player::internal::SettingsAccess::SetUserFromString(
                  player_->settings(), "text.font_size_percent", "200")
                  .ok());
  ASSERT_TRUE(umbra::player::internal::SettingsAccess::SetUserFromString(
                  player_->settings(), "text.text_colour", "#00FF80")
                  .ok());
  const auto has_caption = [this] {
    const auto* list = internal::DesktopWindowAccess::DrawCommands(*window_);
    if (list == nullptr) {
      return false;
    }
    for (const auto& command : list->Commands()) {
      const auto* glyph = std::get_if<GlyphCommand>(&command);
      if (glyph != nullptr && glyph->font_size == 40 && glyph->color.red == 0 &&
          glyph->color.green == 1 && glyph->color.blue == 128.0F / 255.0F) {
        return true;
      }
    }
    return false;
  };
  static_cast<void>(window_->RenderFrame());
  static_cast<void>(window_->RenderFrame());
  EXPECT_EQ(frames->calls, 2);
  EXPECT_EQ(frames->last_time, penumbra::MediaTime::Zero());
  on_sequence_ = false;
  EXPECT_FALSE(window_->RenderFrame());
  EXPECT_EQ(frames->calls, 2);
  on_sequence_ = true;
  EXPECT_TRUE(has_caption());
  ASSERT_TRUE(umbra::player::internal::SettingsAccess::SetUserFromString(
                  player_->settings(), "text.enabled", "false")
                  .ok());
  static_cast<void>(window_->RenderFrame());
  EXPECT_FALSE(has_caption());
  ASSERT_TRUE(umbra::player::internal::SettingsAccess::SetUserFromString(
                  player_->settings(), "text.enabled", "true")
                  .ok());
  static_cast<void>(window_->RenderFrame());
  EXPECT_TRUE(has_caption());
  track->set_mode(umbra::player::TextTrackMode::kHidden);
  static_cast<void>(window_->RenderFrame());
  EXPECT_FALSE(has_caption());
  track->set_mode(umbra::player::TextTrackMode::kShowing);
  sink.reset();
  EXPECT_FALSE(window_->RenderFrame());
  sink = CreateSink();
  ASSERT_NE(sink, nullptr);
  ASSERT_TRUE(sink->Start(frames).ok());
  static_cast<void>(window_->RenderFrame());
  static_cast<void>(window_->RenderFrame());
  EXPECT_TRUE(has_caption());
}

TEST_F(DesktopWindowLifetimeTest, KeyboardVolumeControlsPlayer) {
  auto sink = CreateSink();
  if (sink == nullptr) {
    GTEST_SKIP() << "Windowed GPU presenter unavailable";
  }
  static_cast<void>(window_->RenderFrame());
  ASSERT_DOUBLE_EQ(player_->volume(), 1.0);

  SDL_Event event{};
  event.type = SDL_EVENT_KEY_DOWN;
  event.key.key = SDLK_DOWN;
  event.key.down = true;
  ASSERT_TRUE(SDL_PushEvent(&event));
  ASSERT_TRUE(window_->PumpEvents());
  EXPECT_LT(player_->volume(), 1.0);
  const double lowered = player_->volume();

  event.key.key = SDLK_UP;
  ASSERT_TRUE(SDL_PushEvent(&event));
  ASSERT_TRUE(window_->PumpEvents());
  EXPECT_GT(player_->volume(), lowered);
  EXPECT_DOUBLE_EQ(player_->volume(), 1.0);
}

TEST_F(DesktopWindowLifetimeTest,
       KeyboardSeekFollowsTheDefaultSeekModeSetting) {
  auto sink = CreateSink();
  if (sink == nullptr) {
    GTEST_SKIP() << "Windowed GPU presenter unavailable";
  }
  ASSERT_FALSE(player_->settings().Set("observability.trace.categories",
                                       std::vector<std::string>{"player"}));
  RunPendingTasks();
  static_cast<void>(window_->RenderFrame());
  umbra::ui::UiDriver& driver = internal::DesktopWindowAccess::Driver(*window_);
  driver.Dispatch(umbra::ui::Input{umbra::ui::LoadStarted{}});
  driver.Dispatch(umbra::ui::Input{
      umbra::ui::DurationChanged{.duration_us = 600'000'000, .live = false}});
  driver.Dispatch(umbra::ui::Input{umbra::ui::CanPlay{}});
  driver.Dispatch(umbra::ui::Input{umbra::ui::PlaybackStarted{}});

  PressRight();
  EXPECT_EQ(std::count(traces_.begin(), traces_.end(), "player.seek"), 1);
  EXPECT_EQ(std::count(traces_.begin(), traces_.end(), "player.fast_seek"), 0);

  ASSERT_FALSE(player_->settings().Set("playback.seek.default_mode",
                                       std::string("fast")));
  RunPendingTasks();
  traces_.clear();
  PressRight();
  EXPECT_EQ(std::count(traces_.begin(), traces_.end(), "player.fast_seek"), 1);
  EXPECT_EQ(std::count(traces_.begin(), traces_.end(), "player.seek"), 0);

  ASSERT_FALSE(player_->settings().Set("playback.seek.default_mode",
                                       std::string("accurate")));
  RunPendingTasks();
  traces_.clear();
  PressRight();
  EXPECT_EQ(std::count(traces_.begin(), traces_.end(), "player.seek"), 1);
  EXPECT_EQ(std::count(traces_.begin(), traces_.end(), "player.fast_seek"), 0);
}

TEST_F(DesktopWindowLifetimeTest, TheMotionSettingReachesTheNextFrame) {
  auto sink = CreateSink();
  if (sink == nullptr) {
    GTEST_SKIP() << "Windowed GPU presenter unavailable";
  }
  const auto fade_us = [this] {
    const DesktopUi* ui = internal::DesktopWindowAccess::Ui(*window_);
    return ui == nullptr ? -1 : StyleOf(ui->Tokens()).fade_us;
  };
  ASSERT_FALSE(
      player_->settings().Set("ui.motion.reduce", std::string("always")));
  RunPendingTasks();
  static_cast<void>(window_->RenderFrame());
  EXPECT_EQ(fade_us(), 0);

  ASSERT_FALSE(
      player_->settings().Set("ui.motion.reduce", std::string("never")));
  RunPendingTasks();
  static_cast<void>(window_->RenderFrame());
  EXPECT_GT(fade_us(), 0);
}

SDL_Event MouseButton(SDL_EventType type, float x, float y) {
  SDL_MouseButtonEvent button{};
  button.type = type;
  button.button = SDL_BUTTON_LEFT;
  button.down = type == SDL_EVENT_MOUSE_BUTTON_DOWN;
  button.clicks = 1;
  button.x = x;
  button.y = y;
  SDL_Event event{};
  std::memcpy(&event, &button, sizeof(button));
  return event;
}

SDL_Event MouseMotion(float x, float y) {
  SDL_MouseMotionEvent motion{};
  motion.type = SDL_EVENT_MOUSE_MOTION;
  motion.x = x;
  motion.y = y;
  SDL_Event event{};
  std::memcpy(&event, &motion, sizeof(motion));
  return event;
}

class DesktopWindowSeekTest : public umbra::player::test::PlayerFixture {
 protected:
  void SetUp() override { SetUpWithCaptionAppearance(nullptr); }

  void SetUpWithCaptionAppearance(
      std::unique_ptr<penumbra::desktop::CaptionAppearanceSource> appearance) {
    if (std::string_view(SDL_GetPlatform()) == "Linux") {
      SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
    }
    auto port = penumbra::desktop::CreatePort({}, std::move(appearance));
    ASSERT_TRUE(port.ok()) << port.status();
    desktop_port_ = std::move(*port);
    Do([this] { player_ = MakePlayer(); });
    ASSERT_NE(player_, nullptr);
    Do([this] {
      ASSERT_FALSE(player_->settings()
                       .Set("buffer.start_threshold_ms", std::int64_t{200})
                       .has_value());
      ASSERT_FALSE(player_->settings()
                       .Set("buffer.rebuffer_threshold_ms", std::int64_t{200})
                       .has_value());
    });
    Do([this] {
      window_ =
          internal::DesktopWindowAccess::Create(*player_, {}, env_.clock());
    });
    if (window_ == nullptr) {
      if (penumbra::desktop::testing::GpuRequired()) {
        FAIL() << "Desktop window unavailable";
      }
      GTEST_SKIP() << "Desktop window unavailable";
    }
    auto sink = desktop_port_->CreateVideoSink(penumbra::OutputMode::kTexture);
    if (!sink.ok()) {
      if (penumbra::desktop::testing::GpuRequired()) {
        FAIL() << sink.status();
      }
      GTEST_SKIP() << "Windowed GPU presenter unavailable";
    }
    sink_ = std::move(*sink);
    penumbra::ColorSpace color;
    color.matrix = 1;
    backdrop_ = std::make_unique<penumbra::desktop::testing::TestFrame>(
        penumbra::PixelFormat::kI420, 64, 36, color);
    frames_ = std::make_shared<BackdropFrames>(backdrop_->Frame());
    ASSERT_TRUE(sink_->Start(frames_).ok());
  }

  void TearDown() override {
    sink_.reset();
    window_.reset();
    PlayerFixture::TearDown();
  }

  class BackdropFrames final : public penumbra::VideoFrameSource {
   public:
    explicit BackdropFrames(penumbra::DecodedVideoFrame frame)
        : frame_(std::move(frame)) {}

    std::optional<penumbra::DecodedVideoFrame> TakeDueFrame(
        penumbra::MediaTime time) noexcept override {
      penumbra::DecodedVideoFrame frame = frame_;
      frame.presentation_time = time;
      return frame;
    }

   private:
    penumbra::DecodedVideoFrame frame_;
  };

  std::unique_ptr<umbra::player::Player> MakePlayer() {
    umbra::player::PlayerOptions options = options_;
    umbra::player::internal::PlayerDependencies dependencies;
    dependencies.port = desktop_port_;
    dependencies.factory = std::shared_ptr<penumbra::PlayerFactory>(
        std::shared_ptr<void>(), static_cast<penumbra::PlayerFactory*>(&port_));
    dependencies.capabilities = std::shared_ptr<penumbra::CapabilityProvider>(
        std::shared_ptr<void>(),
        static_cast<penumbra::CapabilityProvider*>(&port_));
    dependencies.resolve_source =
        [this](std::string_view, umbra::player::TextTrackList*,
               const umbra::player::internal::TextTrackRoutingOptions&,
               const std::vector<std::string>&, bool,
               const umbra::pipeline::CmcdOptions&, std::size_t,
               const std::optional<umbra::settings::Snapshot>&)
        -> std::unique_ptr<umbra::pipeline::SampleSource> {
      return std::make_unique<umbra::pipeline::test::FakeSampleSource>(source_);
    };
    dependencies.load_text_track =
        [](const std::string&, std::size_t,
           const umbra::player::internal::TextPayloadCallback& callback) {
          callback(std::string());
        };
    return umbra::player::internal::PlayerAccess::Create(
        std::move(options), control_, std::move(dependencies));
  }

  void Prepare() {
    SetSrc("https://example.test/a.mp4", 600000);
    Open();
    Preroll();
    source_->keyframe_interval_ms = 1000;
    Dispatch();
    Frame();
    Frame();
  }

  void Frame() {
    Do([this] { static_cast<void>(window_->RenderFrame()); });
  }

  void SetDefaultMode(const char* mode) {
    Do([this, mode] {
      ASSERT_FALSE(player_->settings().Set("playback.seek.default_mode",
                                           std::string(mode)));
    });
  }

  umbra::ui::UiDriver& Driver() {
    return internal::DesktopWindowAccess::Driver(*window_);
  }

  const ControlLayout& SeekBar() {
    static const ControlLayout missing;
    const DesktopUi* ui = internal::DesktopWindowAccess::Ui(*window_);
    if (ui == nullptr) {
      ADD_FAILURE() << "the window has no interface";
      return missing;
    }
    const ControlLayout* seek =
        ui->GetLayout().Find(umbra::ui::ControlId::kSeekBar);
    if (seek == nullptr) {
      ADD_FAILURE() << "the layout has " << ui->GetLayout().controls.size()
                    << " controls and no seek bar";
      return missing;
    }
    return *seek;
  }

  float XAt(double fraction) {
    const ControlLayout& seek = SeekBar();
    return seek.track.x + static_cast<float>(seek.track.width * fraction);
  }

  void Send(const SDL_Event& event) {
    SDL_Event copy = event;
    ASSERT_TRUE(SDL_PushEvent(&copy));
    Do([this] { ASSERT_TRUE(window_->PumpEvents()); });
  }

  void Click(double fraction) {
    const float y = SeekBar().track.Centre().y;
    Send(MouseButton(SDL_EVENT_MOUSE_BUTTON_DOWN, XAt(fraction), y));
    Send(MouseButton(SDL_EVENT_MOUSE_BUTTON_UP, XAt(fraction), y));
  }

  void Drag(double from, double to) {
    const float y = SeekBar().track.Centre().y;
    Send(MouseButton(SDL_EVENT_MOUSE_BUTTON_DOWN, XAt(from), y));
    Send(MouseMotion(XAt((from + to) / 2), y));
    Send(MouseMotion(XAt(to), y));
    Send(MouseButton(SDL_EVENT_MOUSE_BUTTON_UP, XAt(to), y));
  }

  void FinishSeek() {
    Grant(umbra::player::test::kVideoTrack);
    Grant(umbra::player::test::kAudioTrack);
    PortState(penumbra::PlayerState::kReady);
    Dispatch();
  }

  std::int64_t PlayheadMicros() {
    return Driver().TakeSnapshot()->seek_bar.playhead.position_us;
  }

  penumbra::MediaTime LastSeek() {
    if (Fake()->Seeks().empty()) {
      ADD_FAILURE() << "the player issued no seek";
      return penumbra::MediaTime::Unknown();
    }
    return Fake()->Seeks().back();
  }

  std::shared_ptr<penumbra::Port> desktop_port_;
  std::unique_ptr<penumbra::VideoSink> sink_;
  std::unique_ptr<penumbra::desktop::testing::TestFrame> backdrop_;
  std::shared_ptr<BackdropFrames> frames_;
  std::unique_ptr<DesktopWindow> window_;
};

#ifdef __APPLE__
class DesktopWindowMacCaptionTest : public DesktopWindowSeekTest {
 protected:
  void SetUp() override {
    penumbra::desktop::CaptionAppearanceMacApi api;
    api.display = [](MACaptionAppearanceDomain) {
      return kMACaptionAppearanceDisplayTypeAlwaysOn;
    };
    api.size = [scale = platform_scale_](
                   MACaptionAppearanceDomain domain,
                   MACaptionAppearanceBehavior* behavior) {
      EXPECT_EQ(domain, kMACaptionAppearanceDomainUser);
      const double value = scale->load();
      *behavior = value > 0 ? kMACaptionAppearanceBehaviorUseValue
                            : kMACaptionAppearanceBehaviorUseContentIfAvailable;
      return value > 0 ? value : 1;
    };
    SetUpWithCaptionAppearance(
        penumbra::desktop::CreateCaptionAppearanceSource(std::move(api)));
  }

  void ChangePlatformScale(std::optional<double> scale) {
    platform_scale_->store(scale.value_or(0));
    CFNotificationCenterPostNotification(
        CFNotificationCenterGetLocalCenter(),
        kMACaptionAppearanceSettingsChangedNotification, nullptr, nullptr,
        static_cast<Boolean>(1));
    Frame();
  }

  bool HasGlyphAtSize(float size) const {
    const auto* draw = internal::DesktopWindowAccess::DrawCommands(*window_);
    return draw != nullptr &&
           std::ranges::any_of(draw->Commands(), [size](const auto& command) {
             const auto* glyph = std::get_if<GlyphCommand>(&command);
             return glyph != nullptr && glyph->font_size == size;
           });
  }

 private:
  std::shared_ptr<std::atomic<double>> platform_scale_ =
      std::make_shared<std::atomic<double>>(0);
};

class CaptionSizeObserver final : public penumbra::CaptionPreferencesObserver {
 public:
  void OnCaptionPreferencesChanged(
      const penumbra::CaptionPreferences& preferences) override {
    const std::scoped_lock lock(mutex_);
    scales_.push_back(preferences.font_size_scale);
  }

  std::vector<std::optional<double>> Scales() const {
    const std::scoped_lock lock(mutex_);
    return scales_;
  }

 private:
  mutable std::mutex mutex_;
  std::vector<std::optional<double>> scales_;
};

TEST_F(DesktopWindowMacCaptionTest, PlatformChangesRestyleTheActiveCue) {
  Prepare();
  StartPlayback();
  Dispatch();
  std::shared_ptr<umbra::player::TextTrack> track;
  Do([&] {
    ASSERT_FALSE(player_->settings().SetUser("text.style_source",
                                             std::string("platform")));
    track = player_->AddTextTrack(umbra::player::TextTrackKind::kCaptions,
                                  "captions", "en");
    umbra::player::TextCue cue;
    cue.id = 1;
    cue.end_time = 10;
    umbra::player::StyledTextRun run;
    run.text = "A";
    run.font_size = 21;
    cue.runs.push_back(std::move(run));
    ASSERT_TRUE(track->AddCue(std::move(cue)));
    track->set_mode(umbra::player::TextTrackMode::kShowing);
  });
  Frame();
  ASSERT_EQ(Driver().TakeSnapshot()->modes.phase,
            umbra::ui::PlaybackPhase::kPlaying);
  ASSERT_TRUE(HasGlyphAtSize(21));
  int cue_changes = 0;
  const auto listener = track->AddCueChangeListener([&] { ++cue_changes; });
  auto observer = std::make_shared<CaptionSizeObserver>();
  ASSERT_TRUE(desktop_port_->SetCaptionPreferencesObserver(observer).ok());

  ChangePlatformScale(2);
  EXPECT_TRUE(HasGlyphAtSize(42));
  EXPECT_FALSE(HasGlyphAtSize(21));
  Do([&] {
    ASSERT_FALSE(player_->settings().SetUser("text.font_size_percent",
                                             std::int64_t{100}));
  });
  Frame();
  EXPECT_TRUE(HasGlyphAtSize(21));
  EXPECT_FALSE(HasGlyphAtSize(42));
  Do([&] {
    ASSERT_FALSE(player_->settings().ResetUser("text.font_size_percent"));
  });
  Frame();
  EXPECT_TRUE(HasGlyphAtSize(42));
  ChangePlatformScale(std::nullopt);
  EXPECT_TRUE(HasGlyphAtSize(21));
  EXPECT_FALSE(HasGlyphAtSize(42));

  EXPECT_EQ(observer->Scales(),
            (std::vector<std::optional<double>>{2, std::nullopt}));
  ASSERT_EQ(track->active_cues().size(), 1U);
  EXPECT_EQ(track->active_cues().front().id, 1U);
  EXPECT_EQ(Driver().TakeSnapshot()->modes.phase,
            umbra::ui::PlaybackPhase::kPlaying);
  EXPECT_EQ(cue_changes, 0);
  EXPECT_TRUE(listener.active());
  EXPECT_TRUE(desktop_port_->SetCaptionPreferencesObserver(nullptr).ok());
}
#endif

TEST_F(DesktopWindowSeekTest, ASeekBarClickFollowsTheDefaultSeekMode) {
  Prepare();
  SetDefaultMode("accurate");
  Click(0.5003);
  const penumbra::MediaTime exact = LastSeek();
  EXPECT_NE(exact.InMicroseconds() % 1'000'000, 0);
  EXPECT_NEAR(static_cast<double>(exact.InMicroseconds()), 300'180'000.0,
              2'000'000.0);
  FinishSeek();

  SetDefaultMode("fast");
  Click(0.5003);
  EXPECT_EQ(LastSeek().InMicroseconds() % 1'000'000, 0);
  EXPECT_EQ(LastSeek().InMicroseconds(),
            (exact.InMicroseconds() / 1'000'000) * 1'000'000);
}

TEST_F(DesktopWindowSeekTest, ADragEndsWithAnAccurateSeekWhateverTheDefault) {
  Prepare();
  SetDefaultMode("fast");
  Drag(0.25, 0.7503);
  const penumbra::MediaTime last = LastSeek();
  EXPECT_NE(last.InMicroseconds() % 1'000'000, 0);
  EXPECT_NEAR(static_cast<double>(last.InMicroseconds()), 450'180'000.0,
              2'000'000.0);
}

TEST_F(DesktopWindowSeekTest, ThePlayheadLandsOnThePositionTheSeekResolvedTo) {
  Prepare();
  SetDefaultMode("fast");
  Click(0.5003);
  const std::int64_t resolved = LastSeek().InMicroseconds();
  EXPECT_EQ(resolved % 1'000'000, 0);
  EXPECT_NE(PlayheadMicros(), resolved);
  EXPECT_TRUE(Driver().State().media.seeking);
  FinishSeek();
  Frame();
  EXPECT_EQ(PlayheadMicros(), resolved);
  EXPECT_FALSE(Driver().State().media.seeking);
}

TEST_F(DesktopWindowSeekTest, APlayerErrorShowsTheErrorPanel) {
  SetSrc("https://example.test/a.mp4", 600000);
  Do([this] {
    source_->FailOpen(umbra::player::test::DetailFor(
        umbra::base::ErrorCode::kNetworkTimeout));
  });
  Dispatch();
  Frame();
  const auto snapshot = Driver().TakeSnapshot();
  ASSERT_TRUE(snapshot->modes.error.has_value());
  EXPECT_EQ(snapshot->modes.error->code,
            umbra::base::ErrorCode::kNetworkTimeout);
  EXPECT_EQ(snapshot->modes.phase, umbra::ui::PlaybackPhase::kError);
}

TEST_F(DesktopWindowSeekTest, TheSpinnerAppearsAfterItsDelayFromTheRunner) {
  SetSrc("https://example.test/a.mp4", 600000);
  Dispatch();
  Frame();
  EXPECT_FALSE(Driver().TakeSnapshot()->modes.spinner);
  env_.FastForwardBy(absl::Milliseconds(100));
  Frame();
  EXPECT_FALSE(Driver().TakeSnapshot()->modes.spinner);
  env_.FastForwardBy(absl::Milliseconds(600));
  Frame();
  EXPECT_TRUE(Driver().TakeSnapshot()->modes.spinner);
}

TEST_F(DesktopWindowSeekTest,
       TheControlsHideAfterTheAutoHideDelayFromTheRunner) {
  Prepare();
  StartPlayback();
  Dispatch();
  Frame();
  ASSERT_EQ(Driver().TakeSnapshot()->modes.phase,
            umbra::ui::PlaybackPhase::kPlaying);
  EXPECT_TRUE(Driver().TakeSnapshot()->modes.chrome_visible);
  env_.FastForwardBy(absl::Milliseconds(2000));
  Frame();
  EXPECT_TRUE(Driver().TakeSnapshot()->modes.chrome_visible);
  env_.FastForwardBy(absl::Milliseconds(1500));
  Frame();
  EXPECT_FALSE(Driver().TakeSnapshot()->modes.chrome_visible);
}

TEST_F(DesktopWindowSeekTest, WindowFullscreenEventsReachTheDriver) {
  Prepare();
  EXPECT_TRUE(std::holds_alternative<umbra::ui::presentation::Inline>(
      Driver().State().presentation));
  SDL_Event entered{};
  entered.type = SDL_EVENT_WINDOW_ENTER_FULLSCREEN;
  Send(entered);
  EXPECT_TRUE(std::holds_alternative<umbra::ui::presentation::Fullscreen>(
      Driver().State().presentation));
  SDL_Event left{};
  left.type = SDL_EVENT_WINDOW_LEAVE_FULLSCREEN;
  Send(left);
  EXPECT_TRUE(std::holds_alternative<umbra::ui::presentation::Inline>(
      Driver().State().presentation));
}

TEST_F(DesktopWindowSeekTest, ChoosingAnAudioTrackFromTheMenuSwitchesIt) {
  Prepare();
  Do([this] {
    Driver().Dispatch(
        umbra::ui::Activate{.id = umbra::ui::ControlId::kSettings});
    Driver().Dispatch(umbra::ui::MenuPick{.index = 0});
    Driver().Dispatch(umbra::ui::MenuPick{.index = 1});
  });
  Do([this] {
    const auto tracks = player_->audio_tracks();
    ASSERT_EQ(tracks.size(), 2U);
    EXPECT_FALSE(tracks.at(0).enabled);
    EXPECT_TRUE(tracks.at(1).enabled);
  });
}

TEST_F(DesktopWindowSeekTest, CaptionsAndSpeedAreSelectableInTheWindowMenu) {
  Prepare();
  std::shared_ptr<umbra::player::TextTrack> track;
  Do([&] {
    track = player_->AddTextTrack(umbra::player::TextTrackKind::kCaptions,
                                  "English captions", "en");
  });
  ASSERT_NE(track, nullptr);
  Dispatch();

  const auto open_settings = [this] {
    Do([this] {
      Driver().Dispatch(
          umbra::ui::Activate{.id = umbra::ui::ControlId::kSettings});
    });
    Frame();
  };
  const auto click_row = [this](std::string_view label) {
    const DesktopUi* ui = internal::DesktopWindowAccess::Ui(*window_);
    ASSERT_NE(ui, nullptr);
    const auto& menu = ui->GetLayout().menu;
    ASSERT_TRUE(menu.has_value());
    const auto row = std::ranges::find_if(menu->rows, [label](const auto& row) {
      return !row.header && row.label.text == label;
    });
    ASSERT_NE(row, menu->rows.end()) << label;
    const Point target = row->hit.Centre();
    Send(MouseButton(SDL_EVENT_MOUSE_BUTTON_DOWN, target.x, target.y));
    Send(MouseButton(SDL_EVENT_MOUSE_BUTTON_UP, target.x, target.y));
    Frame();
  };

  open_settings();
  ASSERT_NO_FATAL_FAILURE(click_row("Captions"));
  ASSERT_NO_FATAL_FAILURE(click_row("English captions"));
  Do([&] { EXPECT_EQ(track->mode(), umbra::player::TextTrackMode::kShowing); });

  open_settings();
  ASSERT_NO_FATAL_FAILURE(click_row("Speed"));
  ASSERT_NO_FATAL_FAILURE(click_row("1.5×"));
  Do([this] { EXPECT_DOUBLE_EQ(player_->playback_rate(), 1.5); });
}

class CountingFrames final : public penumbra::VideoFrameSource {
 public:
  std::optional<penumbra::DecodedVideoFrame> TakeDueFrame(
      penumbra::MediaTime time) noexcept override {
    static_cast<void>(time);
    ++calls;
    return std::nullopt;
  }
  int calls = 0;
};

TEST_F(DesktopWindowLifetimeTest, AHiddenWindowTakesNoFramesFromTheSink) {
  auto sink = CreateSink();
  if (sink == nullptr) {
    GTEST_SKIP() << "Windowed GPU presenter unavailable";
  }
  auto frames = std::make_shared<CountingFrames>();
  ASSERT_TRUE(sink->Start(frames).ok());
  SDL_Window* const window = OnlyWindow();
  ASSERT_NE(window, nullptr);
  KeepOnTop();
  if (!WaitUntilOnScreen()) {
    GTEST_SKIP() << "The test window is covered";
  }
  static_cast<void>(window_->RenderFrame());
  ASSERT_GT(frames->calls, 0);

  const int before_hide = frames->calls;
  ASSERT_TRUE(SDL_HideWindow(window));
  ASSERT_TRUE(window_->PumpEvents());
  static_cast<void>(window_->RenderFrame());
  EXPECT_EQ(frames->calls, before_hide);

  ASSERT_TRUE(SDL_ShowWindow(window));
  KeepOnTop();
  ASSERT_TRUE(WaitUntilOnScreen());
  static_cast<void>(window_->RenderFrame());
  EXPECT_GT(frames->calls, before_hide);
}

#ifdef __APPLE__

constexpr std::uint64_t kLinkWaitNs = 2'000'000'000;
constexpr std::uint64_t kProgressWaitNs = 30'000'000'000;
constexpr std::uint64_t kSettleNs = 500'000'000;
constexpr std::uint64_t kQuietNs = 1'000'000'000;
constexpr std::int64_t kClockStepMs = 8;
constexpr int kSettleRounds = 10;
constexpr std::uint64_t kDrawableCount = 3;

class DesktopWindowDisplayLinkTest : public DesktopWindowLifetimeTest {
 protected:
  DesktopWindowDisplayLinkTest() {
    preference_ = penumbra::desktop::PresenterPreference::kAuto;
  }

  bool StartLinkDriven() {
    sink_ = CreateSink();
    if (sink_ == nullptr) {
      return false;
    }
    auto* control = penumbra::desktop::GetDesktopWindowControl(*port_);
    const auto statistics = control->GetPresenterStatistics();
    if (!statistics.has_value() ||
        statistics->capabilities.refresh_drive !=
            penumbra::desktop::RefreshDrive::kDisplayLink) {
      return false;
    }
    KeepOnTop();
    frames_ = std::make_shared<CountingFrames>();
    return sink_->Start(frames_).ok();
  }

  struct LoopStatistics {
    int passes = 0;
    int off_screen_passes = 0;
    std::uint64_t longest_pump_ns = 0;
    std::uint64_t longest_render_ns = 0;
  };

  bool Loop(std::uint64_t duration_ns, const std::function<bool()>& done) {
    loop_ = {};
    const std::uint64_t deadline = SDL_GetTicksNS() + duration_ns;
    while (SDL_GetTicksNS() < deadline && !done()) {
      const std::uint64_t pump_start = SDL_GetTicksNS();
      EXPECT_TRUE(window_->PumpEvents());
      if (!penumbra::desktop::IsWindowOnScreen(OnlyWindow())) {
        ++loop_.off_screen_passes;
      }
      const std::uint64_t render_start = SDL_GetTicksNS();
      clock_.Advance(absl::Milliseconds(kClockStepMs));
      static_cast<void>(window_->RenderFrame());
      const std::uint64_t render_end = SDL_GetTicksNS();
      ++loop_.passes;
      loop_.longest_pump_ns =
          std::max(loop_.longest_pump_ns, render_start - pump_start);
      loop_.longest_render_ns =
          std::max(loop_.longest_render_ns, render_end - render_start);
      SDL_Delay(1);
    }
    return done();
  }

  penumbra::desktop::PresenterStats Stats() const {
    const auto* control = penumbra::desktop::GetDesktopWindowControl(*port_);
    if (control != nullptr) {
      if (const auto statistics = control->GetPresenterStatistics()) {
        return statistics->stats;
      }
    }
    return {};
  }

  std::string DescribeLoop(std::uint64_t refreshes) const {
    const penumbra::desktop::PresenterStats stats = Stats();
    return absl::StrCat(
        refreshes, " refreshes in ", loop_.passes,
        " passes, longest event pump ", loop_.longest_pump_ns / 1'000'000,
        " ms, longest frame ", loop_.longest_render_ns / 1'000'000,
        " ms, window off screen in ", loop_.off_screen_passes,
        " passes, player paused ", player_->paused() ? "yes" : "no", ", ended ",
        player_->ended() ? "yes" : "no", ", ", stats.submitted_refreshes,
        " refreshes submitted, ", stats.shown_refreshes, " shown and ",
        stats.discarded_refreshes, " discarded in total, display link ",
        stats.refresh_link_running ? "running" : "paused");
  }

  bool WindowServerHoldsTheDrawables() {
    const penumbra::desktop::PresenterStats before = Stats();
    static_cast<void>(Loop(kQuietNs, [] { return false; }));
    const penumbra::desktop::PresenterStats after = Stats();
    return after.refresh_link_running &&
           after.submitted_refreshes >= kDrawableCount &&
           after.shown_refreshes == before.shown_refreshes &&
           after.discarded_refreshes == before.discarded_refreshes &&
           after.shown_refreshes + after.discarded_refreshes <
               after.submitted_refreshes;
  }

  std::uint64_t Refreshes() const {
    return internal::DesktopWindowAccess::RefreshCount(*window_);
  }

  std::uint64_t Events() const {
    return internal::DesktopWindowAccess::EventCount(*window_);
  }

  std::uint64_t SettleUntilStill() {
    std::uint64_t last = Refreshes();
    for (int round = 0; round < kSettleRounds; ++round) {
      static_cast<void>(Loop(kSettleNs, [] { return false; }));
      const std::uint64_t now = Refreshes();
      if (now == last) {
        return now;
      }
      last = now;
    }
    return last;
  }

  std::unique_ptr<penumbra::VideoSink> sink_;
  std::shared_ptr<CountingFrames> frames_;
  LoopStatistics loop_;
};

TEST_F(DesktopWindowDisplayLinkTest, AStillWindowDrawsOnceAndThenSleeps) {
  if (!StartLinkDriven()) {
    GTEST_SKIP() << "No display-link presenter";
  }
  if (!Loop(kLinkWaitNs, [this] { return Refreshes() > 0; })) {
    GTEST_SKIP() << "The display link does not fire here";
  }
  const std::uint64_t settled = SettleUntilStill();
  const std::uint64_t events = Events();
  const int taken = frames_->calls;
  EXPECT_GE(settled, 1U);
  EXPECT_GE(taken, 1);
  static_cast<void>(Loop(kQuietNs, [] { return false; }));
  EXPECT_LE(Refreshes() - settled, Events() - events);
  EXPECT_LE(static_cast<std::uint64_t>(frames_->calls - taken),
            Events() - events);
}

TEST_F(DesktopWindowDisplayLinkTest, AnEventAsksForOneMoreRefresh) {
  if (!StartLinkDriven()) {
    GTEST_SKIP() << "No display-link presenter";
  }
  if (!Loop(kLinkWaitNs, [this] { return Refreshes() > 0; })) {
    GTEST_SKIP() << "The display link does not fire here";
  }
  const std::uint64_t settled = SettleUntilStill();
  const std::uint64_t events = Events();
  SDL_Event event{};
  event.type = SDL_EVENT_KEY_DOWN;
  event.key.key = SDLK_F12;
  event.key.down = true;
  ASSERT_TRUE(SDL_PushEvent(&event));
  EXPECT_TRUE(Loop(kProgressWaitNs, [&] { return Refreshes() > settled; }));
  static_cast<void>(Loop(kSettleNs, [] { return false; }));
  const std::uint64_t after_event = Refreshes();
  const std::uint64_t events_after = Events();
  EXPECT_GE(events_after - events, 1U);
  EXPECT_LE(after_event - settled, events_after - events);
  static_cast<void>(Loop(kQuietNs, [] { return false; }));
  EXPECT_LE(Refreshes() - after_event, Events() - events_after);
}

TEST_F(DesktopWindowDisplayLinkTest, PlayingKeepsTheLinkRunningUntilItPauses) {
  if (!StartLinkDriven()) {
    GTEST_SKIP() << "No display-link presenter";
  }
  if (!Loop(kLinkWaitNs, [this] { return Refreshes() > 0; })) {
    GTEST_SKIP() << "The display link does not fire here";
  }
  static_cast<void>(Loop(kSettleNs, [] { return false; }));
  KeepOnTop();
  ASSERT_TRUE(WaitUntilOnScreen());
  player_->Play([](const auto&) {});
  if (player_->paused()) {
    GTEST_SKIP() << "The player did not start without a source";
  }
  const std::uint64_t before = Refreshes();
  if (!Loop(kProgressWaitNs, [&] { return Refreshes() >= before + 20; })) {
    const std::string described = DescribeLoop(Refreshes() - before);
    ASSERT_TRUE(Stats().refresh_link_running) << described;
    if (WindowServerHoldsTheDrawables()) {
      GTEST_SKIP() << "The window server stopped showing frames, so the link "
                      "has no drawable to offer: "
                   << described;
    }
    ADD_FAILURE() << described;
  }
  player_->Pause();
  static_cast<void>(Loop(kSettleNs, [] { return false; }));
  const std::uint64_t paused = Refreshes();
  static_cast<void>(Loop(kQuietNs, [] { return false; }));
  EXPECT_EQ(Refreshes(), paused);
}

TEST_F(DesktopWindowDisplayLinkTest, AHiddenWindowDrawsNothingUntilItIsShown) {
  if (!StartLinkDriven()) {
    GTEST_SKIP() << "No display-link presenter";
  }
  if (!Loop(kLinkWaitNs, [this] { return Refreshes() > 0; })) {
    GTEST_SKIP() << "The display link does not fire here";
  }
  player_->Play([](const auto&) {});
  if (player_->paused()) {
    GTEST_SKIP() << "The player did not start without a source";
  }
  const std::uint64_t before_play = Refreshes();
  ASSERT_TRUE(Loop(kProgressWaitNs, [&] { return Refreshes() > before_play; }));
  SDL_Window* const window = OnlyWindow();
  ASSERT_NE(window, nullptr);
  const std::uint64_t hidden = Refreshes();
  const int taken = frames_->calls;
  ASSERT_TRUE(SDL_HideWindow(window));
  static_cast<void>(Loop(kQuietNs, [] { return false; }));
  EXPECT_EQ(Refreshes(), hidden);
  EXPECT_EQ(frames_->calls, taken);

  player_->Pause();
  static_cast<void>(Loop(kSettleNs, [] { return false; }));
  EXPECT_EQ(Refreshes(), hidden);
  ASSERT_TRUE(SDL_ShowWindow(window));
  KeepOnTop();
  EXPECT_TRUE(Loop(kProgressWaitNs, [&] { return Refreshes() > hidden; }));
  EXPECT_GT(frames_->calls, taken);
}

#endif

}
}
