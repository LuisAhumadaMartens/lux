#include "lux/desktop_ui/desktop_window.h"

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_locale.h>
#include <SDL3/SDL_misc.h>
#include <SDL3/SDL_stdinc.h>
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
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "lux/desktop_ui/accessibility_bridge.h"
#include "lux/desktop_ui/caption_frame.h"
#include "lux/desktop_ui/compose.h"
#include "lux/desktop_ui/desktop_theme.h"
#include "lux/desktop_ui/desktop_ui.h"
#include "lux/desktop_ui/desktop_window_access.h"
#include "lux/desktop_ui/motion.h"
#include "lux/desktop_ui/playback_pressure.h"
#include "lux/desktop_ui/strings.h"
#include "lux/desktop_ui/structure.h"
#include "lux/desktop_ui/video_effects.h"
#include "lux/desktop_ui/window_sizing.h"
#include "lux/desktop_ui/window_theme_store.h"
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
#include "umbra/player/linear_ad_playback.h"
#include "umbra/player/player.h"
#include "umbra/player/port_access.h"
#include "umbra/player/settings_access.h"
#include "umbra/player/text_track.h"
#include "umbra/player_ui/player_ui_adapter.h"
#include "umbra/player_ui/theme_presentation.h"
#include "umbra/settings/settings_keys.h"
#include "umbra/settings/store.h"
#include "umbra/text/caption_preferences.h"
#include "umbra/theme/colour.h"
#include "umbra/theme/feed.h"
#include "umbra/theme/store.h"
#include "umbra/theme/theme_files.h"
#include "umbra/ui/driver.h"
#include "umbra/ui/effect.h"
#include "umbra/ui/sizing.h"
#include "umbra/ui/state.h"
#include "umbra/ui/types.h"

#ifdef LUX_DESKTOP_ADS
#include "lux/desktop_ui/desktop_ad_session.h"
#include "umbra/ads/beacon_dispatcher.h"
#endif

namespace lux::desktop_ui {
namespace {

bool SystemRightToLeft() {
  int count = 0;
  SDL_Locale** locales = SDL_GetPreferredLocales(&count);
  const std::span<SDL_Locale* const> list(
      locales,
      locales != nullptr && count > 0 ? static_cast<std::size_t>(count) : 0);
  const bool rtl = !list.empty() && list.front() != nullptr &&
                   list.front()->language != nullptr &&
                   IsRightToLeftLanguage(list.front()->language);
  SDL_free(static_cast<void*>(locales));
  return rtl;
}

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
constexpr std::size_t kMaxCaptionBitmaps = 8;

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

struct HostLifetime {
  std::weak_ptr<void> window;
  std::weak_ptr<void> player;

