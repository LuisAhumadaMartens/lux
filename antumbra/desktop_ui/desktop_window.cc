#include "lux/desktop_ui/desktop_window.h"

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_video.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "lux/desktop_ui/caption_frame.h"
#include "lux/desktop_ui/compose.h"
#include "lux/desktop_ui/desktop_ui.h"
#include "lux/desktop_ui/desktop_window_access.h"
#include "lux/desktop_ui/player_menu.h"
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
#include "umbra/player/events.h"
#include "umbra/player/port_access.h"
#include "umbra/player/settings_access.h"
#include "umbra/player/text_track.h"
#include "umbra/player/time_ranges.h"
#include "umbra/settings/settings_keys.h"
#include "umbra/settings/store.h"
#include "umbra/text/caption_preferences.h"
#include "umbra/ui/effect.h"
#include "umbra/ui/input.h"
#include "umbra/ui/machine.h"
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

void DispatchUi(umbra::ui::UiMachine& machine, umbra::ui::EngineEvent event) {
  static_cast<void>(machine.Dispatch(umbra::ui::Input{std::move(event)}));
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
  Impl(umbra::player::Player& player,
       std::unique_ptr<penumbra::desktop::SdlVideoSession> session,
       std::unique_ptr<penumbra::desktop::SdlWindow> window)
      : player_(player),
        window_(std::make_shared<WindowLifetime>(WindowLifetime{
            .session = std::move(session), .window = std::move(window)})),
        machine_(umbra::base::GetDefaultTickClock(), {}) {}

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
    RunEffects();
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

  [[nodiscard]] umbra::ui::UiMachine& Machine() { return machine_; }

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
    if (ui_ != nullptr) {
      if (IsSeekGesture(event)) {
        RefreshSeekMode();
      }
      static_cast<void>(ui_->HandleEvent(event));
      if (alive.expired()) {
        return false;
      }
      RunEffects();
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
    machine_.SetDefaultSeekMode(name != nullptr && *name == "fast"
                                    ? umbra::ui::DefaultSeekMode::kFast
                                    : umbra::ui::DefaultSeekMode::kAccurate);
  }

  void InitialiseUi() {
    RefreshSeekMode();
    DispatchUi(machine_, umbra::ui::LoadStarted{});
    UpdateState();
    DesktopUiOptions options;
    options.window = window_->window->get();
    absl::StatusOr<std::unique_ptr<DesktopUi>> created =
        DesktopUi::Create(*presenter_, machine_, options);
    if (!created.ok()) {
      return;
    }
    ui_ = std::move(*created);
    ui_->SetEffectSink([this](const auto& effects) {
      pending_effects_.insert(pending_effects_.end(), effects.begin(),
                              effects.end());
    });
    AddListeners();
    RefreshMenu();
  }

  void RefreshMenu() {
    std::shared_ptr<const umbra::ui::MenuNode> menu = BuildPlayerMenu(
        player_.audio_tracks(), player_.video_tracks(), manual_quality_id_);
    if (menu_ != nullptr && *menu_ == *menu) {
      return;
    }
    menu_ = menu;
    static_cast<void>(
        machine_.Dispatch(umbra::ui::Input{umbra::ui::CatalogChange{
            umbra::ui::SetMenu{.root = std::move(menu)}}}));
  }

  void ApplyMenuChoice(const std::string& item_id) {
    const PlayerMenuChoice choice = ParsePlayerMenuChoice(item_id);
    switch (choice.action) {
      case PlayerMenuAction::kSelectAudio:
        static_cast<void>(player_.SelectAudioTrack(choice.track_id));
        break;
      case PlayerMenuAction::kSelectQuality:
        if (player_.SelectVideoTrack(choice.track_id)) {
          manual_quality_id_ = choice.track_id;
        }
        break;
      case PlayerMenuAction::kAutoQuality:
        if (player_.ClearVideoTrackSelection()) {
          manual_quality_id_.clear();
        }
        break;
      case PlayerMenuAction::kNone:
        break;
    }
    RefreshMenu();
  }

  void RunEffects() {
    const std::weak_ptr<int> alive = alive_;
    const auto generation = ui_generation_;
    auto effects = std::move(pending_effects_);
    pending_effects_.clear();
    for (const auto& sequenced : effects) {
      if (alive.expired() || ui_generation_ != generation) {
        break;
      }
      if (std::holds_alternative<umbra::ui::PlayerPlay>(sequenced.effect)) {
        player_.Play([](const auto&) {});
      } else if (std::holds_alternative<umbra::ui::PlayerPause>(
                     sequenced.effect)) {
        player_.Pause();
      } else if (const auto* seek =
                     std::get_if<umbra::ui::PlayerSeek>(&sequenced.effect)) {
        const double seconds =
            static_cast<double>(seek->position_us) / 1'000'000.0;
        static_cast<void>(seek->precise ? player_.set_current_time(seconds)
                                        : player_.FastSeek(seconds));
      } else if (const auto* volume = std::get_if<umbra::ui::PlayerSetVolume>(
                     &sequenced.effect)) {
        static_cast<void>(player_.set_volume(volume->volume));
      } else if (const auto* muted = std::get_if<umbra::ui::PlayerSetMuted>(
                     &sequenced.effect)) {
        player_.set_muted(muted->muted);
      } else if (const auto* choice =
                     std::get_if<umbra::ui::MenuChoice>(&sequenced.effect)) {
        ApplyMenuChoice(choice->item_id);
      }
    }
  }

  void UpdateState() {
    const double duration = player_.duration();
    DispatchUi(machine_,
               umbra::ui::DurationChanged{.duration_us = ToMicros(duration),
                                          .live = std::isinf(duration)});
    const umbra::player::TimeRanges seekable = player_.seekable();
    if (seekable.length() > 0U) {
      DispatchUi(machine_,
                 umbra::ui::SeekableChanged{
                     .start_us = ToMicros(seekable.start(0)),
                     .end_us = ToMicros(seekable.end(seekable.length() - 1U))});
    }
    const umbra::player::TimeRanges buffered = player_.buffered();
    std::vector<umbra::ui::TimeRange> ranges;
    ranges.reserve(buffered.length());
    for (std::size_t index = 0; index < buffered.length(); ++index) {
      ranges.push_back({.start_us = ToMicros(buffered.start(index)),
                        .end_us = ToMicros(buffered.end(index))});
    }
    DispatchUi(machine_, umbra::ui::BufferedChanged{std::move(ranges)});
    DispatchUi(machine_, umbra::ui::VolumeChanged{.volume = player_.volume(),
                                                  .muted = player_.muted()});
  }

  void AddListeners() {
    if (!subscriptions_.empty()) {
      return;
    }
    subscriptions_.push_back(
        player_.AddEventListener<umbra::player::CanPlayEvent>(
            [this](const auto&) {
              DispatchUi(machine_, umbra::ui::CanPlay{});
            }));
    subscriptions_.push_back(
        player_.AddEventListener<umbra::player::PlayingEvent>(
            [this](const auto&) {
              DispatchUi(machine_, umbra::ui::PlaybackStarted{});
            }));
    subscriptions_.push_back(
        player_.AddEventListener<umbra::player::PauseEvent>(
            [this](const auto&) {
              DispatchUi(machine_, umbra::ui::PlaybackPaused{});
            }));
    subscriptions_.push_back(
        player_.AddEventListener<umbra::player::WaitingEvent>(
            [this](const auto&) {
              DispatchUi(machine_, umbra::ui::Waiting{});
            }));
    subscriptions_.push_back(
        player_.AddEventListener<umbra::player::SeekingEvent>(
            [this](const auto&) {
              DispatchUi(machine_, umbra::ui::Seeking{});
            }));
    subscriptions_.push_back(
        player_.AddEventListener<umbra::player::SeekedEvent>(
            [this](const auto& event) {
              UpdateState();
              DispatchUi(machine_,
                         umbra::ui::Seeked{.position_us = ToMicros(
                                               event.state.current_time)});
            }));
    subscriptions_.push_back(
        player_.AddEventListener<umbra::player::TimeUpdateEvent>(
            [this](const auto& event) {
              UpdateState();
              DispatchUi(machine_,
                         umbra::ui::TimeUpdate{
                             .position_us = ToMicros(event.state.current_time),
                             .anchor_us = machine_.NowMicros()});
            }));
    subscriptions_.push_back(
        player_.AddEventListener<umbra::player::DurationChangeEvent>(
            [this](const auto& event) {
              DispatchUi(machine_,
                         umbra::ui::DurationChanged{
                             .duration_us = ToMicros(event.state.duration),
                             .live = std::isinf(event.state.duration)});
            }));
    subscriptions_.push_back(
        player_.AddEventListener<umbra::player::EndedEvent>(
            [this](const auto&) {
              DispatchUi(machine_, umbra::ui::PlaybackEnded{});
            }));
    subscriptions_.push_back(
        player_.AddEventListener<umbra::player::AudioTrackAddEvent>(
            [this](const auto&) { RefreshMenu(); }));
    subscriptions_.push_back(
        player_.AddEventListener<umbra::player::AudioTrackRemoveEvent>(
            [this](const auto&) { RefreshMenu(); }));
    subscriptions_.push_back(
        player_.AddEventListener<umbra::player::AudioTracksChangeEvent>(
            [this](const auto&) { RefreshMenu(); }));
    subscriptions_.push_back(
        player_.AddEventListener<umbra::player::VideoTrackAddEvent>(
            [this](const auto&) { RefreshMenu(); }));
    subscriptions_.push_back(
        player_.AddEventListener<umbra::player::VideoTrackRemoveEvent>(
            [this](const auto&) { RefreshMenu(); }));
    subscriptions_.push_back(
        player_.AddEventListener<umbra::player::VideoTracksChangeEvent>(
            [this](const auto&) { RefreshMenu(); }));
    subscriptions_.push_back(
        player_.AddEventListener<umbra::player::LoadStartEvent>(
            [this](const auto&) {
              manual_quality_id_.clear();
              RefreshMenu();
            }));
    subscriptions_.push_back(
        player_.AddEventListener<umbra::player::VolumeChangeEvent>(
            [this](const auto&) {
              DispatchUi(machine_,
                         umbra::ui::VolumeChanged{.volume = player_.volume(),
                                                  .muted = player_.muted()});
            }));
  }

  umbra::player::Player& player_;
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);
  std::shared_ptr<WindowLifetime> window_;
  std::shared_ptr<penumbra::Port> port_;
  penumbra::CaptionPreferences platform_preferences_;
  penumbra::desktop::DesktopWindowControl* control_ = nullptr;
  penumbra::desktop::GpuPresenter* presenter_ = nullptr;
  umbra::ui::UiMachine machine_;
  std::shared_ptr<const umbra::ui::MenuNode> menu_;
  std::string manual_quality_id_;
  std::unique_ptr<DesktopUi> ui_;
  std::uint64_t ui_generation_ = 0;
  std::vector<umbra::ui::SequencedEffect> pending_effects_;
  std::vector<umbra::player::Subscription> subscriptions_;
};

std::unique_ptr<DesktopWindow> DesktopWindow::Create(
    umbra::player::Player& player, const DesktopWindowOptions& options) {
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
  auto impl =
      std::make_unique<Impl>(player, std::move(*session), std::move(*window));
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

umbra::ui::UiMachine& internal::DesktopWindowAccess::Machine(
    DesktopWindow& window) {
  return window.impl_->Machine();
}

const DrawList* internal::DesktopWindowAccess::DrawCommands(
    const DesktopWindow& window) {
  return window.impl_->DrawCommands();
}

}
