#include "lux/desktop_ui/desktop_window.h"

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_video.h>

#include <bitset>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "lux/desktop_ui/caption_frame.h"
#include "lux/desktop_ui/compose.h"
#include "lux/desktop_ui/desktop_ui.h"
#include "lux/desktop_ui/desktop_window_access.h"
#include "lux/desktop_ui/structure.h"
#include "penumbra/desktop/desktop_port.h"
#include "penumbra/desktop/desktop_window_control.h"
#include "penumbra/desktop/video/gpu_presenter.h"
#include "penumbra/desktop/video/sdl_session.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port.h"
#include "penumbra/interface/port_types.h"
#include "umbra/base/tick_clock.h"
#include "umbra/observability/log.h"
#include "umbra/player/player.h"
#include "umbra/player/port_access.h"
#include "umbra/player/settings_access.h"
#include "umbra/player/text_track.h"
#include "umbra/player_ui/player_ui_adapter.h"
#include "umbra/settings/settings_keys.h"
#include "umbra/settings/store.h"
#include "umbra/text/caption_preferences.h"
#include "umbra/ui/driver.h"
#include "umbra/ui/effect.h"
#include "umbra/ui/types.h"

namespace lux::desktop_ui {
namespace {

std::int64_t ToMicros(double seconds) {
  if (!std::isfinite(seconds)) {
    return 0;
  }
  constexpr auto kMax = std::numeric_limits<std::int64_t>::max() - 2;
  constexpr auto kMin = std::numeric_limits<std::int64_t>::min() + 2;
  if (seconds >= static_cast<double>(kMax) / 1'000'000.0) {
    return kMax;
  }
  if (seconds <= static_cast<double>(kMin) / 1'000'000.0) {
    return kMin;
  }
  return static_cast<std::int64_t>(std::llround(seconds * 1'000'000.0));
}

struct WindowLifetime {
  std::unique_ptr<penumbra::desktop::SdlVideoSession> session;
  std::unique_ptr<penumbra::desktop::SdlWindow> window;
};

}

void RefreshCaptionFrame(umbra::player::Player& player, penumbra::Port& port,
                         DesktopUi& ui, double media_time,
                         penumbra::CaptionPreferences& platform_preferences) {
  const auto platform = port.GetCaptionPreferences();
  if (platform.ok()) {
    platform_preferences = *platform;
  } else {
    LUX_LOG_EVERY_MS(kText, kWarning, kCaptionDiagnosticIntervalMs)
        << "Cannot read platform caption preferences: "
        << platform.status().message();
  }
  const auto settings =
      umbra::player::internal::SettingsAccess::Snapshot(player.settings());
  ui.SetCaptionPreferences(
      umbra::text::ResolveCaptionPreferences(settings, platform_preferences));
  ui.SetCaptionLayout(CaptionLayoutOptions{
      .avoid_controls = settings.Get(umbra::settings::kTextLayoutAvoidControls),
      .safe_area_percent = static_cast<int>(
          settings.Get(umbra::settings::kTextLayoutSafeAreaPercent))});
  std::vector<umbra::player::TextCue> cues;
  auto& tracks = player.text_tracks();
  for (std::size_t index = 0; index < tracks.length(); ++index) {
    const auto track = tracks.item(index);
    if (track == nullptr ||
        track->mode() != umbra::player::TextTrackMode::kShowing ||
        (track->kind() != umbra::player::TextTrackKind::kCaptions &&
         track->kind() != umbra::player::TextTrackKind::kSubtitles)) {
      continue;
    }
    auto active = track->active_cues();
    cues.insert(cues.end(), std::make_move_iterator(active.begin()),
                std::make_move_iterator(active.end()));
  }
  ui.SetCaptionCues(std::move(cues), ToMicros(media_time));
}

class DesktopWindow::Impl final
    : public penumbra::desktop::DesktopWindowObserver {
 public:
  Impl(umbra::player::Player& player, const umbra::base::TickClock& clock,
       std::unique_ptr<penumbra::desktop::SdlVideoSession> session,
       std::unique_ptr<penumbra::desktop::SdlWindow> window)
      : player_(player),
        window_(std::make_shared<WindowLifetime>(WindowLifetime{
            .session = std::move(session), .window = std::move(window)})),
        adapter_(player) {
    umbra::ui::UiDriver::Options options;
    options.config = umbra::player_ui::UiConfigFromSettings(
        player, umbra::ui::Layout::kDesktop, false);
    options.post_delayed_task = [this](std::function<void()> task,
                                       umbra::ui::Micros delay_us) {
      static_cast<void>(umbra::player::internal::PostControlTask(
          player_, std::move(task), absl::Microseconds(delay_us)));
    };
    driver_ = std::make_unique<umbra::ui::UiDriver>(clock, adapter_,
                                                    std::move(options));
  }

  Impl(const Impl&) = delete;
  Impl& operator=(const Impl&) = delete;

  ~Impl() override {
    alive_.reset();
    if (control_ != nullptr) {
      control_->DetachWindow(window_->window->get());
    }
    ui_.reset();
    presenter_ = nullptr;
  }

  bool Attach(std::shared_ptr<penumbra::Port> port,
              penumbra::desktop::DesktopWindowControl& control) {
    if (!control.AttachWindow(window_->window->get(), window_, *this)) {
      return false;
    }
    port_ = std::move(port);
    control_ = &control;
    return true;
  }

  void PresenterAttached(penumbra::desktop::GpuPresenter& presenter) override {
    ++ui_generation_;
    ui_.reset();
    presenter_ = &presenter;
    InitialiseUi();
  }

  void PresenterReleased() noexcept override {
    ++ui_generation_;
    ui_.reset();
    presenter_ = nullptr;
  }

  bool PumpEvents() {
    const std::weak_ptr<int> alive = alive_;
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
      if (alive.expired() || !HandleWindowEvent(event)) {
        return false;
      }
    }
    if (alive.expired()) {
      return false;
    }
    const bool received = SDL_WaitEventTimeout(&event, 8);
    return !alive.expired() && (!received || HandleWindowEvent(event));
  }