  [[nodiscard]] bool Expired() const {
    return window.expired() || player.expired();
  }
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
  if (const absl::Status status =
          ui.SetSystemFontProvider(port.GetSystemFontProvider());
      !status.ok()) {
    LUX_LOG_EVERY_MS(kText, kWarning, kCaptionDiagnosticIntervalMs)
        << "Cannot use the platform fonts: " << status.message();
  }
  ui.SetCaptionFonts(umbra::player::internal::GetCaptionFonts(player));
  ui.SetCaptionPreferences(
      umbra::text::ResolveCaptionPreferences(settings, platform_preferences));
  ui.SetCaptionLayout(CaptionLayoutOptions{
      .avoid_controls = settings.Get(umbra::settings::kTextLayoutAvoidControls),
      .safe_area_percent = static_cast<int>(
          settings.Get(umbra::settings::kTextLayoutSafeAreaPercent))});
  std::vector<umbra::player::TextCue> cues;
  std::vector<std::shared_ptr<const umbra::player::BitmapCue>> bitmaps;
  std::vector<std::string> languages;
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
    if (!settings.Get(umbra::settings::kTextAssEnabled)) {
      std::erase_if(active, [](const umbra::player::TextCue& cue) {
        return cue.ass_placement != umbra::player::AssCuePlacement::kNotAss;
      });
    }
    cues.insert(cues.end(), std::make_move_iterator(active.begin()),
                std::make_move_iterator(active.end()));
    languages.resize(cues.size(), track->language());
    for (auto& bitmap : track->ActiveBitmapCues(media_time)) {
      if (bitmaps.size() < kMaxCaptionBitmaps) {
        bitmaps.push_back(std::move(bitmap));
      }
    }
  }
  ui.SetCaptionBitmaps(std::move(bitmaps));
  ui.SetCaptionCues(std::move(cues), ToMicros(media_time),
                    std::move(languages));
}

class DesktopWindow::Impl final
    : public penumbra::desktop::DesktopWindowObserver,
      public std::enable_shared_from_this<Impl> {
 public:
  Impl(umbra::player::Player& player, const umbra::base::TickClock& clock,
       std::unique_ptr<penumbra::desktop::SdlVideoSession> session,
       std::unique_ptr<penumbra::desktop::SdlWindow> window)
      : player_(player),
        lifetime_{
            .window = alive_,
            .player = umbra::player::internal::LinearAdPlayerLifetime(player)},
        window_(std::make_shared<WindowLifetime>(WindowLifetime{
            .session = std::move(session), .window = std::move(window)})),
        adapter_(player),
        aspect_(window_->window->get()),
        refresh_observer_(std::make_shared<RefreshObserver>(
            [this](const penumbra::desktop::RefreshDeadline& deadline) {
              OnRefreshDue(deadline);
            })) {
    umbra::ui::UiDriver::Options options;
    const bool rtl = SystemRightToLeft();
    themes_ =
        MakeWindowThemeStore(umbra::player_ui::ThemeCryptoProvider(player));
    theme_request_ = ThemeRequestFrom(
        umbra::player::internal::SettingsAccess::Snapshot(player.settings()));
    OpenTheme();
    options.config = umbra::player_ui::UiConfigFromSettings(
        player, umbra::ui::Layout::kDesktop, rtl);
    options.config.theme_layout = theme_.layout;
    options.post_delayed_task = [this](std::function<void()> task,
                                       umbra::ui::Micros delay_us) {
      static_cast<void>(umbra::player::internal::PostControlTask(
          player_, std::move(task), absl::Microseconds(delay_us)));
    };
    driver_ = std::make_unique<umbra::ui::UiDriver>(clock, adapter_,
                                                    std::move(options));
    config_watch_ = umbra::player_ui::WatchUiConfig(
        player, umbra::ui::Layout::kDesktop, rtl,
        [this](umbra::ui::UiConfig updated) {
          updated.theme_layout = theme_.layout;
          updated.animated_slots = driver_->Config().animated_slots;
          updated.reduced_animation_slots =
              driver_->Config().reduced_animation_slots;
          driver_->SetConfig(std::move(updated));
        });
    ShareTheme();
  }

  Impl(const Impl&) = delete;
  Impl& operator=(const Impl&) = delete;

  ~Impl() override {
    alive_.reset();
    refresh_observer_->Detach();
#ifdef LUX_DESKTOP_ADS
    ad_session_.reset();
#endif
    if (presenter_ != nullptr && link_driven_) {
      presenter_->SetObserver(nullptr);
      presenter_->RequestRefresh(penumbra::desktop::RefreshDemand::kSingle);
    }
    if (control_ != nullptr) {
      control_->DetachWindow(window_->window->get());
    }
    ui_.reset();
    presenter_ = nullptr;
    if (const auto player = lifetime_.player.lock();
        player != nullptr && control_ != nullptr) {
      umbra::player::internal::SettingsAccess::ClearTheme(player_.settings());
    }
  }

  bool Attach(std::shared_ptr<penumbra::Port> port,
              penumbra::desktop::DesktopWindowControl& control) {
    if (!control.AttachWindow(window_->window->get(), window_, *this)) {
      return false;
    }
    port_ = std::move(port);
    control_ = &control;
    ApplyThemeSettings();
    ReloadConfig();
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
    presenter.SetAmbientEffects(video_effects_.Effects());
    InitialiseUi();
    if (link_driven_) {
      presenter.SetObserver(refresh_observer_);
    }
  }

  void PresenterReleased() noexcept override {
    ++ui_generation_;
    if (ui_ != nullptr) {
      palette_ = ui_->ThemePalette();
    }
    ui_.reset();
    presenter_ = nullptr;
    link_driven_ = false;
  }

  void StartSizing(bool fullscreen) {
    fullscreen_ = fullscreen;
    ApplySizing();
  }

  bool PumpEvents() {
    const HostLifetime alive = lifetime_;
    SDL_Event event;
    while (SDL_PollEvent(&event)) {
      if (alive.Expired() || !HandleWindowEvent(event)) {
        return false;
      }
    }
    if (alive.Expired()) {
      return false;
    }
    const bool received = SDL_WaitEventTimeout(&event, 8);
    if (alive.Expired() || (received && !HandleWindowEvent(event))) {
      return false;
    }
#ifdef LUX_DESKTOP_ADS
    if (!alive.Expired()) {
      TickAd();
    }
#endif
    return !alive.Expired();
  }

  bool RenderFrame() {
    const HostLifetime alive = lifetime_;
#ifdef LUX_DESKTOP_ADS
    TickAd();
    if (alive.Expired()) {
      return false;
    }
#endif
    if (OnControlSequence()) {
      ApplySizing();
    }
    if (alive.Expired()) {
      return false;
    }
    const std::optional<PreparedFrame> prepared = PrepareFrame();
    if (!prepared.has_value()) {
      return false;
    }
    if (link_driven_) {
      UpdateRefreshDemand(*prepared);
    } else if (prepared->presentable && OnScreen()) {
      PresentFrame(0);
    }
    return prepared->animated;
  }

  bool PlayVast(std::string_view response,
                std::function<void(std::string_view)> on_error,
                std::function<void(const std::string&)> open_click_through) {
#ifdef LUX_DESKTOP_ADS
    if (ad_call_active_ || !OnControlSequence()) {
      return false;
    }
    if (ad_session_ && ad_session_->Done()) {
      ad_session_.reset();
    }
    if (ad_session_) {
      return false;
    }
    int width = 0;
    int height = 0;
    if (!SDL_GetWindowSizeInPixels(window_->window->get(), &width, &height)) {
      return false;
    }
    const AdCall call(*this);
    if (!ad_beacons_) {
      ad_beacons_ = CreateDesktopAdBeacons(player_, *port_);
    }
    auto session = std::make_unique<DesktopAdSession>(
        player_, *port_, *driver_, width, height, ad_beacons_,
        std::move(open_click_through));
    const bool accepted = session->Play(response, std::move(on_error));
    if (!session->Done()) {
      ad_session_ = std::move(session);
    }
    return accepted;
#else
    static_cast<void>(response);
    static_cast<void>(on_error);
    static_cast<void>(open_click_through);
    return false;
#endif
  }

  void ResizeAd() {
#ifdef LUX_DESKTOP_ADS
    int width = 0;
    int height = 0;
    if (ad_session_ &&
        SDL_GetWindowSizeInPixels(window_->window->get(), &width, &height)) {
      ad_session_->Resize(width, height);
    }
#endif
  }

  VideoEffectStatus RegisterVideoEffect(const VideoEffect& effect) {
    const VideoEffectStatus status = video_effects_.Register(effect);
    if (status == VideoEffectStatus::kRegistered && presenter_ != nullptr) {
      presenter_->SetAmbientEffects(video_effects_.Effects());
      presenter_->RequestRefresh(penumbra::desktop::RefreshDemand::kSingle);
    }
    return status;
  }

  void ResumeAd() {
#ifdef LUX_DESKTOP_ADS
    if (!ad_call_active_ && OnControlSequence() && ad_session_) {
      const AdCall call(*this);
      ad_session_->Resume();
    }
#endif
  }

  [[nodiscard]] std::uint64_t RefreshCount() const { return refresh_count_; }
  [[nodiscard]] std::uint64_t EventCount() const { return event_count_; }

  [[nodiscard]] umbra::ui::UiDriver& Driver() { return *driver_; }

  void SetConditionsReader(PlaybackPressureReporter::ConditionsReader read) {
    pressure_.SetConditionsReader(std::move(read));
  }

  [[nodiscard]] const DesktopUi* Ui() const { return ui_.get(); }

  ThemeReport RegisterTheme(const ThemeRegistration& registration) {
    FollowThemeSettings();
    const std::string bundle(registration.bundle.begin(),
                             registration.bundle.end());
    umbra::theme::RegisteredTheme registered;
    std::vector<umbra::theme::Diagnostic> diagnostics;
    const bool accepted = themes_->Register(
        umbra::theme::RegistrationRequest{
            .bundle = bundle,
            .expected_digest = registration.expected_digest,
            .require_signature = theme_request_.require_signature,
            .allow_downgrade = registration.allow_downgrade,
            .allow_publisher_change = registration.allow_publisher_change},
        registered, diagnostics);
    bool applied = false;
    if (accepted && !lifetime_.Expired() &&
        themes_->Resolve(DesktopSelection(theme_request_)) == registered.id) {
      std::string selected;
      applied = SelectTheme(selected, diagnostics);
    }
    theme_report_ = MakeThemeReport(ThemeOperation::kRegistration, applied,
                                    std::move(registered.id), diagnostics);
    theme_report_.registered = accepted;
    theme_report_.version = std::move(registered.version);
    return theme_report_;
  }

  ThemeReport LatestThemeReport() {
    FollowThemeSettings();
    return theme_report_;
  }

  void InstallThemeStore(std::unique_ptr<umbra::theme::ThemeStore> store) {
    themes_ = std::move(store);
    draws_unverified_theme_ = false;
  }

  [[nodiscard]] internal::ActiveTheme Theme() const {
    return {.theme = theme_.id,
            .layout =
                theme_.layout == nullptr ? std::string() : theme_.layout->name,
            .palette = std::string(umbra::theme::PaletteIdentifier(
                ui_ != nullptr ? ui_->ThemePalette() : palette_))};
  }

  [[nodiscard]] const DrawList* DrawCommands() const {
    return ui_ == nullptr ? nullptr : &ui_->GetDrawList();
  }

 private:
  struct PreparedFrame {
    bool animated = false;
    bool presentable = false;
    double media_time = 0.0;
    double playback_rate = 1.0;
    bool playing = false;
  };

  struct DrawnState {
    DrawList list;
    std::int64_t media_us = 0;
    std::uint64_t events = 0;
  };

  [[nodiscard]] bool OnControlSequence() const {
    const HostLifetime alive = lifetime_;
    return !alive.Expired() &&
           umbra::player::internal::RunsOnControlSequence(player_) &&
           !alive.Expired();
  }

#ifdef LUX_DESKTOP_ADS
  class AdCall {
   public:
    explicit AdCall(Impl& host) : host_(host.shared_from_this()) {
      host_->ad_call_active_ = true;
    }
    ~AdCall() { host_->ad_call_active_ = false; }
    AdCall(const AdCall&) = delete;
    AdCall& operator=(const AdCall&) = delete;

   private:
    std::shared_ptr<Impl> host_;
  };

  void TickAd() {
    if (ad_session_ && !ad_call_active_ && OnControlSequence()) {
      const HostLifetime alive = lifetime_;
      DrainHostEffects();
      if (alive.Expired() || !ad_session_) {
        return;
      }
      const AdCall call(*this);
      ad_session_->Tick();
      if (ad_session_->Done()) {
        ad_session_.reset();
      }
    }
  }

  bool ReadAdClock(PreparedFrame& frame) {
    if (!ad_session_) {
      return false;
    }
    const AdCall call(*this);
    const auto creative = ad_session_->Playback();
    if (!creative) {
      return false;
    }
    if (creative->position.is_finite()) {
      frame.media_time =
          static_cast<double>(creative->position.InMicroseconds()) /
          1'000'000.0;
    }
    frame.playing = !creative->paused && !creative->complete;
    return true;
  }
#endif

  std::optional<PreparedFrame> PrepareFrame() {
    const HostLifetime alive = lifetime_;
    if (alive.Expired() || ui_ == nullptr) {
      return std::nullopt;
    }
    const bool on_control_sequence =
        umbra::player::internal::RunsOnControlSequence(player_);
    if (alive.Expired()) {
      return std::nullopt;
    }
    if (!on_control_sequence) {
      LUX_LOG_EVERY_MS(kText, kWarning, kCaptionDiagnosticIntervalMs)
          << "Desktop frame requested outside the player control sequence";
      return std::nullopt;
    }
    const auto generation = ui_generation_;
    PreparedFrame frame;
    bool presenting_ad = false;
#ifdef LUX_DESKTOP_ADS
    if (ad_call_active_) {
      return std::nullopt;
    }
    presenting_ad = ReadAdClock(frame);
    if (alive.Expired() || ui_generation_ != generation || ui_ == nullptr) {
      return std::nullopt;
    }
#endif
    if (!presenting_ad) {
      frame.media_time = player_.current_time();
      if (alive.Expired() || ui_generation_ != generation || ui_ == nullptr) {
        return std::nullopt;
      }
      frame.playing = !player_.paused() && !player_.ended();
      frame.playback_rate = player_.playback_rate();
    }
    if (alive.Expired() || ui_generation_ != generation || ui_ == nullptr) {
      return std::nullopt;
    }
    if (presenting_ad) {
      ui_->SetCaptionBitmaps({});
      ui_->SetCaptionCues({}, ToMicros(frame.media_time));
    } else {
      RefreshCaptionFrame(player_, *port_, *ui_, frame.media_time,
                          platform_preferences_);
    }
    RefreshAppearance();
    frame.animated = ui_->Frame();
    if (alive.Expired()) {
      return std::nullopt;
    }
    DrainHostEffects();
    if (alive.Expired()) {
      return std::nullopt;
    }
    frame.presentable = ui_generation_ == generation && ui_ != nullptr;
    return frame;
  }

  void ApplySizing() {
    const umbra::ui::UiState& state = driver_->State();
    if (fullscreen_ || !std::holds_alternative<umbra::ui::presentation::Inline>(
                           state.presentation)) {
      aspect_.Release();
      return;
    }
    const umbra::ui::SizingConfig& config = driver_->Config().size;
    const umbra::ui::PreferredRatio preferred =
        umbra::ui::PreferredAspectRatio(state, config);
    aspect_.Keep({.mode = config.mode,
                  .ratio = preferred.ratio,
                  .latched = preferred.latched});
  }

  void FollowThemeSettings() {
    if (lifetime_.Expired()) {
      return;
    }
    RefreshTheme(
        umbra::player::internal::SettingsAccess::Snapshot(player_.settings()));
  }

  static ThemeReport MakeThemeReport(
      ThemeOperation operation, bool applied, std::string id,
      const std::vector<umbra::theme::Diagnostic>& diagnostics) {
    ThemeReport report{.operation = operation,
                       .registered = false,
                       .applied = applied,
                       .id = std::move(id),
                       .version = {},
                       .diagnostics = {}};
    report.diagnostics.reserve(diagnostics.size());
    for (const umbra::theme::Diagnostic& diagnostic : diagnostics) {
      report.diagnostics.push_back(ThemeDiagnostic{
          .severity = diagnostic.severity == umbra::theme::Severity::kError
                          ? ThemeSeverity::kError
                          : ThemeSeverity::kWarning,
          .rule = diagnostic.rule,
          .file = diagnostic.file,
          .member = diagnostic.member,
          .message = diagnostic.message});
    }
    return report;
  }

  static void LogThemeProblems(
      const std::vector<umbra::theme::Diagnostic>& diagnostics) {
    for (const umbra::theme::Diagnostic& diagnostic : diagnostics) {
      if (diagnostic.severity == umbra::theme::Severity::kError) {
        LUX_LOG(kRender, kWarning) << "Theme: " << diagnostic.message;
      }
    }
  }

  static ThemeRequest ThemeRequestFrom(
      const umbra::settings::Snapshot& snapshot) {
    return ThemeRequest{
        .id = snapshot.Get(umbra::settings::kUiThemeId),
        .options = snapshot.Get(umbra::settings::kUiThemeOptions),
        .layout = snapshot.Get(umbra::settings::kUiLayoutDesktop),
        .require_signature = snapshot.Get(umbra::settings::kUiThemeSignature) ==
                             umbra::settings::UiThemeSignature::kRequired};
  }

  void OpenTheme() {
    absl::StatusOr<DesktopTheme> opened =
        OpenStartupTheme(*themes_, theme_request_);
    const std::string wanted =
        themes_->Resolve(DesktopSelection(theme_request_));
    if (!opened.ok()) {
      LUX_LOG(kRender, kError)
          << "Cannot open a theme: " << opened.status().message();
      theme_ = {};
      theme_report_ =
          MakeThemeReport(ThemeOperation::kSelection, false, wanted, {});
      ApplyThemeSettings();
      return;
    }
    theme_ = *std::move(opened);
    LogThemeProblems(theme_.diagnostics);
    theme_report_ =
        MakeThemeReport(ThemeOperation::kSelection, !theme_.fell_back, wanted,
                        theme_.diagnostics);
    ApplyThemeSettings();
  }

  void ApplyThemeSettings() {
    if (control_ == nullptr) {
      return;
    }
    if (theme_.feed == nullptr) {
      umbra::player::internal::SettingsAccess::ClearTheme(player_.settings());
      return;
    }
    if (const absl::Status applied =
            umbra::player::internal::SettingsAccess::ReplaceTheme(
                player_.settings(), theme_.feed->Settings());
        !applied.ok()) {
      LUX_LOG(kRender, kWarning)
          << "Cannot apply the settings of the theme: " << applied.message();
      umbra::player::internal::SettingsAccess::ClearTheme(player_.settings());
    }
  }

  bool SelectTheme(std::string& id,
                   std::vector<umbra::theme::Diagnostic>& diagnostics) {
    return umbra::theme::SelectUnderSignaturePolicy(
        *themes_, DesktopSelection(theme_request_), draws_unverified_theme_, id,
        [this, &diagnostics](const umbra::theme::ThemeSelection& selection) {
          return AdoptTheme(selection, diagnostics);
        });
  }

  bool AdoptTheme(const umbra::theme::ThemeSelection& selection,
                  std::vector<umbra::theme::Diagnostic>& diagnostics) {
    DesktopTheme next;
    next.id = themes_->Resolve(selection);
    next.feed = themes_->Open(selection, diagnostics);
    if (next.feed == nullptr) {
      return false;
    }
    next.layout =
        SelectDesktopLayout(*next.feed, theme_request_.layout, diagnostics);
    if (ui_ != nullptr) {
      if (const absl::Status applied =
              ui_->SetTheme(next.feed, ui_->Contexts());
          !applied.ok()) {
        umbra::theme::ReportRenderFailure(diagnostics,
                                          std::string(applied.message()));
        return false;
      }
    }
    theme_ = std::move(next);
    ApplyThemeSettings();
    ReloadConfig();
    ShareTheme();
    return true;
  }

  void ApplyLayout() {
    if (theme_.feed == nullptr) {
      return;
    }
    std::vector<umbra::theme::Diagnostic> diagnostics;
    theme_.layout =
        SelectDesktopLayout(*theme_.feed, theme_request_.layout, diagnostics);
    LogThemeProblems(diagnostics);
    ReloadConfig();
  }

  void ShareTheme() {
    if (ui_ != nullptr) {
      palette_ = ui_->ThemePalette();
    }
    if (theme_.feed == nullptr) {
      return;
    }
    umbra::player_ui::ShareThemePresentation(
        player_, *theme_.feed,
        ui_ != nullptr ? ui_->Contexts() : umbra::theme::Contexts{});
  }

  void RefreshTheme(const umbra::settings::Snapshot& snapshot) {
    ThemeRequest request = ThemeRequestFrom(snapshot);
    if (request == theme_request_) {
      return;
    }
    ThemeRequest moved = theme_request_;
    moved.layout = request.layout;
    const bool layout_changed = request.layout != theme_request_.layout;
    const bool only_layout_changed = request == moved;
    theme_request_ = std::move(request);
    if (only_layout_changed) {
      ApplyLayout();
      return;
    }
    std::string id;
    std::vector<umbra::theme::Diagnostic> diagnostics;
    const bool applied = SelectTheme(id, diagnostics);
    LogThemeProblems(diagnostics);
    theme_report_ = MakeThemeReport(ThemeOperation::kSelection, applied,
                                    std::move(id), diagnostics);
    if (!applied && layout_changed) {
      ApplyLayout();
    }
  }

  void ReloadConfig() {
    umbra::ui::UiConfig config = umbra::player_ui::UiConfigFromSettings(
        player_, umbra::ui::Layout::kDesktop, driver_->Config().rtl);
    config.theme_layout = theme_.layout;
    driver_->SetConfig(std::move(config));
  }

  void RefreshAppearance() {
    const umbra::settings::Snapshot snapshot =
        umbra::player::internal::SettingsAccess::Snapshot(player_.settings());
    RefreshTheme(snapshot);
    const auto preference = snapshot.Get(umbra::settings::kUiMotionReduce);
    const bool system_reduced =
        preference == umbra::settings::UiMotionReduce::kPlatform &&
        system_motion_.Reduced(driver_->NowMicros());
    const bool was_reduced = ui_->Contexts().reduced_motion;
    ui_->SetReducedMotion(ReducesMotion(preference, system_reduced));
    if (ui_->Contexts().reduced_motion != was_reduced ||
        ui_->ThemePalette() != palette_) {
      ShareTheme();
    }
    ReportSystemMotion(*driver_, preference, system_reduced);
    pressure_.Report(*driver_,
                     umbra::player::internal::ReadPlaybackPressure(player_));
    ui_->SetGlassSurfaces(
        snapshot.Get(umbra::settings::kUiSurfaceGlassEnabled) &&
        !driver_->State().environment.low_memory);
  }

  void PresentFrame(std::int64_t lead_us) {
    const auto time = umbra::player::internal::PresentationTime(player_);
    const auto status = penumbra::desktop::PresentDesktopWindowFrame(
        *port_, window_->window->get(),
        time + penumbra::TimeDelta::FromMicroseconds(lead_us),
        umbra::player::internal::ShowsProtectedContent(player_));
    if (!status.ok() && !absl::IsFailedPrecondition(status)) {
      LUX_LOG_EVERY_MS(kRender, kWarning, kCaptionDiagnosticIntervalMs)
          << "Cannot present desktop frame: " << status.message();
    }
  }

  [[nodiscard]] bool OnScreen() const {
    return penumbra::desktop::IsWindowOnScreen(window_->window->get());
  }

  [[nodiscard]] static std::int64_t PresentLeadMicros(
      const penumbra::desktop::RefreshDeadline& deadline,
      const PreparedFrame& prepared) {
    if (!prepared.playing) {
      return 0;
    }
    const auto now_ns = static_cast<std::int64_t>(SDL_GetTicksNS());
    const std::int64_t lead_ns = std::clamp<std::int64_t>(
        deadline.target_present_ticks_ns - now_ns, 0, kMaxPresentLeadNs);
    return static_cast<std::int64_t>(std::llround(
        static_cast<double>(lead_ns) / 1000.0 * prepared.playback_rate));
  }

  void OnRefreshDue(const penumbra::desktop::RefreshDeadline& deadline) {
    if (!OnScreen()) {
      drawn_.reset();
      return;
    }
    const HostLifetime alive = lifetime_;
    const std::optional<PreparedFrame> prepared = PrepareFrame();
    if (!prepared.has_value() || alive.Expired() || !prepared->presentable) {
      return;
    }
    if (!OnScreen()) {
      drawn_.reset();
      return;
    }
    PresentFrame(PresentLeadMicros(deadline, *prepared));
    if (alive.Expired() || ui_ == nullptr) {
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
    if (on_screen && (prepared.animated || prepared.playing)) {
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
    const HostLifetime alive = lifetime_;
    ++event_count_;
    if (event.type == SDL_EVENT_QUIT ||
        event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
      return false;
    }
    if (presenter_ != nullptr) {
      static_cast<void>(presenter_->HandleEvent(event));
      if (alive.Expired()) {
        return false;
      }
    }
    if (event.type == SDL_EVENT_WINDOW_LEAVE_FULLSCREEN) {
      RestoreWindowedSize();
    }
    if (event.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN ||
        event.type == SDL_EVENT_WINDOW_LEAVE_FULLSCREEN) {
      fullscreen_ = event.type == SDL_EVENT_WINDOW_ENTER_FULLSCREEN;
      driver_->NotifyPresentation(fullscreen_
                                      ? umbra::ui::PresentationMode::kFullscreen
                                      : umbra::ui::PresentationMode::kInline);
      if (alive.Expired()) {
        return false;
      }
      ApplySizing();
      DrainHostEffects();
      return !alive.Expired();
    }
    if (event.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) {
      ResizeAd();
    }
    if (ui_ != nullptr) {
      std::vector<std::string> seek_devices;
      if (event.type == SDL_EVENT_MOUSE_BUTTON_UP ||
          event.type == SDL_EVENT_FINGER_UP) {
        seek_devices = umbra::player::internal::SettingsAccess::Snapshot(
                           player_.settings())
                           .Get(umbra::settings::kUiDoubleTapSeekDevices);
      }
      static_cast<void>(ui_->HandleEvent(event, seek_devices));
      if (alive.Expired()) {
        return false;
      }
      DrainHostEffects();
      if (alive.Expired()) {
        return false;
      }
    }
    return true;
  }

  void InitialiseUi() {
    absl::StatusOr<std::unique_ptr<DesktopUi>> created = DesktopUi::Create(
        *presenter_, *driver_,
        DesktopUiOptions{
            .theme = theme_.feed, .contexts = {}, .locale = Locale::kEnglish});
    if (!created.ok()) {
      return;
    }
    ui_ = std::move(*created);
    ShareTheme();
    DesktopUi* const ui = ui_.get();
    ui_->SetAccessibilityBridge(CreatePlatformAccessibilityBridge(
        window_->window->get(), [ui](const AccessibilityRequest& request) {
          static_cast<void>(ui->HandleAccessibilityRequest(request));
        }));
  }

  void DrainHostEffects() {
#ifdef LUX_DESKTOP_ADS
    if (ad_call_active_) {
      return;
    }
#endif
    const HostLifetime alive = lifetime_;
    const auto generation = ui_generation_;
    while (const umbra::ui::SequencedEffect* queued =
               driver_->PeekHostEffect()) {
      const umbra::ui::Effect effect = queued->effect;
      driver_->PopHostEffect();
      ApplyHostEffect(effect);
      if (alive.Expired() || ui_generation_ != generation) {
        return;
      }
    }
  }

  void ApplyHostEffect(const umbra::ui::Effect& effect) {
#ifdef LUX_DESKTOP_ADS
    const HostLifetime alive = lifetime_;
    if (ad_session_) {
      const AdCall call(*this);
      if (ad_session_->OnHostEffect(effect)) {
        return;
      }
    }
    if (alive.Expired()) {
      return;
    }
#endif
    if (const auto* presentation =
            std::get_if<umbra::ui::RequestPresentation>(&effect)) {
      if (presentation->mode !=
          umbra::ui::PresentationMode::kPictureInPicture) {
        const bool fullscreen =
            presentation->mode == umbra::ui::PresentationMode::kFullscreen;
        if (fullscreen) {
          RememberWindowedSize();
          aspect_.Release();
        }
        if (SDL_SetWindowFullscreen(window_->window->get(), fullscreen) &&
            fullscreen) {
          fullscreen_ = true;
        }
        return;
      }
    }
    if (!unhandled_logged_.test(effect.index())) {
      unhandled_logged_.set(effect.index());
      LUX_LOG(kRender, kDebug)
          << "Desktop window has no handler for host effect " << effect.index();
    }
  }

  struct WindowedSize {
    int width = 0;
    int height = 0;
  };

  void RememberWindowedSize() {
    SDL_Window* const window = window_->window->get();
    const SDL_WindowFlags flags = SDL_GetWindowFlags(window);
    if ((flags & SDL_WINDOW_FULLSCREEN) != 0) {
      return;
    }
    WindowedSize size;
    if ((flags & SDL_WINDOW_MAXIMIZED) != 0 ||
        !SDL_GetWindowSize(window, &size.width, &size.height)) {
      windowed_size_.reset();
      return;
    }
    windowed_size_ = size;
  }

  void RestoreWindowedSize() {
    const std::optional<WindowedSize> size =
        std::exchange(windowed_size_, std::nullopt);
    SDL_Window* const window = window_->window->get();
    if (!size || (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0) {
      return;
    }
    WindowedSize current;
    if (SDL_GetWindowSize(window, &current.width, &current.height) &&
        current.width == size->width && current.height == size->height) {
      return;
    }
    static_cast<void>(SDL_RestoreWindow(window));
    static_cast<void>(SDL_SetWindowSize(window, size->width, size->height));
  }

  umbra::player::Player& player_;
  std::shared_ptr<int> alive_ = std::make_shared<int>(0);
  const HostLifetime lifetime_;
  std::shared_ptr<WindowLifetime> window_;
  std::shared_ptr<penumbra::Port> port_;
  penumbra::CaptionPreferences platform_preferences_;
  SystemMotionPreference system_motion_;
  PlaybackPressureReporter pressure_;
  penumbra::desktop::DesktopWindowControl* control_ = nullptr;
  penumbra::desktop::WindowPresenter* presenter_ = nullptr;
  VideoEffectRegistry video_effects_;
  umbra::player_ui::PlayerUiAdapter adapter_;
  WindowAspectKeeper aspect_;
  bool fullscreen_ = false;
  std::unique_ptr<umbra::ui::UiDriver> driver_;
  std::unique_ptr<umbra::theme::ThemeStore> themes_;
  ThemeRequest theme_request_;
  DesktopTheme theme_;
  ThemeReport theme_report_;
  bool draws_unverified_theme_ = false;
  umbra::theme::Palette palette_ = umbra::theme::Palette::kSrgb;
#ifdef LUX_DESKTOP_ADS
  std::shared_ptr<umbra::ads::BeaconDispatcher> ad_beacons_;
  std::unique_ptr<DesktopAdSession> ad_session_;
  bool ad_call_active_ = false;
#endif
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
  std::optional<WindowedSize> windowed_size_;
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
  auto impl = std::make_shared<Impl>(player, clock, std::move(*session),
                                     std::move(*window));
  const std::shared_ptr<penumbra::Port> port =
      umbra::player::internal::GetPort(player);
  auto* control = port == nullptr
                      ? nullptr
                      : penumbra::desktop::GetDesktopWindowControl(*port);
  if (control == nullptr || !impl->Attach(port, *control)) {
    return nullptr;
  }
  impl->StartSizing(options.fullscreen);
  return std::unique_ptr<DesktopWindow>(new DesktopWindow(std::move(impl)));
}

DesktopWindow::DesktopWindow(std::shared_ptr<Impl> impl)
    : impl_(std::move(impl)) {}

DesktopWindow::~DesktopWindow() = default;

bool DesktopWindow::PumpEvents() { return impl_->PumpEvents(); }

bool DesktopWindow::RenderFrame() { return impl_->RenderFrame(); }

bool DesktopWindow::PlayVast(std::string_view response,
                             std::function<void(std::string_view)> on_error) {
  return impl_->PlayVast(response, std::move(on_error),
                         [](const std::string& url) {
                           static_cast<void>(SDL_OpenURL(url.c_str()));
                         });
}

void DesktopWindow::ResumeAd() { impl_->ResumeAd(); }

ThemeReport DesktopWindow::RegisterTheme(
    const ThemeRegistration& registration) {
  const std::shared_ptr<Impl> impl = impl_;
  return impl->RegisterTheme(registration);
}

ThemeReport DesktopWindow::LatestThemeReport() {
  const std::shared_ptr<Impl> impl = impl_;
  return impl->LatestThemeReport();
}

VideoEffectStatus DesktopWindow::RegisterVideoEffect(
    const VideoEffect& effect) {
  return impl_->RegisterVideoEffect(effect);
}

bool internal::DesktopWindowAccess::PlayVast(
    DesktopWindow& window, std::string_view response,
    std::function<void(const std::string&)> open_click_through) {
  return window.impl_->PlayVast(response, {}, std::move(open_click_through));
}

std::uint64_t internal::DesktopWindowAccess::RefreshCount(
    const DesktopWindow& window) {
  return window.impl_->RefreshCount();
}

std::uint64_t internal::DesktopWindowAccess::EventCount(
    const DesktopWindow& window) {
  return window.impl_->EventCount();
}

void internal::DesktopWindowAccess::InstallThemeStore(
    DesktopWindow& window, std::unique_ptr<umbra::theme::ThemeStore> store) {
  window.impl_->InstallThemeStore(std::move(store));
}

internal::ActiveTheme internal::DesktopWindowAccess::Theme(
    const DesktopWindow& window) {
  return window.impl_->Theme();
}

const DesktopUi* internal::DesktopWindowAccess::Ui(
    const DesktopWindow& window) {
  return window.impl_->Ui();
}

umbra::ui::UiDriver& internal::DesktopWindowAccess::Driver(
    DesktopWindow& window) {
  return window.impl_->Driver();
}

void internal::DesktopWindowAccess::SetConditionsReader(
    DesktopWindow& window, PlaybackPressureReporter::ConditionsReader read) {
  window.impl_->SetConditionsReader(std::move(read));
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
