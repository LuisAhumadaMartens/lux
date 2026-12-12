#include "lux/desktop_ui/desktop_window.h"

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_timer.h>
#include <SDL3/SDL_video.h>

#include <algorithm>
#include <bitset>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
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
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/sdl_session.h"
#include "penumbra/desktop/video/window_presenter.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port.h"
#include "penumbra/interface/port_types.h"
#include "umbra/base/tick_clock.h"
#include "umbra/observability/log.h"
#include "umbra/player/caption_fonts.h"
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

constexpr std::int64_t kMaxPresentLeadNs = 100'000'000;

class RefreshObserver final : public penumbra::desktop::PresenterObserver {
 public:
  explicit RefreshObserver(
      std::function<void(const penumbra::desktop::RefreshDeadline&)> handler)
      : handler_(std::move(handler)) {}

  void Detach() { handler_ = nullptr; }

  void OnRefreshRateChanged(
      const penumbra::desktop::RefreshRate& rate) override {
    static_cast<void>(rate);
  }
  void OnPresented(const penumbra::desktop::PresentRecord& record) override {
    static_cast<void>(record);
  }
  void OnRefreshDue(
      const penumbra::desktop::RefreshDeadline& deadline) override {
    const auto handler = handler_;
    if (handler) {
      handler(deadline);
    }
  }

