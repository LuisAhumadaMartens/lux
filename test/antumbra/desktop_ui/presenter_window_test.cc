#include <SDL3/SDL_error.h>
#include <SDL3/SDL_events.h>
#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_platform.h>
#include <SDL3/SDL_properties.h>
#include <SDL3/SDL_timer.h>
#include <SDL3/SDL_video.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "gpu_test_environment.h"
#include "penumbra/desktop/desktop_port.h"
#include "penumbra/desktop/desktop_window_control.h"
#include "penumbra/desktop/video/presentation_timing.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/presenter_factory.h"
#include "penumbra/desktop/video/presenter_selection.h"
#include "penumbra/desktop/video/sdl_session.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/desktop/video/window_presenter.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"
#include "test_frames.h"

namespace lux::desktop_ui {
namespace {

using penumbra::desktop::DesktopPresenterStatistics;
using penumbra::desktop::PixelRect;
using penumbra::desktop::PresenterBackend;
using penumbra::desktop::PresenterPreference;

constexpr std::int32_t kClipWidth = 640;
constexpr std::int32_t kClipHeight = 360;
constexpr std::int32_t kWindowWidth = 320;
constexpr std::int32_t kWindowHeight = 180;
constexpr std::int64_t kSmokeFrames = 45;
constexpr std::uint64_t kLinkTimeoutNs = 2'000'000'000;
constexpr std::int32_t kPumpMilliseconds = 4;

#ifdef __APPLE__
constexpr bool kNativeAvailable = true;
constexpr std::string_view kClaimProperty = "SDL.internal.gpu.metal.data";
#else
constexpr bool kNativeAvailable = false;
constexpr std::string_view kClaimProperty;
#endif

struct WindowLifetime {
  std::unique_ptr<penumbra::desktop::SdlVideoSession> session;
  std::unique_ptr<penumbra::desktop::SdlWindow> window;
};

class StubObserver final : public penumbra::desktop::DesktopWindowObserver {
 public:
  void PresenterAttached(
      penumbra::desktop::WindowPresenter& presenter) override {
    presenter_ = &presenter;
  }
  void PresenterReleased() noexcept override { presenter_ = nullptr; }

  [[nodiscard]] penumbra::desktop::WindowPresenter* Attached() const {
    return presenter_;
  }

 private:
  penumbra::desktop::WindowPresenter* presenter_ = nullptr;
};

class LinkDriver final : public penumbra::desktop::PresenterObserver {
 public:
  LinkDriver(penumbra::Port* port, SDL_Window* window)
      : port_(port), window_(window) {}

  void OnRefreshRateChanged(
      const penumbra::desktop::RefreshRate& rate) override {
    static_cast<void>(rate);
  }
  void OnPresented(const penumbra::desktop::PresentRecord& record) override {
    static_cast<void>(record);
  }
  void OnRefreshDue(
      const penumbra::desktop::RefreshDeadline& deadline) override {
    static_cast<void>(deadline);
    status = penumbra::desktop::PresentDesktopWindowFrame(
        *port_, window_, penumbra::MediaTime::Zero());
    ran = true;
  }

  absl::Status status;
  bool ran = false;

 private:
  penumbra::Port* port_;
  SDL_Window* window_;
};

class ClipFrames final : public penumbra::VideoFrameSource {
 public:
  explicit ClipFrames(penumbra::DecodedVideoFrame frame)
      : frame_(std::move(frame)) {}

  std::optional<penumbra::DecodedVideoFrame> TakeDueFrame(
      penumbra::MediaTime time) noexcept override {
    static_cast<void>(time);
    penumbra::DecodedVideoFrame frame = frame_;
    frame.presentation_time =
        penumbra::MediaTime::FromMicroseconds(next_ * kFrameMicros);
    ++next_;
    return frame;
  }

 private:
  static constexpr std::int64_t kFrameMicros = 16'667;

  penumbra::DecodedVideoFrame frame_;
  std::int64_t next_ = 0;
};

class PresenterWindowTest : public ::testing::Test {
 protected:
  void SetUp() override {
    if (std::string_view(SDL_GetPlatform()) == "Linux") {
      SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "offscreen");
    }
  }

  void TearDown() override {
    if (observer_.Attached() != nullptr && driver_ != nullptr) {
      observer_.Attached()->SetObserver(nullptr);
    }
    sink_.reset();
    if (control_ != nullptr && lifetime_ != nullptr) {
      control_->DetachWindow(lifetime_->window->get());
    }
    lifetime_.reset();
    port_.reset();
  }

