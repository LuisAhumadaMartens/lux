#include <SDL3/SDL_events.h>
#include <gtest/gtest.h>

#include <chrono>
#include <functional>
#include <memory>
#include <utility>

#include "absl/status/statusor.h"
#include "gpu_test_environment.h"
#include "lux/desktop_ui/desktop_window.h"
#include "penumbra/desktop/desktop_port.h"
#include "penumbra/desktop/desktop_window_control.h"
#include "penumbra/desktop/video/gpu_presenter.h"
#include "penumbra/desktop/video/sdl_session.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/port.h"
#include "penumbra/interface/port_types.h"
#include "umbra/player/player.h"
#include "umbra/player/player_access.h"

namespace lux::desktop_ui {
namespace {

class DesktopWindowLifetimeTest : public ::testing::Test {
 protected:
  void SetUp() override {
    auto port = penumbra::desktop::CreatePort();
    ASSERT_TRUE(port.ok()) << port.status();
    umbra::player::PlayerOptions options;
    options.post_task = [](const std::function<void()>&,
                           std::chrono::microseconds) {};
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

  std::unique_ptr<umbra::player::Player> player_;
  std::shared_ptr<penumbra::Port> port_;
  std::unique_ptr<DesktopWindow> window_;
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

}
}