  bool RenderFrame() {
    const std::weak_ptr<int> alive = alive_;
    if (ui_ == nullptr) {
      return false;
    }
    const bool on_control_sequence =
        umbra::player::internal::RunsOnControlSequence(player_);
    if (alive.expired()) {
      return false;
    }
    if (!on_control_sequence) {
      LUX_LOG_EVERY_MS(kText, kWarning, kCaptionDiagnosticIntervalMs)
          << "Desktop frame requested outside the player control sequence";
      return false;
    }
    const auto generation = ui_generation_;
    const double media_time = player_.current_time();
    if (alive.expired() || ui_generation_ != generation || ui_ == nullptr) {
      return false;
    }
    RefreshCaptionFrame(player_, *port_, *ui_, media_time,
                        platform_preferences_);
    const bool animated = ui_->Frame();
    if (alive.expired()) {
      return false;
    }
    DrainHostEffects();
    if (alive.expired()) {
      return false;
    }
    if (ui_generation_ == generation && ui_ != nullptr) {
      const auto status = penumbra::desktop::PresentDesktopWindowFrame(
          *port_, window_->window->get(),
          penumbra::MediaTime::FromMicroseconds(ToMicros(media_time)));
      if (!status.ok() && !absl::IsFailedPrecondition(status)) {
        LUX_LOG_EVERY_MS(kRender, kWarning, kCaptionDiagnosticIntervalMs)
            << "Cannot present desktop frame: " << status.message();
      }
    }
    return animated;
  }

  [[nodiscard]] umbra::ui::UiDriver& Driver() { return *driver_; }

  [[nodiscard]] const DesktopUi* Ui() const { return ui_.get(); }

  [[nodiscard]] const DrawList* DrawCommands() const {
    return ui_ == nullptr ? nullptr : &ui_->GetDrawList();
  }

 private:
  bool HandleWindowEvent(const SDL_Event& event) {
    const std::weak_ptr<int> alive = alive_;
    if (event.type == SDL_EVENT_QUIT ||
        event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
      return false;
    }
    if (presenter_ != nullptr) {
      static_cast<void>(presenter_->HandleEvent(event));
      if (alive.expired()) {
        return false;
      }
    }
    if (event.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN ||
        event.type == SDL_EVENT_WINDOW_LEAVE_FULLSCREEN) {
      driver_->NotifyPresentation(event.type ==
                                          SDL_EVENT_WINDOW_ENTER_FULLSCREEN
                                      ? umbra::ui::PresentationMode::kFullscreen
                                      : umbra::ui::PresentationMode::kInline);
      if (alive.expired()) {
        return false;
      }
      DrainHostEffects();
      return !alive.expired();
    }
    if (ui_ != nullptr) {
      if (IsSeekGesture(event)) {
        RefreshSeekMode();
      }
      static_cast<void>(ui_->HandleEvent(event));
      if (alive.expired()) {
        return false;
      }
      DrainHostEffects();
      if (alive.expired()) {
        return false;
      }
    }
    return true;
  }

  static bool IsSeekGesture(const SDL_Event& event) {
    return event.type == SDL_EVENT_KEY_DOWN ||
           event.type == SDL_EVENT_MOUSE_BUTTON_DOWN ||
           event.type == SDL_EVENT_MOUSE_BUTTON_UP ||
           event.type == SDL_EVENT_FINGER_DOWN ||
           event.type == SDL_EVENT_FINGER_UP;
  }

  void RefreshSeekMode() {
    const auto mode = player_.settings().Get("playback.seek.default_mode");
    const auto* name =
        mode.has_value() ? std::get_if<std::string>(&*mode) : nullptr;
    driver_->SetDefaultSeekMode(name != nullptr && *name == "fast"
                                    ? umbra::ui::DefaultSeekMode::kFast
                                    : umbra::ui::DefaultSeekMode::kAccurate);
  }