 private:
  std::function<void(const penumbra::desktop::RefreshDeadline&)> handler_;
};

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
  ui.SetCaptionFonts(umbra::player::internal::GetCaptionFonts(player));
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
        adapter_(player),
        refresh_observer_(std::make_shared<RefreshObserver>(
            [this](const penumbra::desktop::RefreshDeadline& deadline) {
              OnRefreshDue(deadline);
            })) {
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
    config_watch_ = umbra::player_ui::WatchUiConfig(
        player, umbra::ui::Layout::kDesktop, false,
        [driver = driver_.get()](umbra::ui::UiConfig updated) {
          driver->SetConfig(std::move(updated));
        });
  }

  Impl(const Impl&) = delete;
  Impl& operator=(const Impl&) = delete;

  ~Impl() override {
    alive_.reset();
    refresh_observer_->Detach();
    if (presenter_ != nullptr && link_driven_) {
      presenter_->SetObserver(nullptr);
      presenter_->RequestRefresh(penumbra::desktop::RefreshDemand::kSingle);
    }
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

  void PresenterAttached(
      penumbra::desktop::WindowPresenter& presenter) override {
    ++ui_generation_;
    ui_.reset();
    presenter_ = &presenter;
    link_driven_ = presenter.Capabilities().refresh_drive ==
                   penumbra::desktop::RefreshDrive::kDisplayLink;
    requested_continuous_ = false;
    drawn_ = std::nullopt;
    InitialiseUi();
    if (link_driven_) {
      presenter.SetObserver(refresh_observer_);
    }
  }

  void PresenterReleased() noexcept override {
    ++ui_generation_;
    ui_.reset();
    presenter_ = nullptr;
    link_driven_ = false;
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
    const std::optional<PreparedFrame> prepared = PrepareFrame();
    if (!prepared.has_value()) {
      return false;
    }
    if (link_driven_) {
      UpdateRefreshDemand(*prepared);
    } else if (prepared->presentable && OnScreen()) {
      PresentPrepared(*prepared, 0);
    }
    return prepared->animated;
  }

  [[nodiscard]] std::uint64_t RefreshCount() const { return refresh_count_; }
  [[nodiscard]] std::uint64_t EventCount() const { return event_count_; }

  [[nodiscard]] umbra::ui::UiDriver& Driver() { return *driver_; }

  [[nodiscard]] const DesktopUi* Ui() const { return ui_.get(); }

  [[nodiscard]] const DrawList* DrawCommands() const {
    return ui_ == nullptr ? nullptr : &ui_->GetDrawList();
  }

 private:
  struct PreparedFrame {
    bool animated = false;
    bool presentable = false;
    double media_time = 0.0;
  };

  struct DrawnState {
    DrawList list;
    std::int64_t media_us = 0;
    std::uint64_t events = 0;
  };

  std::optional<PreparedFrame> PrepareFrame() {
    const std::weak_ptr<int> alive = alive_;
    if (ui_ == nullptr) {
      return std::nullopt;
    }
    const bool on_control_sequence =
        umbra::player::internal::RunsOnControlSequence(player_);
    if (alive.expired()) {
      return std::nullopt;
    }
    if (!on_control_sequence) {
      LUX_LOG_EVERY_MS(kText, kWarning, kCaptionDiagnosticIntervalMs)
          << "Desktop frame requested outside the player control sequence";
      return std::nullopt;
    }
    const auto generation = ui_generation_;
    const double media_time = player_.current_time();
    if (alive.expired() || ui_generation_ != generation || ui_ == nullptr) {
      return std::nullopt;
    }
    RefreshCaptionFrame(player_, *port_, *ui_, media_time,
                        platform_preferences_);
    const bool animated = ui_->Frame();
    if (alive.expired()) {
      return std::nullopt;
    }
    DrainHostEffects();
    if (alive.expired()) {
      return std::nullopt;
    }
    return PreparedFrame{
        .animated = animated,
        .presentable = ui_generation_ == generation && ui_ != nullptr,
        .media_time = media_time};
  }

  void PresentPrepared(const PreparedFrame& prepared, std::int64_t lead_us) {
    const auto status = penumbra::desktop::PresentDesktopWindowFrame(
        *port_, window_->window->get(),
        penumbra::MediaTime::FromMicroseconds(ToMicros(prepared.media_time) +
                                              lead_us));
    if (!status.ok() && !absl::IsFailedPrecondition(status)) {
      LUX_LOG_EVERY_MS(kRender, kWarning, kCaptionDiagnosticIntervalMs)
          << "Cannot present desktop frame: " << status.message();
    }
  }

  [[nodiscard]] bool OnScreen() const {
    return penumbra::desktop::IsWindowOnScreen(window_->window->get());
  }

  [[nodiscard]] bool Playing() const {
    return !player_.paused() && !player_.ended();
  }

  [[nodiscard]] std::int64_t PresentLeadMicros(
      const penumbra::desktop::RefreshDeadline& deadline) const {
    if (!Playing()) {
      return 0;
    }
    const auto now_ns = static_cast<std::int64_t>(SDL_GetTicksNS());
    const std::int64_t lead_ns = std::clamp<std::int64_t>(
        deadline.target_present_ticks_ns - now_ns, 0, kMaxPresentLeadNs);
    return static_cast<std::int64_t>(std::llround(
        static_cast<double>(lead_ns) / 1000.0 * player_.playback_rate()));
  }

  void OnRefreshDue(const penumbra::desktop::RefreshDeadline& deadline) {
    if (!OnScreen()) {
      drawn_.reset();
      return;
    }
    const std::weak_ptr<int> alive = alive_;
    const std::optional<PreparedFrame> prepared = PrepareFrame();
    if (!prepared.has_value() || alive.expired() || !prepared->presentable) {
      return;
    }
    if (!OnScreen()) {
      drawn_.reset();
      return;
    }
    PresentPrepared(*prepared, PresentLeadMicros(deadline));
    if (alive.expired() || ui_ == nullptr) {
      return;
    }
    ++refresh_count_;
    drawn_ = DrawnState{.list = ui_->GetDrawList(),
                        .media_us = ToMicros(prepared->media_time),
                        .events = event_count_};
  }

  void UpdateRefreshDemand(const PreparedFrame& prepared) {
    if (presenter_ == nullptr || ui_ == nullptr || !prepared.presentable) {
      return;
    }
    const bool on_screen = OnScreen();
    if (!on_screen) {
      drawn_.reset();
    }
    if (on_screen && (prepared.animated || Playing())) {
      if (!requested_continuous_) {
        requested_continuous_ = true;
        presenter_->RequestRefresh(
            penumbra::desktop::RefreshDemand::kContinuous);
      }
      return;
    }
    const bool dirty =
        on_screen && (!drawn_.has_value() || drawn_->events != event_count_ ||
                      drawn_->media_us != ToMicros(prepared.media_time) ||
                      drawn_->list != ui_->GetDrawList());
    if (requested_continuous_ || dirty) {
      requested_continuous_ = false;
      presenter_->RequestRefresh(penumbra::desktop::RefreshDemand::kSingle);
    }
  }

  bool HandleWindowEvent(const SDL_Event& event) {
    const std::weak_ptr<int> alive = alive_;
    ++event_count_;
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

  void InitialiseUi() {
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
  penumbra::desktop::WindowPresenter* presenter_ = nullptr;
  umbra::player_ui::PlayerUiAdapter adapter_;
  std::unique_ptr<umbra::ui::UiDriver> driver_;
  umbra::player::Subscription config_watch_;
  std::shared_ptr<RefreshObserver> refresh_observer_;
  std::unique_ptr<DesktopUi> ui_;
  std::uint64_t ui_generation_ = 0;
  bool link_driven_ = false;
  bool requested_continuous_ = false;
  std::optional<DrawnState> drawn_;
  std::uint64_t event_count_ = 0;
  std::uint64_t refresh_count_ = 0;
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

std::uint64_t internal::DesktopWindowAccess::RefreshCount(
    const DesktopWindow& window) {
  return window.impl_->RefreshCount();
}

std::uint64_t internal::DesktopWindowAccess::EventCount(
    const DesktopWindow& window) {
  return window.impl_->EventCount();
}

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