  bool Open(PresenterPreference preference) {
    auto session = penumbra::desktop::SdlVideoSession::Create(
        penumbra::desktop::SessionMode::kWindowed);
    if (!session.ok()) {
      Unavailable(session.status());
      return false;
    }
    auto window = penumbra::desktop::SdlWindow::Create(
        **session, "Presenter test",
        {.width = kWindowWidth, .height = kWindowHeight});
    if (!window.ok()) {
      Unavailable(window.status());
      return false;
    }
    lifetime_ = std::make_shared<WindowLifetime>(WindowLifetime{
        .session = std::move(*session), .window = std::move(*window)});
    penumbra::desktop::DesktopPortOptions options;
    options.presenter_preference = preference;
    auto port = penumbra::desktop::CreatePort(std::move(options));
    if (!port.ok()) {
      ADD_FAILURE() << port.status();
      return false;
    }
    port_ = std::shared_ptr<penumbra::Port>(std::move(*port));
    control_ = penumbra::desktop::GetDesktopWindowControl(*port_);
    if (control_ == nullptr || !control_->AttachWindow(lifetime_->window->get(),
                                                       lifetime_, observer_)) {
      ADD_FAILURE() << "The window did not attach";
      return false;
    }
    auto sink = port_->CreateVideoSink(penumbra::OutputMode::kTexture);
    if (!sink.ok()) {
      Unavailable(sink.status());
      return false;
    }
    sink_ = std::move(*sink);
    return true;
  }

  static void Unavailable(const absl::Status& status) {
    if (penumbra::desktop::testing::GpuRequired()) {
      ADD_FAILURE() << "A window is required: " << status;
      return;
    }
    GTEST_SKIP() << "No window: " << status;
  }

  [[nodiscard]] SDL_Window* Window() const { return lifetime_->window->get(); }

  [[nodiscard]] bool SdlGpuClaimsTheWindow() const {
    return SDL_GetPointerProperty(SDL_GetWindowProperties(Window()),
                                  std::string(kClaimProperty).c_str(),
                                  nullptr) != nullptr;
  }

  [[nodiscard]] DesktopPresenterStatistics Statistics() const {
    const std::optional<DesktopPresenterStatistics> statistics =
        control_->GetPresenterStatistics();
    EXPECT_TRUE(statistics.has_value());
    return statistics.value_or(DesktopPresenterStatistics{});
  }

  bool StartClip() {
    penumbra::ColorSpace color;
    color.matrix = 1;
    clip_ = std::make_unique<penumbra::desktop::testing::TestFrame>(
        penumbra::PixelFormat::kI420, kClipWidth, kClipHeight, color);
    frames_ = std::make_shared<ClipFrames>(clip_->Frame());
    const absl::Status started = sink_->Start(frames_);
    EXPECT_TRUE(started.ok()) << started;
    return started.ok();
  }

  absl::Status PresentNext() {
    penumbra::desktop::WindowPresenter* const presenter = observer_.Attached();
    if (presenter == nullptr ||
        presenter->Capabilities().refresh_drive !=
            penumbra::desktop::RefreshDrive::kDisplayLink) {
      return penumbra::desktop::PresentDesktopWindowFrame(
          *port_, Window(), penumbra::MediaTime::Zero());
    }
    if (driver_ == nullptr) {
      SDL_SetWindowAlwaysOnTop(Window(), true);
      SDL_RaiseWindow(Window());
      driver_ = std::make_shared<LinkDriver>(port_.get(), Window());
      presenter->SetObserver(driver_);
    }
    driver_->ran = false;
    presenter->RequestRefresh(penumbra::desktop::RefreshDemand::kSingle);
    const std::uint64_t deadline = SDL_GetTicksNS() + kLinkTimeoutNs;
    SDL_Event event;
    while (!driver_->ran && SDL_GetTicksNS() < deadline) {
      static_cast<void>(SDL_WaitEventTimeout(&event, kPumpMilliseconds));
    }
    if (!driver_->ran) {
      return absl::DeadlineExceededError("The display link did not fire");
    }
    return driver_->status;
  }