  void InitialiseUi() {
    RefreshSeekMode();
    absl::StatusOr<std::unique_ptr<DesktopUi>> created =
        DesktopUi::Create(*presenter_, *driver_, DesktopUiOptions{});
    if (!created.ok()) {
      return;
    }
    ui_ = std::move(*created);
  }

  void DrainHostEffects() {
    const std::weak_ptr<int> alive = alive_;
    const auto generation = ui_generation_;
    while (const umbra::ui::SequencedEffect* queued =
               driver_->PeekHostEffect()) {
      const umbra::ui::Effect effect = queued->effect;
      driver_->PopHostEffect();
      ApplyHostEffect(effect);
      if (alive.expired() || ui_generation_ != generation) {
        return;
      }
    }
  }

  void ApplyHostEffect(const umbra::ui::Effect& effect) {
    if (const auto* presentation =
            std::get_if<umbra::ui::RequestPresentation>(&effect)) {
      if (presentation->mode !=
          umbra::ui::PresentationMode::kPictureInPicture) {
        SDL_SetWindowFullscreen(
            window_->window->get(),
            presentation->mode == umbra::ui::PresentationMode::kFullscreen);
        return;
      }
    }
    if (!unhandled_logged_.test(effect.index())) {
      unhandled_logged_.set(effect.index());
      LUX_LOG(kRender, kDebug)
          << "Desktop window has no handler for host effect " << effect.index();
    }
  }

  umbra::player::Player& player_;
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);
  std::shared_ptr<WindowLifetime> window_;
  std::shared_ptr<penumbra::Port> port_;
  penumbra::CaptionPreferences platform_preferences_;
  penumbra::desktop::DesktopWindowControl* control_ = nullptr;
  penumbra::desktop::GpuPresenter* presenter_ = nullptr;
  umbra::player_ui::PlayerUiAdapter adapter_;
  std::unique_ptr<umbra::ui::UiDriver> driver_;
  std::unique_ptr<DesktopUi> ui_;
  std::uint64_t ui_generation_ = 0;
  std::bitset<std::variant_size_v<umbra::ui::Effect>> unhandled_logged_;
};

std::unique_ptr<DesktopWindow> DesktopWindow::Create(
    umbra::player::Player& player, const DesktopWindowOptions& options) {
  return CreateWithClock(player, options, umbra::base::GetDefaultTickClock());
}

std::unique_ptr<DesktopWindow> DesktopWindow::CreateWithClock(
    umbra::player::Player& player, const DesktopWindowOptions& options,
    const umbra::base::TickClock& clock) {
  if (options.width <= 0 || options.height <= 0) {
    return nullptr;
  }
  auto session = penumbra::desktop::SdlVideoSession::Create(
      penumbra::desktop::SessionMode::kWindowed);
  if (!session.ok()) {
    return nullptr;
  }
  auto window = penumbra::desktop::SdlWindow::Create(
      **session, options.title,
      {.width = options.width, .height = options.height});
  if (!window.ok()) {
    return nullptr;
  }
  if (options.fullscreen && !SDL_SetWindowFullscreen((*window)->get(), true)) {
    return nullptr;
  }
  auto impl = std::make_unique<Impl>(player, clock, std::move(*session),
                                     std::move(*window));
  const std::shared_ptr<penumbra::Port> port =
      umbra::player::internal::GetPort(player);
  auto* control = port == nullptr
                      ? nullptr
                      : penumbra::desktop::GetDesktopWindowControl(*port);
  if (control == nullptr || !impl->Attach(port, *control)) {
    return nullptr;
  }
  return std::unique_ptr<DesktopWindow>(new DesktopWindow(std::move(impl)));
}

DesktopWindow::DesktopWindow(std::unique_ptr<Impl> impl)
    : impl_(std::move(impl)) {}

DesktopWindow::~DesktopWindow() = default;

bool DesktopWindow::PumpEvents() { return impl_->PumpEvents(); }

bool DesktopWindow::RenderFrame() { return impl_->RenderFrame(); }

const DesktopUi* internal::DesktopWindowAccess::Ui(
    const DesktopWindow& window) {
  return window.impl_->Ui();
}

umbra::ui::UiDriver& internal::DesktopWindowAccess::Driver(
    DesktopWindow& window) {
  return window.impl_->Driver();
}

std::unique_ptr<DesktopWindow> internal::DesktopWindowAccess::Create(
    umbra::player::Player& player, const DesktopWindowOptions& options,
    const umbra::base::TickClock& clock) {
  return DesktopWindow::CreateWithClock(player, options, clock);
}

const DrawList* internal::DesktopWindowAccess::DrawCommands(
    const DesktopWindow& window) {
  return window.impl_->DrawCommands();
}

}
