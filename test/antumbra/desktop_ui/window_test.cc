#include <SDL3/SDL_events.h>
#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_keycode.h>
#include <SDL3/SDL_platform.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/statusor.h"
#include "gpu_test_environment.h"
#include "lux/desktop_ui/desktop_window.h"
#include "lux/desktop_ui/desktop_window_access.h"
#include "lux/desktop_ui/draw_list.h"
#include "penumbra/desktop/desktop_port.h"
#include "penumbra/desktop/desktop_window_control.h"
#include "penumbra/desktop/video/gpu_presenter.h"
#include "penumbra/desktop/video/sdl_session.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port.h"
#include "penumbra/interface/port_types.h"
#include "umbra/player/observability.h"
#include "umbra/player/player.h"
#include "umbra/player/player_access.h"
#include "umbra/player/settings_access.h"
#include "umbra/player/text_track.h"
#include "umbra/ui/input.h"
#include "umbra/ui/machine.h"

namespace lux::desktop_ui {
namespace {

class DesktopWindowLifetimeTest : public ::testing::Test {
 protected:
  void SetUp() override {
    if (std::string_view(SDL_GetPlatform()) == "Linux") {
      SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
    }
    auto port = penumbra::desktop::CreatePort();
    ASSERT_TRUE(port.ok()) << port.status();
    umbra::player::PlayerOptions options;
    options.post_task = [this](std::function<void()> task,
                               std::chrono::microseconds) {
      tasks_.push_back(std::move(task));
    };
    options.trace_sink = [this](const umbra::player::TraceRecord& record) {
      traces_.push_back(record.name);
    };
    options.runs_on_sequence = [this] { return on_sequence_; };
    player_ = umbra::player::internal::PlayerAccess::CreateWithPort(
        std::move(options), std::move(*port));
    ASSERT_NE(player_, nullptr);
    port_ = umbra::player::internal::PlayerAccess::GetPort(*player_);
    window_ = DesktopWindow::Create(*player_);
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

  void RunPendingTasks() {
    while (!tasks_.empty()) {
      std::vector<std::function<void()>> batch;
      batch.swap(tasks_);
      for (auto& task : batch) {
        task();
      }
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

  std::vector<std::function<void()>> tasks_;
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
    void PresenterAttached(
        [[maybe_unused]] penumbra::desktop::GpuPresenter& presenter) override {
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
  umbra::ui::UiMachine& machine =
      internal::DesktopWindowAccess::Machine(*window_);
  static_cast<void>(machine.Dispatch(umbra::ui::Input{
      umbra::ui::DurationChanged{.duration_us = 600'000'000, .live = false}}));
  static_cast<void>(machine.Dispatch(umbra::ui::Input{umbra::ui::CanPlay{}}));
  static_cast<void>(
      machine.Dispatch(umbra::ui::Input{umbra::ui::PlaybackStarted{}}));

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
}
}