  std::shared_ptr<WindowLifetime> lifetime_;
  std::shared_ptr<penumbra::Port> port_;
  penumbra::desktop::DesktopWindowControl* control_ = nullptr;
  StubObserver observer_;
  std::unique_ptr<penumbra::VideoSink> sink_;
  std::shared_ptr<LinkDriver> driver_;
  std::unique_ptr<penumbra::desktop::testing::TestFrame> clip_;
  std::shared_ptr<ClipFrames> frames_;
};

TEST_F(PresenterWindowTest, AutoChoosesTheNativePresenterWhereThereIsOne) {
  if (!Open(PresenterPreference::kAuto)) {
    return;
  }
  const DesktopPresenterStatistics statistics = Statistics();
  EXPECT_FALSE(statistics.capabilities.offscreen);
  EXPECT_TRUE(statistics.choice.preference_honoured);
  EXPECT_FALSE(statistics.choice.reason.empty());
  if (kNativeAvailable) {
    EXPECT_EQ(statistics.choice.backend, PresenterBackend::kMetal);
    EXPECT_EQ(statistics.capabilities.backend, "metal");
    EXPECT_FALSE(SdlGpuClaimsTheWindow());
  } else {
    EXPECT_EQ(statistics.choice.backend, PresenterBackend::kSdlGpu);
    EXPECT_TRUE(statistics.capabilities.backend.starts_with("sdl_gpu"));
  }
  EXPECT_NE(observer_.Attached(), nullptr);
}

TEST_F(PresenterWindowTest, TheSdlGpuPreferenceKeepsSdlGpuOnEveryPlatform) {
  if (!Open(PresenterPreference::kSdlGpu)) {
    return;
  }
  const DesktopPresenterStatistics statistics = Statistics();
  EXPECT_EQ(statistics.choice.backend, PresenterBackend::kSdlGpu);
  EXPECT_TRUE(statistics.choice.preference_honoured);
  EXPECT_TRUE(statistics.capabilities.backend.starts_with("sdl_gpu"));
  EXPECT_FALSE(statistics.capabilities.offscreen);
  if (kNativeAvailable) {
    EXPECT_TRUE(SdlGpuClaimsTheWindow());
  }
}

TEST_F(PresenterWindowTest, ANativePreferenceNobodyCanHonourFallsBackAndWarns) {
  if (kNativeAvailable) {
    GTEST_SKIP() << "This platform honours the native preference";
  }
  testing::internal::CaptureStderr();
  const bool opened = Open(PresenterPreference::kNative);
  const std::string log = testing::internal::GetCapturedStderr();
  if (!opened) {
    return;
  }
  const DesktopPresenterStatistics statistics = Statistics();
  EXPECT_EQ(statistics.choice.backend, PresenterBackend::kSdlGpu);
  EXPECT_FALSE(statistics.choice.preference_honoured);
  EXPECT_NE(log.find(statistics.choice.reason), std::string::npos) << log;
  sink_.reset();
  testing::internal::CaptureStderr();
  auto again = port_->CreateVideoSink(penumbra::OutputMode::kTexture);
  EXPECT_TRUE(again.ok());
  EXPECT_EQ(
      testing::internal::GetCapturedStderr().find(statistics.choice.reason),
      std::string::npos);
}

TEST_F(PresenterWindowTest, OffscreenTargetsUseSdlGpuUnlessNativeIsAsked) {
  auto session = penumbra::desktop::SdlVideoSession::Create(
      penumbra::desktop::SessionMode::kHeadless);
  if (!session.ok()) {
    Unavailable(session.status());
    return;
  }
  const auto create = [](PresenterPreference preference) {
    return penumbra::desktop::CreateDesktopPresenter(
        {.window = nullptr,
         .preference = preference,
         .display_rate_match = penumbra::desktop::DisplayRateMatch::kSeamless,
         .offscreen_logical_size = {.width = 64, .height = 36}});
  };
  auto automatic = create(PresenterPreference::kAuto);
  if (!automatic.ok()) {
    Unavailable(automatic.status());
    return;
  }
  EXPECT_EQ(automatic->choice.backend, PresenterBackend::kSdlGpu);
  EXPECT_TRUE(automatic->choice.preference_honoured);
  const penumbra::desktop::PresenterCapabilities capabilities =
      automatic->presenter->Capabilities();
  EXPECT_TRUE(capabilities.offscreen);
  EXPECT_TRUE(capabilities.backend.starts_with("sdl_gpu"));

  auto native = create(PresenterPreference::kNative);
  ASSERT_TRUE(native.ok()) << native.status();
  EXPECT_EQ(native->choice.preference_honoured, kNativeAvailable);
  if (kNativeAvailable) {
    EXPECT_EQ(native->choice.backend, PresenterBackend::kMetal);
    EXPECT_EQ(native->presenter->Capabilities().backend, "metal");
    EXPECT_TRUE(native->presenter->Capabilities().offscreen);
  } else {
    EXPECT_EQ(native->choice.backend, PresenterBackend::kSdlGpu);
  }
}

TEST_F(PresenterWindowTest, ResizingAndFullscreenKeepThePictureFitted) {
  if (!Open(PresenterPreference::kAuto) || !StartClip()) {
    return;
  }
  ASSERT_TRUE(PresentNext().ok());
  penumbra::desktop::WindowPresenter* const presenter = observer_.Attached();
  ASSERT_NE(presenter, nullptr);
  const auto expect_fitted = [&](std::string_view when) {
    int width = 0;
    int height = 0;
    ASSERT_TRUE(SDL_GetWindowSizeInPixels(Window(), &width, &height));
    EXPECT_EQ(presenter->TargetPixels().width, width) << when;
    EXPECT_EQ(presenter->TargetPixels().height, height) << when;
    EXPECT_EQ(sink_->GetDisplayBox(),
              (penumbra::DisplayBox{.width = width, .height = height}))
        << when;
    EXPECT_EQ(presenter->PixelDensity(), SDL_GetWindowPixelDensity(Window()))
        << when;
    const PixelRect video = presenter->VideoRect();
    ASSERT_GT(video.width, 0) << when;
    ASSERT_GT(video.height, 0) << when;
    EXPECT_LE(video.x + video.width, width) << when;
    EXPECT_LE(video.y + video.height, height) << when;
    EXPECT_NEAR((video.x * 2) + video.width, width, 1) << when;
    EXPECT_NEAR((video.y * 2) + video.height, height, 1) << when;
    EXPECT_NEAR(static_cast<double>(video.width) / video.height,
                static_cast<double>(kClipWidth) / kClipHeight, 0.02)
        << when;
    EXPECT_TRUE(video.width == width || video.height == height) << when;
  };
  expect_fitted("initially");

  ASSERT_TRUE(SDL_SetWindowSize(Window(), 480, 480));
  SDL_SyncWindow(Window());
  SDL_Event resized{};
  resized.type = SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED;
  EXPECT_TRUE(presenter->HandleEvent(resized));
  ASSERT_TRUE(PresentNext().ok());
  expect_fitted("after a resize to a square window");

  ASSERT_TRUE(SDL_SetWindowSize(Window(), 640, 240));
  SDL_SyncWindow(Window());
  resized.type = SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED;
  EXPECT_TRUE(presenter->HandleEvent(resized));
  ASSERT_TRUE(PresentNext().ok());
  expect_fitted("after a resize to a wide window");

  if (!SDL_SetWindowFullscreen(Window(), true)) {
    GTEST_SKIP() << "Fullscreen is unavailable: " << SDL_GetError();
  }
  SDL_SyncWindow(Window());
  SDL_Event fullscreen{};
  fullscreen.type = SDL_EVENT_WINDOW_DISPLAY_CHANGED;
  EXPECT_TRUE(presenter->HandleEvent(fullscreen));
  ASSERT_TRUE(PresentNext().ok());
  expect_fitted("in fullscreen");

  ASSERT_TRUE(SDL_SetWindowFullscreen(Window(), false));
  SDL_SyncWindow(Window());
  EXPECT_TRUE(presenter->HandleEvent(fullscreen));
  ASSERT_TRUE(PresentNext().ok());
  expect_fitted("after leaving fullscreen");
}

TEST_F(PresenterWindowTest, UnrelatedEventsAreNotDisplayChanges) {
  if (!Open(PresenterPreference::kAuto) || !StartClip()) {
    return;
  }
  SDL_Event key{};
  key.type = SDL_EVENT_KEY_DOWN;
  EXPECT_FALSE(observer_.Attached()->HandleEvent(key));
}

TEST_F(PresenterWindowTest, APlayedClipPresentsEveryFrameWithoutDrops) {
  if (!Open(PresenterPreference::kAuto) || !StartClip()) {
    return;
  }
  for (std::int64_t frame = 0; frame < kSmokeFrames; ++frame) {
    ASSERT_TRUE(PresentNext().ok()) << frame;
  }
  const DesktopPresenterStatistics statistics = Statistics();
  EXPECT_EQ(statistics.stats.presented_frames,
            static_cast<std::uint64_t>(kSmokeFrames));
  EXPECT_EQ(statistics.stats.dropped_frames, 0U);
  EXPECT_EQ(statistics.stats.repeated_refreshes, 0U);
  EXPECT_EQ(statistics.stats.submitted_refreshes,
            static_cast<std::uint64_t>(kSmokeFrames));
  EXPECT_FALSE(statistics.video_rect.width <= 0 ||
               statistics.video_rect.height <= 0);
  EXPECT_GT(statistics.target_pixels.width, 0);
  EXPECT_GT(statistics.target_pixels.height, 0);
}

}
}
