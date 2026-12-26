#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/interface/media_time.h"
#include "umbra/ads/provider.h"
#include "umbra/ads_ui/ad_ui_translator.h"
#include "umbra/base/json.h"
#include "umbra/base/tick_clock.h"
#include "umbra/c_api/abi.h"
#include "umbra/c_api/c_api.h"
#include "umbra/c_api/player_bridge.h"
#include "umbra/c_api/theme_store.h"
#include "umbra/c_api/ui_testing.h"
#include "umbra/c_api/ui_theme.h"
#include "umbra/observability/log.h"
#include "umbra/player/events.h"
#include "umbra/player/player.h"
#include "umbra/player/settings_access.h"
#include "umbra/player_ui/player_ui_adapter.h"
#include "umbra/player_ui/theme_presentation.h"
#include "umbra/settings/settings_keys.h"
#include "umbra/settings/store.h"
#include "umbra/theme/colour.h"
#include "umbra/theme/contexts.h"
#include "umbra/theme/feed.h"
#include "umbra/theme/layout.h"
#include "umbra/theme/store.h"
#include "umbra/theme/theme_files.h"
#include "umbra/ui/animation.h"
#include "umbra/ui/driver.h"
#include "umbra/ui/effect.h"
#include "umbra/ui/input.h"
#include "umbra/ui/types.h"
#include "umbra/ui/view_model.h"
#include "umbra/ui/view_model_json.h"

namespace {

static_assert(std::variant_size_v<umbra::ui::Intent> ==
              LUX_UI_INTENT_CYCLE_TIME_MODE + 1);
static_assert(umbra::ui::kSections.size() == LUX_UI_VIEW_MODEL_SECTION_COUNT);

struct TailSection {
  std::size_t id;
  std::uint64_t (*version)(const umbra::ui::ViewModel&);
  std::string (*json)(const umbra::ui::ViewModel&);
};

constexpr std::array<TailSection, 4> kTailSections{
    {{.id = LUX_UI_SECTION_LAYOUT,
      .version =
          [](const umbra::ui::ViewModel& view) { return view.layout.version; },
      .json = &umbra::ui::LayoutSectionToJson},
     {.id = LUX_UI_SECTION_PROGRESS,
      .version =
          [](const umbra::ui::ViewModel& view) {
            return view.progress.version;
          },
      .json = &umbra::ui::ProgressSectionToJson},
     {.id = LUX_UI_SECTION_SIZE,
      .version =
          [](const umbra::ui::ViewModel& view) { return view.size.version; },
      .json = &umbra::ui::SizeSectionToJson},
     {.id = LUX_UI_SECTION_ANIMATION,
      .version =
          [](const umbra::ui::ViewModel& view) {
            return view.animations.version;
          },
      .json = &umbra::ui::AnimationSectionToJson}}};

constexpr std::array<std::size_t, umbra::theme::kThemeSectionCount>
    kThemeSectionIds{
        LUX_UI_SECTION_THEME_PALETTE,  LUX_UI_SECTION_THEME_TOKENS,
        LUX_UI_SECTION_THEME_ICONS,    LUX_UI_SECTION_THEME_ANIMATIONS,
        LUX_UI_SECTION_THEME_SURFACES, LUX_UI_SECTION_THEME_FONTS};

static_assert(LUX_UI_SECTION_THEME_PALETTE == LUX_UI_VIEW_MODEL_SECTION_COUNT);
static_assert(LUX_UI_SECTION_SIZE + 1 == LUX_UI_SECTION_THEME_FONTS);
static_assert(LUX_UI_SECTION_THEME_FONTS + 1 == LUX_UI_SECTION_ANIMATION);
static_assert(kTailSections.back().id + 1 == LUX_UI_SECTION_COUNT);
constexpr std::size_t kFrameHeader = offsetof(lux_ui_frame, section_versions);
constexpr std::size_t kMinimumFrameSize =
    kFrameHeader + (LUX_UI_VIEW_MODEL_SECTION_COUNT * sizeof(uint64_t));

struct ThemeState {
  std::unique_ptr<umbra::theme::ThemeFeed> feed;
  umbra::theme::SectionBodies published;
  std::array<uint64_t, umbra::theme::kThemeSectionCount> versions{};
  std::array<uint64_t, umbra::theme::kThemeSectionCount> taken{};
  std::array<std::optional<std::string>, umbra::theme::kThemeSectionCount> json;
};

struct ThemeRequest {
  std::string id;
  std::vector<std::string> options;
  bool require_signature = false;

  bool operator==(const ThemeRequest&) const = default;
};

struct PlayerThemes {
  std::unique_ptr<umbra::theme::ThemeStore> store;
  std::string report;
};

struct UiContext {
  lux_handle player = 0;
  std::unique_ptr<umbra::player_ui::PlayerUiAdapter> adapter;
  std::unique_ptr<umbra::ui::UiDriver> driver;
  std::unique_ptr<umbra::ads_ui::AdUiTranslator> ads;
  std::shared_ptr<const umbra::ui::ViewModel> frame;
  std::array<std::optional<std::string>, LUX_UI_VIEW_MODEL_SECTION_COUNT> json;
  std::array<std::optional<std::string>, kTailSections.size()> tail_json;
  ThemeState theme;
  uint32_t gamut = LUX_UI_GAMUT_SRGB;
  umbra::ui::Layout layout = umbra::ui::Layout::kDesktop;
  bool right_to_left = false;
  const umbra::player::Player* source = nullptr;
  std::function<void()> notify;
  std::optional<umbra::theme::Contexts> reported;
  umbra::theme::Contexts applied;
  std::shared_ptr<const umbra::theme::ThemeLayout> theme_layout;
  bool draws_theme_layout = false;
  umbra::player::Subscription config_watch;
  std::shared_ptr<PlayerThemes> themes;
  ThemeRequest theme_request;
  bool theme_needs_signature = false;
  umbra::player::Subscription theme_watch;
};

struct UiSlot {
  uint32_t generation = 1;
  std::shared_ptr<UiContext> ui;
};

struct UiRegistry {
  std::mutex mutex;
  std::vector<UiSlot> slots;
  std::map<lux_handle, std::shared_ptr<PlayerThemes>> themes;
};

UiRegistry& GetRegistry() {
  static UiRegistry registry;
  return registry;
}

lux_ui_handle MakeHandle(std::size_t index, uint32_t generation) {
  return (static_cast<uint64_t>(generation) << 32U) |
         static_cast<uint64_t>(index + 1U);
}

void Retire(UiSlot& slot) {
  slot.ui.reset();
  ++slot.generation;
  if (slot.generation == 0) {
    slot.generation = 1;
  }
}

std::shared_ptr<UiContext> FindUi(lux_ui_handle handle) {
  const auto slot_id = static_cast<uint32_t>(handle);
  const auto generation = static_cast<uint32_t>(handle >> 32U);
  if (slot_id == 0 || generation == 0) {
    return nullptr;
  }
  const std::scoped_lock lock(GetRegistry().mutex);
  const auto index = static_cast<std::size_t>(slot_id - 1U);
  if (index >= GetRegistry().slots.size() ||
      GetRegistry().slots[index].generation != generation) {
    return nullptr;
  }
  return GetRegistry().slots[index].ui;
}

struct Resolved {
  lux_status status = LUX_STATUS_INVALID_HANDLE;
  std::shared_ptr<UiContext> ui;
};

Resolved Resolve(lux_ui_handle handle) {
  std::shared_ptr<UiContext> ui = FindUi(handle);
  if (ui == nullptr) {
    return {};
  }
  const lux_status status = umbra::c_api::internal::PumpPlayer(ui->player);
  return {.status = status, .ui = std::move(ui)};
}

lux_status CopyText(std::string_view text, char* output, size_t* output_size) {
  const std::size_t capacity = *output_size;
  *output_size = text.size();
  if (output == nullptr || capacity < text.size()) {
    return text.empty() ? LUX_STATUS_OK : LUX_STATUS_BUFFER_TOO_SMALL;
  }
  std::ranges::copy(text, output);
  return LUX_STATUS_OK;
}

bool ValidBuffer(const char* bytes, const size_t* size) {
  return size != nullptr && (bytes != nullptr || *size == 0);
}

std::optional<umbra::ui::Layout> ToLayout(uint32_t layout) {
  switch (layout) {
    case LUX_UI_LAYOUT_DESKTOP:
      return umbra::ui::Layout::kDesktop;
    case LUX_UI_LAYOUT_MOBILE:
      return umbra::ui::Layout::kMobile;
    case LUX_UI_LAYOUT_TV:
      return umbra::ui::Layout::kTv;
    default:
      return std::nullopt;
  }
}

std::optional<umbra::ui::Direction> ToDirection(int32_t argument) {
  switch (argument) {
    case LUX_UI_DIRECTION_UP:
      return umbra::ui::Direction::kUp;
    case LUX_UI_DIRECTION_DOWN:
      return umbra::ui::Direction::kDown;
    case LUX_UI_DIRECTION_LEFT:
      return umbra::ui::Direction::kLeft;
    case LUX_UI_DIRECTION_RIGHT:
      return umbra::ui::Direction::kRight;
    default:
      return std::nullopt;
  }
}

std::optional<umbra::ui::ControlId> ToControl(int32_t argument) {
  if (argument <= 0 ||
      std::cmp_greater(argument, std::numeric_limits<std::uint16_t>::max())) {
    return std::nullopt;
  }
  return static_cast<umbra::ui::ControlId>(argument);
}

std::optional<umbra::ui::Slot> ToSlot(uint32_t slot) {
  switch (slot) {
    case LUX_UI_SLOT_PROGRESS:
      return umbra::ui::Slot::kProgress;
    case LUX_UI_SLOT_LEADING:
      return umbra::ui::Slot::kLeading;
    case LUX_UI_SLOT_TRAILING:
      return umbra::ui::Slot::kTrailing;
    default:
      return std::nullopt;
  }
}

struct TriState {
  bool valid = false;
  std::optional<bool> value;
};

TriState ToTriState(uint32_t value) {
  switch (value) {
    case LUX_UI_TRISTATE_OFF:
      return {.valid = true, .value = false};
    case LUX_UI_TRISTATE_ON:
      return {.valid = true, .value = true};
    case LUX_UI_TRISTATE_UNCHANGED:
      return {.valid = true, .value = std::nullopt};
    default:
      return {};
  }
}

std::optional<std::string_view> ToText(const char* bytes, size_t size) {
  if (bytes == nullptr) {
    return size == 0 ? std::optional<std::string_view>(std::string_view())
                     : std::nullopt;
  }
  return std::string_view(bytes, size);
}

std::optional<uint32_t> FindCustom(const umbra::ui::UiDriver& driver,
                                   std::string_view name) {
  const auto& custom = driver.State().custom;
  const auto found = std::ranges::find_if(
      custom, [name](const auto& control) { return control.name == name; });
  if (found == custom.end()) {
    return std::nullopt;
  }
  return static_cast<uint32_t>(found->id);
}

std::optional<umbra::ui::PresentationMode> ToPresentation(uint32_t mode) {
  switch (mode) {
    case LUX_UI_PRESENTATION_INLINE:
      return umbra::ui::PresentationMode::kInline;
    case LUX_UI_PRESENTATION_FULLSCREEN:
      return umbra::ui::PresentationMode::kFullscreen;
    case LUX_UI_PRESENTATION_PICTURE_IN_PICTURE:
      return umbra::ui::PresentationMode::kPictureInPicture;
    default:
      return std::nullopt;
  }
}

uint32_t FromPresentation(umbra::ui::PresentationMode mode) {
  switch (mode) {
    case umbra::ui::PresentationMode::kInline:
      return LUX_UI_PRESENTATION_INLINE;
    case umbra::ui::PresentationMode::kFullscreen:
      return LUX_UI_PRESENTATION_FULLSCREEN;
    case umbra::ui::PresentationMode::kPictureInPicture:
      return LUX_UI_PRESENTATION_PICTURE_IN_PICTURE;
  }
  return LUX_UI_PRESENTATION_INLINE;
}

template <typename T>
std::optional<umbra::ui::Intent> Directed(int32_t argument) {
  const std::optional<umbra::ui::Direction> direction = ToDirection(argument);
  if (!direction) {
    return std::nullopt;
  }
  return T{.direction = *direction};
}

template <typename T>
std::optional<umbra::ui::Intent> Targeted(int32_t argument) {
  const std::optional<umbra::ui::ControlId> control = ToControl(argument);
  if (!control) {
    return std::nullopt;
  }
  return T{.id = *control};
}

template <typename T>
std::optional<umbra::ui::Intent> Fractional(double value) {
  if (!std::isfinite(value)) {
    return std::nullopt;
  }
  return T{.fraction = value};
}

std::optional<umbra::ui::Intent> ToIntent(const lux_ui_intent& intent) {
  namespace ui = umbra::ui;
  switch (intent.kind) {
    case LUX_UI_INTENT_TOGGLE_PLAY:
      return ui::TogglePlay{};
    case LUX_UI_INTENT_PLAY:
      return ui::Play{};
    case LUX_UI_INTENT_PAUSE:
      return ui::Pause{};
    case LUX_UI_INTENT_SEEK_STEPS:
      return ui::SeekSteps{.steps = intent.argument};
    case LUX_UI_INTENT_SEEK_TO_FRACTION:
      return Fractional<ui::SeekToFraction>(intent.value);
    case LUX_UI_INTENT_SCRUB_BEGIN:
      return Fractional<ui::ScrubBegin>(intent.value);
    case LUX_UI_INTENT_SCRUB_MOVE:
      return Fractional<ui::ScrubMove>(intent.value);
    case LUX_UI_INTENT_SCRUB_END:
      return ui::ScrubEnd{};
    case LUX_UI_INTENT_SCRUB_CANCEL:
      return ui::ScrubCancel{};
    case LUX_UI_INTENT_SET_VOLUME:
      if (!std::isfinite(intent.value)) {
        return std::nullopt;
      }
      return ui::SetVolume{.volume = intent.value};
    case LUX_UI_INTENT_VOLUME_STEPS:
      return ui::VolumeSteps{.steps = intent.argument};
    case LUX_UI_INTENT_TOGGLE_MUTE:
      return ui::ToggleMute{};
    case LUX_UI_INTENT_TOGGLE_FULLSCREEN:
      return ui::ToggleFullscreen{};
    case LUX_UI_INTENT_SHOW_CONTROLS:
      return ui::ShowControls{};
    case LUX_UI_INTENT_HIDE_CONTROLS:
      return ui::HideControls{};
    case LUX_UI_INTENT_TOGGLE_CONTROLS:
      return ui::ToggleControls{};
    case LUX_UI_INTENT_POINTER_ACTIVITY:
      return ui::PointerActivity{};
    case LUX_UI_INTENT_POINTER_ENTERED:
      return ui::PointerEntered{};
    case LUX_UI_INTENT_POINTER_LEFT:
      return ui::PointerLeft{};
    case LUX_UI_INTENT_POINTER_TRACK_DISTANCE:
      if (!std::isfinite(intent.value)) {
        return std::nullopt;
      }
      return ui::PointerTrackDistance{.distance_px = intent.value};
    case LUX_UI_INTENT_CYCLE_TIME_MODE:
      return ui::CycleTimeMode{};
    case LUX_UI_INTENT_NAVIGATE:
      return Directed<ui::Navigate>(intent.argument);
    case LUX_UI_INTENT_BACK:
      return ui::Back{};
    case LUX_UI_INTENT_ACTIVATE_FOCUSED:
      return ui::ActivateFocused{};
    case LUX_UI_INTENT_ACTIVATE:
      return Targeted<ui::Activate>(intent.argument);
    case LUX_UI_INTENT_FOCUS_CONTROL:
      return Targeted<ui::FocusControl>(intent.argument);
    case LUX_UI_INTENT_FOCUS_TRAVERSE:
      if (intent.argument != 0 && intent.argument != 1) {
        return std::nullopt;
      }
      return ui::FocusTraverse{.backward = intent.argument == 1};
    case LUX_UI_INTENT_FOCUS_CHROME:
      return ui::FocusChrome{};
    case LUX_UI_INTENT_MOVE_FOCUS:
      return Directed<ui::MoveFocus>(intent.argument);
    case LUX_UI_INTENT_OPEN_MENU:
      return ui::OpenMenu{};
    case LUX_UI_INTENT_MENU_NAVIGATE:
      return Directed<ui::MenuNavigate>(intent.argument);
    case LUX_UI_INTENT_MENU_BACK:
      return ui::MenuBack{};
    case LUX_UI_INTENT_MENU_ACTIVATE:
      return ui::MenuActivate{};
    case LUX_UI_INTENT_MENU_PICK:
      if (intent.argument < 0) {
        return std::nullopt;
      }
      return ui::MenuPick{.index = static_cast<std::uint32_t>(intent.argument)};
    case LUX_UI_INTENT_SKIP_AD:
      return ui::SkipAd{};
    case LUX_UI_INTENT_ACTIVATE_CUSTOM:
      return Targeted<ui::ActivateCustom>(intent.argument);
    case LUX_UI_INTENT_PASS_BACK:
      return ui::PassBack{};
    case LUX_UI_INTENT_ENTER_PIP:
      return ui::EnterPip{};
    case LUX_UI_INTENT_EXIT_PIP:
      return ui::ExitPip{};
    case LUX_UI_INTENT_TOGGLE_PIP:
      return ui::TogglePip{};
    case LUX_UI_INTENT_CANCEL_PIP:
      return ui::CancelPip{};
    case LUX_UI_INTENT_APP_BACKGROUNDED:
      return ui::AppBackgrounded{};
    case LUX_UI_INTENT_APP_FOREGROUNDED:
      return ui::AppForegrounded{};
    case LUX_UI_INTENT_TOGGLE_CAPTIONS:
      return ui::ToggleCaptions{};
    case LUX_UI_INTENT_SEEK_TO_LIVE:
      return ui::SeekToLive{};
    case LUX_UI_INTENT_AD_CLICK_THROUGH:
      return ui::OpenAdClickThrough{};
    default:
      return std::nullopt;
  }
}

constexpr uint32_t kAdFlags = LUX_UI_AD_FLAG_SKIPPABLE |
                              LUX_UI_AD_FLAG_PROVIDER_RENDERS_UI |
                              LUX_UI_AD_FLAG_PROVIDER_OWNS_SKIP;
constexpr double kMaximumAdSeconds = 1e9;

std::optional<umbra::ads::AdProviderEvent::Type> ToAdEventType(uint32_t type) {
  using Type = umbra::ads::AdProviderEvent::Type;
  switch (type) {
    case LUX_UI_AD_EVENT_BREAK_START:
      return Type::kAdBreakStart;
    case LUX_UI_AD_EVENT_AD_START:
      return Type::kAdStart;
    case LUX_UI_AD_EVENT_PROGRESS:
      return Type::kAdProgress;
    case LUX_UI_AD_EVENT_SKIPPABLE_STATE_CHANGE:
      return Type::kAdSkippableStateChange;
    case LUX_UI_AD_EVENT_PAUSE:
      return Type::kAdPause;
    case LUX_UI_AD_EVENT_RESUME:
      return Type::kAdResume;
    case LUX_UI_AD_EVENT_BREAK_END:
      return Type::kAdBreakEnd;
    default:
      return std::nullopt;
  }
}

penumbra::TimeDelta ToAdTime(double seconds) {
  if (std::isnan(seconds) || seconds < 0 || seconds > kMaximumAdSeconds) {
    return penumbra::TimeDelta::Unknown();
  }
  return penumbra::TimeDelta::FromMicroseconds(std::llround(seconds * 1e6));
}

struct EffectView {
  lux_ui_effect effect{};
  std::string_view text;
};

EffectView Describe(const umbra::ui::SequencedEffect& sequenced) {
  namespace ui = umbra::ui;
  EffectView view;
  view.effect.struct_size = sizeof(lux_ui_effect);
  view.effect.sequence = sequenced.sequence;
  if (const auto* request =
          std::get_if<ui::RequestPresentation>(&sequenced.effect)) {
    view.effect.kind = LUX_UI_EFFECT_REQUEST_PRESENTATION;
    view.effect.presentation = FromPresentation(request->mode);
  } else if (std::holds_alternative<ui::BackToApp>(sequenced.effect)) {
    view.effect.kind = LUX_UI_EFFECT_BACK_TO_APP;
  } else if (const auto* action =
                 std::get_if<ui::CustomAction>(&sequenced.effect)) {
    view.effect.kind = LUX_UI_EFFECT_CUSTOM_ACTION;
    view.text = action->name;
  } else if (const auto* choice =
                 std::get_if<ui::MenuChoice>(&sequenced.effect)) {
    view.effect.kind = LUX_UI_EFFECT_MENU_CHOICE;
    view.text = choice->item_id;
  } else if (std::holds_alternative<ui::SkipAdRequested>(sequenced.effect)) {
    view.effect.kind = LUX_UI_EFFECT_SKIP_AD;
  } else if (std::holds_alternative<ui::AdClickThroughRequested>(
                 sequenced.effect)) {
    view.effect.kind = LUX_UI_EFFECT_AD_CLICK_THROUGH;
  } else if (std::holds_alternative<ui::AdPauseRequested>(sequenced.effect)) {
    view.effect.kind = LUX_UI_EFFECT_AD_PAUSE;
  } else if (std::holds_alternative<ui::AdResumeRequested>(sequenced.effect)) {
    view.effect.kind = LUX_UI_EFFECT_AD_RESUME;
  } else if (const auto* mirroring =
                 std::get_if<ui::SetCaptionMirroring>(&sequenced.effect)) {
    view.effect.kind = LUX_UI_EFFECT_SET_CAPTION_MIRRORING;
    view.effect.enabled = mirroring->enabled ? 1U : 0U;
  }
  return view;
}

std::optional<umbra::theme::Palette> ToPalette(uint32_t gamut) {
  switch (gamut) {
    case LUX_UI_GAMUT_SRGB:
      return umbra::theme::Palette::kSrgb;
    case LUX_UI_GAMUT_DISPLAY_P3:
      return umbra::theme::Palette::kDisplayP3;
    case LUX_UI_GAMUT_REC2020:
      return umbra::theme::Palette::kRec2020;
    default:
      return std::nullopt;
  }
}

ThemeRequest RequestOf(const umbra::player::Player& player) {
  const umbra::settings::Snapshot snapshot =
      umbra::player::internal::SettingsAccess::Snapshot(player.settings());
  return ThemeRequest{
      .id = snapshot.Get(umbra::settings::kUiThemeId),
      .options = snapshot.Get(umbra::settings::kUiThemeOptions),
      .require_signature = snapshot.Get(umbra::settings::kUiThemeSignature) ==
                           umbra::settings::UiThemeSignature::kRequired};
}

umbra::theme::ThemeSelection SelectionOf(const ThemeRequest& request,
                                         umbra::theme::Palette palette) {
  return umbra::theme::ThemeSelection{
      .id = request.id,
      .options = request.options,
      .palette = palette,
      .require_signature = request.require_signature};
}

std::shared_ptr<PlayerThemes> ThemesOf(lux_handle handle,
                                       umbra::player::Player& player) {
  const std::scoped_lock lock(GetRegistry().mutex);
  std::shared_ptr<PlayerThemes>& themes = GetRegistry().themes[handle];
  if (themes == nullptr) {
    themes = std::make_shared<PlayerThemes>();
    themes->store = umbra::c_api::internal::MakeDefaultThemeStore(
        umbra::player_ui::ThemeCryptoProvider(player));
  }
  return themes;
}

std::shared_ptr<UiContext> UiOf(lux_handle player) {
  const std::scoped_lock lock(GetRegistry().mutex);
  for (const UiSlot& slot : GetRegistry().slots) {
    if (slot.ui != nullptr && slot.ui->player == player) {
      return slot.ui;
    }
  }
  return nullptr;
}

std::string ThemeReport(std::string_view operation,
                        const std::optional<bool>& registered, bool applied,
                        const umbra::theme::RegisteredTheme& theme,
                        const std::vector<umbra::theme::Diagnostic>& problems) {
  using Json = umbra::base::JsonValue;
  Json::Array diagnostics;
  for (const umbra::theme::Diagnostic& problem : problems) {
    Json::Object entry;
    entry.emplace_back(
        "severity",
        Json{std::string(problem.severity == umbra::theme::Severity::kError
                             ? "error"
                             : "warning")});
    entry.emplace_back("rule", Json{problem.rule});
    entry.emplace_back("file", Json{problem.file});
    entry.emplace_back("member", Json{problem.member});
    entry.emplace_back("message", Json{problem.message});
    diagnostics.push_back(Json{std::move(entry)});
  }
  Json::Object report;
  report.emplace_back("operation", Json{std::string(operation)});
  if (registered.has_value()) {
    report.emplace_back("registered", Json{*registered});
    report.emplace_back("version", Json{theme.version});
  }
  report.emplace_back("applied", Json{applied});
  report.emplace_back("id", Json{theme.id});
  report.emplace_back("diagnostics", Json{std::move(diagnostics)});
  auto text = umbra::base::SerializeCanonicalJson(Json{std::move(report)});
  return text.ok() ? *std::move(text) : std::string("{}");
}

std::string_view LayoutClass(umbra::ui::Layout layout) {
  switch (layout) {
    case umbra::ui::Layout::kDesktop:
      return "desktop";
    case umbra::ui::Layout::kMobile:
      return "mobile";
    case umbra::ui::Layout::kTv:
      return "tv";
  }
  return "desktop";
}

std::string_view LayoutDensity(umbra::ui::Layout layout) {
  return layout == umbra::ui::Layout::kMobile ? "phone" : LayoutClass(layout);
}

std::optional<std::string_view> ToDensity(uint32_t density) {
  switch (density) {
    case LUX_UI_DENSITY_DESKTOP:
      return "desktop";
    case LUX_UI_DENSITY_PHONE:
      return "phone";
    case LUX_UI_DENSITY_TABLET:
      return "tablet";
    case LUX_UI_DENSITY_TV:
      return "tv";
    default:
      return std::nullopt;
  }
}

std::optional<umbra::theme::Contexts> ToContexts(
    const lux_ui_contexts& contexts) {
  const std::optional<std::string_view> density = ToDensity(contexts.density);
  if (!density || contexts.scheme > LUX_UI_SCHEME_LIGHT ||
      contexts.contrast > LUX_UI_CONTRAST_HIGH ||
      contexts.motion > LUX_UI_MOTION_REDUCED ||
      contexts.dynamic_range > LUX_UI_DYNAMIC_RANGE_HDR) {
    return std::nullopt;
  }
  return umbra::theme::Contexts{
      .scheme = contexts.scheme == LUX_UI_SCHEME_LIGHT ? "light" : "dark",
      .high_contrast = contexts.contrast == LUX_UI_CONTRAST_HIGH,
      .density = std::string(*density),
      .reduced_motion = contexts.motion == LUX_UI_MOTION_REDUCED,
      .hdr = contexts.dynamic_range == LUX_UI_DYNAMIC_RANGE_HDR};
}

umbra::theme::Contexts EffectiveContexts(
    const UiContext& context, const umbra::theme::ThemeFeed& feed,
    const std::optional<umbra::theme::Contexts>& reported) {
  umbra::theme::Contexts contexts = feed.DefaultContexts();
  if (reported) {
    contexts = *reported;
  } else {
    contexts.density = std::string(LayoutDensity(context.layout));
  }
  if (const std::optional<bool> reduced =
          umbra::player_ui::UiReducedMotionOverride(*context.source)) {
    contexts.reduced_motion = *reduced;
  }
  return contexts;
}

std::shared_ptr<const umbra::theme::ThemeLayout> SelectThemeLayout(
    const UiContext& context, umbra::theme::ThemeFeed& feed) {
  if (!context.draws_theme_layout) {
    return nullptr;
  }
  std::vector<umbra::theme::Diagnostic> diagnostics;
  return feed.SelectLayout(
      LayoutClass(context.layout),
      umbra::player_ui::UiLayoutOverride(*context.source, context.layout),
      diagnostics);
}

std::uint16_t SlotBits(const umbra::base::JsonValue* names) {
  std::uint16_t bits = 0;
  if (names == nullptr) {
    return bits;
  }
  const auto* array = std::get_if<umbra::base::JsonValue::Array>(&names->value);
  if (array == nullptr) {
    return bits;
  }
  for (const umbra::base::JsonValue& name : *array) {
    const auto* text = std::get_if<std::string>(&name.value);
    if (text == nullptr) {
      continue;
    }
    if (const std::optional<umbra::ui::AnimationSlot> slot =
            umbra::ui::AnimationSlotNamed(*text)) {
      bits |= umbra::ui::AnimationSlotBit(*slot);
    }
  }
  return bits;
}

umbra::ui::UiConfig ThemedConfig(const UiContext& context,
                                 umbra::ui::UiConfig config) {
  config.theme_layout = context.theme_layout;
  if (context.theme.feed == nullptr) {
    return config;
  }
  const absl::StatusOr<umbra::base::JsonValue> animations =
      umbra::base::ParseJson(
          context.theme.published.at(static_cast<std::size_t>(
              umbra::theme::ThemeSection::kAnimations)),
          umbra::base::JsonLimits{});
  if (animations.ok()) {
    config.animated_slots = SlotBits(animations->Find("slots"));
    config.reduced_animation_slots =
        SlotBits(animations->Find("reduced_slots"));
  }
  return config;
}

void PublishTheme(ThemeState& theme) {
  const umbra::theme::SectionBodies& next = theme.feed->Bodies();
  for (std::size_t index = 0; index < next.size(); ++index) {
    if (next.at(index) != theme.published.at(index)) {
      theme.published.at(index) = next.at(index);
      ++theme.versions.at(index);
    }
  }
}

void ShareThemePresentation(lux_handle player, const ThemeState& theme,
                            const umbra::theme::Contexts& contexts) {
  if (theme.feed == nullptr) {
    return;
  }
  umbra::c_api::internal::PlayerBridge bridge;
  if (umbra::c_api::internal::AcquirePlayer(player, &bridge) != LUX_STATUS_OK) {
    return;
  }
  umbra::player_ui::ShareThemePresentation(*bridge.player, *theme.feed,
                                           contexts);
}

void InstallThemeSettings(lux_handle player,
                          const umbra::theme::ThemeFeed& feed) {
  umbra::c_api::internal::PlayerBridge bridge;
  if (umbra::c_api::internal::AcquirePlayer(player, &bridge) != LUX_STATUS_OK) {
    return;
  }
  if (const absl::Status installed =
          umbra::player::internal::SettingsAccess::ReplaceTheme(
              bridge.player->settings(), feed.Settings());
      !installed.ok()) {
    LUX_LOG(kSettings, kWarning)
        << "Cannot apply the settings of the theme: " << installed.message();
    umbra::player::internal::SettingsAccess::ClearTheme(
        bridge.player->settings());
  }
}

void RemoveThemeSettings(lux_handle player) {
  umbra::c_api::internal::PlayerBridge bridge;
  if (umbra::c_api::internal::AcquirePlayer(player, &bridge) == LUX_STATUS_OK) {
    umbra::player::internal::SettingsAccess::ClearTheme(
        bridge.player->settings());
  }
}

bool ApplyTheme(UiContext& context, umbra::theme::Palette palette,
                const umbra::theme::Contexts& contexts) {
  std::vector<umbra::theme::Diagnostic> diagnostics;
  if (!context.theme.feed->Select(palette, contexts, diagnostics)) {
    return false;
  }
  context.applied = contexts;
  PublishTheme(context.theme);
  ShareThemePresentation(context.player, context.theme, context.applied);
  return true;
}

void ApplyConfig(UiContext& context, umbra::ui::UiConfig config) {
  bool notify = false;
  if (context.theme.feed != nullptr) {
    if (std::shared_ptr<const umbra::theme::ThemeLayout> layout =
            SelectThemeLayout(context, *context.theme.feed)) {
      context.theme_layout = std::move(layout);
    }
    const umbra::theme::Contexts contexts =
        EffectiveContexts(context, *context.theme.feed, context.reported);
    const std::optional<umbra::theme::Palette> palette =
        ToPalette(context.gamut);
    if (contexts != context.applied && palette) {
      notify = ApplyTheme(context, *palette, contexts);
    }
  }
  context.driver->SetConfig(ThemedConfig(context, std::move(config)));
  if (notify && context.notify) {
    context.notify();
  }
}

uint32_t PinTheme(ThemeState& theme, std::size_t covered) {
  uint32_t changed = 0;
  for (std::size_t index = 0; index < theme.versions.size(); ++index) {
    const uint64_t version = theme.versions.at(index);
    if (version == theme.taken.at(index)) {
      continue;
    }
    theme.taken.at(index) = version;
    theme.json.at(index) =
        umbra::theme::WrapSection(version, theme.published.at(index));
    if (kThemeSectionIds.at(index) < covered) {
      changed |= 1U << kThemeSectionIds.at(index);
    }
  }
  return changed;
}

}

namespace umbra::c_api::internal {

void ReleasePlayerUi(lux_handle player) {
  std::vector<std::shared_ptr<UiContext>> released;
  std::shared_ptr<PlayerThemes> themes;
  {
    const std::scoped_lock lock(GetRegistry().mutex);
    for (UiSlot& slot : GetRegistry().slots) {
      if (slot.ui != nullptr && slot.ui->player == player) {
        released.push_back(std::move(slot.ui));
        Retire(slot);
      }
    }
    if (const auto held = GetRegistry().themes.find(player);
        held != GetRegistry().themes.end()) {
      themes = std::move(held->second);
      GetRegistry().themes.erase(held);
    }
  }
}

lux_status InstallThemeStore(lux_handle player,
                             std::unique_ptr<theme::ThemeStore> store) {
  PlayerBridge bridge;
  if (const lux_status status = AcquirePlayer(player, &bridge);
      status != LUX_STATUS_OK) {
    return status;
  }
  if (store == nullptr || UiOf(player) != nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  auto themes = std::make_shared<PlayerThemes>();
  themes->store = std::move(store);
  const std::scoped_lock lock(GetRegistry().mutex);
  GetRegistry().themes[player] = std::move(themes);
  return LUX_STATUS_OK;
}

namespace {

lux_status AttachFeed(UiContext* context,
                      std::unique_ptr<theme::ThemeFeed> feed,
                      std::vector<theme::Diagnostic>& diagnostics) {
  const std::optional<theme::Palette> palette = ToPalette(context->gamut);
  if (feed == nullptr || !palette) {
    return LUX_STATUS_UNSUPPORTED;
  }
  std::shared_ptr<const theme::ThemeLayout> layout =
      SelectThemeLayout(*context, *feed);
  const theme::Contexts contexts =
      EffectiveContexts(*context, *feed, context->reported);
  if ((context->draws_theme_layout && layout == nullptr) ||
      !feed->Select(*palette, contexts, diagnostics)) {
    return LUX_STATUS_UNSUPPORTED;
  }
  context->theme.feed = std::move(feed);
  context->theme_layout = std::move(layout);
  context->applied = contexts;
  PublishTheme(context->theme);
  ShareThemePresentation(context->player, context->theme, context->applied);
  InstallThemeSettings(context->player, *context->theme.feed);
  context->driver->SetConfig(ThemedConfig(
      *context,
      umbra::player_ui::UiConfigFromSettings(*context->source, context->layout,
                                             context->right_to_left)));
  PumpPlayerTasks(context->player);
  return LUX_STATUS_OK;
}

bool OpenAndAttach(UiContext* context, const theme::ThemeSelection& selection,
                   std::vector<theme::Diagnostic>& diagnostics) {
  std::unique_ptr<theme::ThemeFeed> feed =
      context->themes->store->Open(selection, diagnostics);
  if (feed == nullptr) {
    return false;
  }
  if (AttachFeed(context, std::move(feed), diagnostics) == LUX_STATUS_OK) {
    return true;
  }
  if (!theme::HasErrors(diagnostics)) {
    theme::Report(diagnostics, theme::Severity::kError,
                  "theme.selection.layout", "theme.json", "/layouts",
                  "the theme has no layout that this UI can draw");
  }
  return false;
}

bool SelectTheme(UiContext* context, ThemeRequest request, std::string& id,
                 std::vector<theme::Diagnostic>& diagnostics) {
  const theme::ThemeStore& store = *context->themes->store;
  const theme::Palette palette =
      ToPalette(context->gamut).value_or(theme::Palette::kSrgb);
  const bool applied = theme::SelectUnderSignaturePolicy(
      store, SelectionOf(request, palette), context->theme_needs_signature, id,
      [context, &diagnostics](const theme::ThemeSelection& selection) {
        return OpenAndAttach(context, selection, diagnostics);
      });
  context->theme_request = std::move(request);
  if (applied && context->notify) {
    context->notify();
  }
  return applied;
}

void FollowThemeSettings(UiContext* context) {
  ThemeRequest request = RequestOf(*context->source);
  if (request == context->theme_request) {
    return;
  }
  theme::RegisteredTheme selected;
  std::vector<theme::Diagnostic> diagnostics;
  const bool applied =
      SelectTheme(context, std::move(request), selected.id, diagnostics);
  context->themes->report =
      ThemeReport("selection", std::nullopt, applied, selected, diagnostics);
}

}

lux_status AttachUiTheme(lux_ui_handle ui,
                         std::unique_ptr<theme::ThemeFeed> feed) {
  const std::shared_ptr<UiContext> context = FindUi(ui);
  if (context == nullptr) {
    return LUX_STATUS_INVALID_HANDLE;
  }
  std::vector<theme::Diagnostic> diagnostics;
  return AttachFeed(context.get(), std::move(feed), diagnostics);
}

}

namespace umbra::c_api::testing {

ui::UiDriver* FindUiDriver(lux_ui_handle ui) {
  const std::shared_ptr<UiContext> context = FindUi(ui);
  return context == nullptr ? nullptr : context->driver.get();
}

}

extern "C" {

lux_status lux_ui_create(lux_handle player, const lux_ui_config* config,
                         lux_ui_handle* ui) {
  if (ui != nullptr) {
    *ui = 0;
  }
  umbra::c_api::internal::PlayerBridge bridge;
  if (const lux_status status =
          umbra::c_api::internal::AcquirePlayer(player, &bridge);
      status != LUX_STATUS_OK) {
    return status;
  }
  if (config == nullptr || ui == nullptr ||
      config->struct_size < offsetof(lux_ui_config, right_to_left) +
                                sizeof(config->right_to_left) ||
      config->right_to_left > 1) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  uint32_t draws_theme_layout = 0;
  if (config->struct_size >= offsetof(lux_ui_config, draws_theme_layout) +
                                 sizeof(config->draws_theme_layout)) {
    draws_theme_layout = config->draws_theme_layout;
  }
  if (draws_theme_layout > 1) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  const std::optional<umbra::ui::Layout> layout = ToLayout(config->layout);
  if (!layout) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  {
    const std::scoped_lock lock(GetRegistry().mutex);
    for (const UiSlot& slot : GetRegistry().slots) {
      if (slot.ui != nullptr && slot.ui->player == player) {
        return LUX_STATUS_INVALID_ARGUMENT;
      }
    }
  }
  const std::shared_ptr<PlayerThemes> themes = ThemesOf(player, *bridge.player);
  ThemeRequest request = RequestOf(*bridge.player);
  const umbra::theme::ThemeSelection selection =
      SelectionOf(request, umbra::theme::Palette::kSrgb);
  const umbra::theme::RegisteredTheme selected{
      .id = themes->store->Resolve(selection), .version = {}};
  std::vector<umbra::theme::Diagnostic> problems;
  std::unique_ptr<umbra::theme::ThemeFeed> feed =
      themes->store->Open(selection, problems);
  if (feed == nullptr) {
    themes->report =
        ThemeReport("selection", std::nullopt, false, selected, problems);
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  auto context = std::make_shared<UiContext>();
  context->player = player;
  context->layout = *layout;
  context->right_to_left = config->right_to_left != 0;
  context->draws_theme_layout = draws_theme_layout != 0;
  context->source = bridge.player;
  context->notify = bridge.notify;
  context->adapter =
      std::make_unique<umbra::player_ui::PlayerUiAdapter>(*bridge.player);
  const umbra::theme::Contexts contexts =
      EffectiveContexts(*context, *feed, context->reported);
  std::vector<umbra::theme::Diagnostic> diagnostics;
  if (!feed->Select(umbra::theme::Palette::kSrgb, contexts, diagnostics)) {
    themes->report =
        ThemeReport("selection", std::nullopt, false, selected, diagnostics);
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  InstallThemeSettings(player, *feed);
  context->theme_layout = SelectThemeLayout(*context, *feed);
  if (context->draws_theme_layout && context->theme_layout == nullptr) {
    context->theme_layout =
        feed->SelectLayout(LayoutClass(context->layout), {}, diagnostics);
  }
  context->applied = contexts;
  context->theme.feed = std::move(feed);
  PublishTheme(context->theme);
  ShareThemePresentation(player, context->theme, context->applied);
  umbra::ui::UiDriver::Options options;
  options.config = ThemedConfig(
      *context, umbra::player_ui::UiConfigFromSettings(
                    *bridge.player, *layout, config->right_to_left != 0));
  options.post_delayed_task = [post = std::move(bridge.post_task)](
                                  std::function<void()> task,
                                  umbra::ui::Micros delay_us) {
    post(std::move(task), std::chrono::microseconds(delay_us));
  };
  options.request_frame = std::move(bridge.notify);
  context->driver = std::make_unique<umbra::ui::UiDriver>(
      umbra::base::GetDefaultTickClock(), *context->adapter,
      std::move(options));
  context->ads = std::make_unique<umbra::ads_ui::AdUiTranslator>(
      [driver = context->driver.get()](umbra::ui::EngineEvent event) {
        driver->Dispatch(std::move(event));
      });
  context->theme_needs_signature =
      !request.require_signature && themes->store->NeedsSignature(selected.id);
  context->theme_request = std::move(request);
  problems.insert(problems.end(), diagnostics.begin(), diagnostics.end());
  themes->report =
      ThemeReport("selection", std::nullopt, true, selected, problems);
  context->themes = themes;
  context->theme_watch = umbra::player_ui::WatchThemeSelection(
      *bridge.player, [ui_context = context.get()] {
        umbra::c_api::internal::FollowThemeSettings(ui_context);
      });
  context->config_watch = umbra::player_ui::WatchUiConfig(
      *bridge.player, *layout, config->right_to_left != 0,
      [ui_context = context.get()](umbra::ui::UiConfig updated) {
        ApplyConfig(*ui_context, std::move(updated));
      });
  umbra::c_api::internal::PumpPlayerTasks(player);
  const std::scoped_lock lock(GetRegistry().mutex);
  for (std::size_t index = 0; index < GetRegistry().slots.size(); ++index) {
    UiSlot& slot = GetRegistry().slots[index];
    if (slot.ui == nullptr) {
      slot.ui = std::move(context);
      *ui = MakeHandle(index, slot.generation);
      return LUX_STATUS_OK;
    }
  }
  GetRegistry().slots.push_back({.generation = 1, .ui = std::move(context)});
  *ui = MakeHandle(GetRegistry().slots.size() - 1U, 1);
  return LUX_STATUS_OK;
}

lux_status lux_ui_destroy(lux_ui_handle ui) {
  const Resolved resolved = Resolve(ui);
  if (resolved.status != LUX_STATUS_OK) {
    return resolved.status;
  }
  std::shared_ptr<UiContext> released;
  {
    const std::scoped_lock lock(GetRegistry().mutex);
    UiSlot& slot = GetRegistry().slots[static_cast<uint32_t>(ui) - 1U];
    if (slot.ui != resolved.ui) {
      return LUX_STATUS_INVALID_HANDLE;
    }
    released = std::move(slot.ui);
    Retire(slot);
  }
  released->config_watch = {};
  RemoveThemeSettings(released->player);
  umbra::c_api::internal::PumpPlayerTasks(released->player);
  return LUX_STATUS_OK;
}

lux_status lux_ui_dispatch(lux_ui_handle ui, const lux_ui_intent* intent) {
  const Resolved resolved = Resolve(ui);
  if (resolved.status != LUX_STATUS_OK) {
    return resolved.status;
  }
  if (intent == nullptr ||
      intent->struct_size <
          offsetof(lux_ui_intent, value) + sizeof(intent->value)) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  const std::optional<umbra::ui::Intent> converted = ToIntent(*intent);
  if (!converted) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  resolved.ui->driver->Dispatch(*converted);
  return umbra::c_api::internal::PumpPlayer(resolved.ui->player);
}

lux_status lux_ui_dispatch_key(lux_ui_handle ui, const char* key,
                               size_t key_size, uint8_t* handled) {
  const Resolved resolved = Resolve(ui);
  if (resolved.status != LUX_STATUS_OK) {
    return resolved.status;
  }
  if (handled == nullptr || (key == nullptr && key_size != 0)) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  const std::string_view name =
      key == nullptr ? std::string_view() : std::string_view(key, key_size);
  *handled = resolved.ui->driver->DispatchKey(name) ? 1 : 0;
  return umbra::c_api::internal::PumpPlayer(resolved.ui->player);
}

lux_status lux_ui_notify_presentation(lux_ui_handle ui, uint32_t presentation) {
  const Resolved resolved = Resolve(ui);
  if (resolved.status != LUX_STATUS_OK) {
    return resolved.status;
  }
  const std::optional<umbra::ui::PresentationMode> mode =
      ToPresentation(presentation);
  if (!mode) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  resolved.ui->driver->NotifyPresentation(*mode);
  return umbra::c_api::internal::PumpPlayer(resolved.ui->player);
}

lux_status lux_ui_report_presentation_available(lux_ui_handle ui,
                                                uint32_t presentation,
                                                uint32_t available) {
  const Resolved resolved = Resolve(ui);
  if (resolved.status != LUX_STATUS_OK) {
    return resolved.status;
  }
  const std::optional<umbra::ui::PresentationMode> mode =
      ToPresentation(presentation);
  if (!mode || *mode == umbra::ui::PresentationMode::kInline || available > 1) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  resolved.ui->driver->NotifyPresentationAvailable(*mode, available == 1);
  return umbra::c_api::internal::PumpPlayer(resolved.ui->player);
}

lux_status lux_ui_report_gamut(lux_ui_handle ui, uint32_t gamut) {
  const Resolved resolved = Resolve(ui);
  if (resolved.status != LUX_STATUS_OK) {
    return resolved.status;
  }
  const std::optional<umbra::theme::Palette> palette = ToPalette(gamut);
  if (!palette) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  UiContext& context = *resolved.ui;
  if (context.theme.feed != nullptr &&
      !ApplyTheme(context, *palette, context.applied)) {
    return LUX_STATUS_UNSUPPORTED;
  }
  context.gamut = gamut;
  return LUX_STATUS_OK;
}

lux_status lux_ui_report_contexts(lux_ui_handle ui,
                                  const lux_ui_contexts* contexts) {
  const Resolved resolved = Resolve(ui);
  if (resolved.status != LUX_STATUS_OK) {
    return resolved.status;
  }
  if (contexts == nullptr ||
      contexts->struct_size < offsetof(lux_ui_contexts, dynamic_range) +
                                  sizeof(contexts->dynamic_range)) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  const std::optional<umbra::theme::Contexts> reported = ToContexts(*contexts);
  if (!reported) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  UiContext& context = *resolved.ui;
  if (context.theme.feed != nullptr) {
    const std::optional<umbra::theme::Palette> palette =
        ToPalette(context.gamut);
    if (!palette || !ApplyTheme(context, *palette,
                                EffectiveContexts(context, *context.theme.feed,
                                                  reported))) {
      return LUX_STATUS_UNSUPPORTED;
    }
  }
  context.reported = reported;
  context.driver->Dispatch(umbra::ui::EngineEvent{
      umbra::ui::SystemMotionChanged{.reduced = reported->reduced_motion}});
  return umbra::c_api::internal::PumpPlayer(context.player);
}

lux_status lux_ui_report_ad_event(lux_ui_handle ui,
                                  const lux_ui_ad_event* event) {
  const Resolved resolved = Resolve(ui);
  if (resolved.status != LUX_STATUS_OK) {
    return resolved.status;
  }
  if (event == nullptr || event->struct_size < sizeof(lux_ui_ad_event) ||
      (event->flags & ~kAdFlags) != 0U) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  const std::optional<umbra::ads::AdProviderEvent::Type> type =
      ToAdEventType(event->type);
  if (!type) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  umbra::ads::AdProviderEvent translated;
  translated.type = *type;
  translated.pod_position = event->pod_position;
  translated.pod_size = event->pod_size;
  translated.skippable = (event->flags & LUX_UI_AD_FLAG_SKIPPABLE) != 0U;
  translated.current_time = ToAdTime(event->position_seconds);
  translated.skip_offset = ToAdTime(event->skip_offset_seconds);
  umbra::ads::ProviderCapabilities capabilities;
  capabilities.renders_own_ui =
      (event->flags & LUX_UI_AD_FLAG_PROVIDER_RENDERS_UI) != 0U;
  capabilities.owns_skip_control =
      (event->flags & LUX_UI_AD_FLAG_PROVIDER_OWNS_SKIP) != 0U;
  resolved.ui->ads->Translate(translated, capabilities);
  return umbra::c_api::internal::PumpPlayer(resolved.ui->player);
}

lux_status lux_ui_take_frame(lux_ui_handle ui, lux_ui_frame* frame) {
  const Resolved resolved = Resolve(ui);
  if (resolved.status != LUX_STATUS_OK) {
    return resolved.status;
  }
  if (frame == nullptr || frame->struct_size < kMinimumFrameSize) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  UiContext& context = *resolved.ui;
  const std::size_t covered = std::min<std::size_t>(
      LUX_UI_SECTION_COUNT,
      (frame->struct_size - kFrameHeader) / sizeof(uint64_t));
  const std::shared_ptr<const umbra::ui::ViewModel> previous = context.frame;
  context.frame = context.driver->TakeSnapshot();
  frame->changed_sections = 0;
  frame->now_us = context.driver->NowMicros();
  const std::span<uint64_t, LUX_UI_SECTION_COUNT> all_versions(
      frame->section_versions);
  const std::span<uint64_t> versions = all_versions.first(covered);
  for (std::size_t index = 0; index < umbra::ui::kSections.size(); ++index) {
    const umbra::ui::Section section = umbra::ui::kSections.at(index);
    const std::uint64_t version =
        umbra::ui::SectionVersion(*context.frame, section);
    versions[index] = version;
    if (previous == nullptr ||
        umbra::ui::SectionVersion(*previous, section) != version) {
      frame->changed_sections |= 1U << index;
      context.json.at(index).reset();
    }
  }
  frame->changed_sections |= PinTheme(context.theme, covered);
  for (std::size_t index = 0; index < kThemeSectionIds.size(); ++index) {
    const std::size_t id = kThemeSectionIds.at(index);
    if (id < covered) {
      versions[id] = context.theme.taken.at(index);
    }
  }
  for (std::size_t index = 0; index < kTailSections.size(); ++index) {
    const TailSection& tail = kTailSections.at(index);
    const std::uint64_t version = tail.version(*context.frame);
    const bool changed =
        previous == nullptr || tail.version(*previous) != version;
    if (changed) {
      context.tail_json.at(index).reset();
    }
    if (covered > tail.id) {
      versions[tail.id] = version;
      if (changed) {
        frame->changed_sections |= 1U << tail.id;
      }
    }
  }
  return LUX_STATUS_OK;
}

lux_status lux_ui_read_section(lux_ui_handle ui, uint32_t section, char* json,
                               size_t* json_size) {
  const Resolved resolved = Resolve(ui);
  if (resolved.status != LUX_STATUS_OK) {
    return resolved.status;
  }
  UiContext& context = *resolved.ui;
  if (section >= LUX_UI_SECTION_COUNT || !ValidBuffer(json, json_size) ||
      context.frame == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  for (std::size_t index = 0; index < kTailSections.size(); ++index) {
    const TailSection& tail = kTailSections.at(index);
    if (section != tail.id) {
      continue;
    }
    std::optional<std::string>& cached = context.tail_json.at(index);
    if (!cached) {
      cached = tail.json(*context.frame);
    }
    return CopyText(*cached, json, json_size);
  }
  if (section >= LUX_UI_VIEW_MODEL_SECTION_COUNT) {
    const auto themed = static_cast<std::size_t>(
        std::ranges::distance(kThemeSectionIds.begin(),
                              std::ranges::find(kThemeSectionIds, section)));
    const std::optional<std::string>& pinned = context.theme.json.at(themed);
    if (!pinned) {
      *json_size = 0;
      return LUX_STATUS_UNSUPPORTED;
    }
    return CopyText(*pinned, json, json_size);
  }
  std::optional<std::string>& cached = context.json.at(section);
  if (!cached) {
    cached = umbra::ui::SectionToJson(*context.frame,
                                      umbra::ui::kSections.at(section));
  }
  return CopyText(*cached, json, json_size);
}

lux_status lux_ui_poll_effect(lux_ui_handle ui, lux_ui_effect* effect,
                              char* text, size_t* text_size,
                              uint8_t* available) {
  const Resolved resolved = Resolve(ui);
  if (resolved.status != LUX_STATUS_OK) {
    return resolved.status;
  }
  if (effect == nullptr || available == nullptr ||
      !ValidBuffer(text, text_size) ||
      effect->struct_size < sizeof(lux_ui_effect)) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  umbra::ui::UiDriver& driver = *resolved.ui->driver;
  const umbra::ui::SequencedEffect* front = driver.PeekHostEffect();
  if (front == nullptr) {
    *available = 0;
    *text_size = 0;
    return LUX_STATUS_OK;
  }
  *available = 1;
  const EffectView view = Describe(*front);
  if (const lux_status status = CopyText(view.text, text, text_size);
      status != LUX_STATUS_OK) {
    return status;
  }
  const uint32_t caller_size = effect->struct_size;
  *effect = view.effect;
  effect->struct_size = caller_size;
  driver.PopHostEffect();
  return LUX_STATUS_OK;
}

lux_status lux_ui_get_time(lux_ui_handle ui, int64_t* now_us) {
  const Resolved resolved = Resolve(ui);
  if (resolved.status != LUX_STATUS_OK) {
    return resolved.status;
  }
  if (now_us == nullptr) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  *now_us = resolved.ui->driver->NowMicros();
  return LUX_STATUS_OK;
}

lux_status lux_ui_register_control(lux_ui_handle ui, const char* name,
                                   size_t name_size, const char* label_key,
                                   size_t label_key_size,
                                   const char* icon_token,
                                   size_t icon_token_size, uint32_t slot,
                                   uint32_t* control_id) {
  const Resolved resolved = Resolve(ui);
  if (resolved.status != LUX_STATUS_OK) {
    return resolved.status;
  }
  const std::optional<std::string_view> control_name = ToText(name, name_size);
  const std::optional<std::string_view> label =
      ToText(label_key, label_key_size);
  const std::optional<std::string_view> icon =
      ToText(icon_token, icon_token_size);
  const std::optional<umbra::ui::Slot> placement = ToSlot(slot);
  if (control_id == nullptr || !control_name || control_name->empty() ||
      !label || !icon || !placement) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  umbra::ui::UiDriver& driver = *resolved.ui->driver;
  if (FindCustom(driver, *control_name)) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  driver.Dispatch(umbra::ui::CatalogChange{
      umbra::ui::RegisterControl{.name = std::string(*control_name),
                                 .label_key = std::string(*label),
                                 .icon_token = std::string(*icon),
                                 .slot = *placement}});
  const std::optional<uint32_t> added = FindCustom(driver, *control_name);
  if (!added) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  *control_id = *added;
  return LUX_STATUS_OK;
}

lux_status lux_ui_update_control(lux_ui_handle ui, const char* name,
                                 size_t name_size, uint32_t visible,
                                 uint32_t enabled, uint32_t pressed) {
  const Resolved resolved = Resolve(ui);
  if (resolved.status != LUX_STATUS_OK) {
    return resolved.status;
  }
  const std::optional<std::string_view> control_name = ToText(name, name_size);
  const TriState shown = ToTriState(visible);
  const TriState usable = ToTriState(enabled);
  const TriState toggled = ToTriState(pressed);
  if (!control_name || !shown.valid || !usable.valid || !toggled.valid ||
      !FindCustom(*resolved.ui->driver, *control_name)) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  resolved.ui->driver->Dispatch(umbra::ui::CatalogChange{
      umbra::ui::UpdateControl{.name = std::string(*control_name),
                               .visible = shown.value,
                               .enabled = usable.value,
                               .pressed = toggled.value}});
  return LUX_STATUS_OK;
}

lux_status lux_theme_register(lux_handle player,
                              const lux_theme_registration* registration,
                              uint8_t* registered) {
  if (registered != nullptr) {
    *registered = 0;
  }
  umbra::c_api::internal::PlayerBridge bridge;
  if (const lux_status status =
          umbra::c_api::internal::AcquirePlayer(player, &bridge);
      status != LUX_STATUS_OK) {
    return status;
  }
  constexpr uint32_t kKnownFlags =
      LUX_THEME_REGISTRATION_ALLOW_DOWNGRADE |
      LUX_THEME_REGISTRATION_ALLOW_PUBLISHER_CHANGE;
  if (registration == nullptr || registered == nullptr ||
      registration->struct_size <
          offsetof(lux_theme_registration, expected_digest_size) +
              sizeof(registration->expected_digest_size) ||
      (registration->flags & ~kKnownFlags) != 0 ||
      registration->bundle == nullptr || registration->bundle_size == 0 ||
      (registration->expected_digest == nullptr) !=
          (registration->expected_digest_size == 0)) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  const std::shared_ptr<PlayerThemes> themes = ThemesOf(player, *bridge.player);
  ThemeRequest request = RequestOf(*bridge.player);
  const std::span<const uint8_t> bytes(registration->bundle,
                                       registration->bundle_size);
  const std::string bundle(bytes.begin(), bytes.end());
  umbra::theme::RegisteredTheme theme;
  std::vector<umbra::theme::Diagnostic> diagnostics;
  const bool accepted = themes->store->Register(
      umbra::theme::RegistrationRequest{
          .bundle = bundle,
          .expected_digest =
              registration->expected_digest == nullptr
                  ? std::string_view()
                  : std::string_view(registration->expected_digest,
                                     registration->expected_digest_size),
          .require_signature = request.require_signature,
          .allow_downgrade = (registration->flags &
                              LUX_THEME_REGISTRATION_ALLOW_DOWNGRADE) != 0,
          .allow_publisher_change =
              (registration->flags &
               LUX_THEME_REGISTRATION_ALLOW_PUBLISHER_CHANGE) != 0},
      theme, diagnostics);
  bool applied = false;
  if (const std::shared_ptr<UiContext> ui = UiOf(player);
      accepted && ui != nullptr &&
      themes->store->Resolve(
          SelectionOf(request, umbra::theme::Palette::kSrgb)) == theme.id) {
    std::string selected;
    applied = umbra::c_api::internal::SelectTheme(ui.get(), std::move(request),
                                                  selected, diagnostics);
  }
  themes->report =
      ThemeReport("registration", accepted, applied, theme, diagnostics);
  *registered = accepted ? 1 : 0;
  if (!themes->store->Registers()) {
    return LUX_STATUS_UNSUPPORTED;
  }
  return umbra::c_api::internal::PumpPlayer(player);
}

lux_status lux_theme_read_report(lux_handle player, char* json,
                                 size_t* json_size) {
  umbra::c_api::internal::PlayerBridge bridge;
  if (const lux_status status =
          umbra::c_api::internal::AcquirePlayer(player, &bridge);
      status != LUX_STATUS_OK) {
    return status;
  }
  if (!ValidBuffer(json, json_size)) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  return CopyText(ThemesOf(player, *bridge.player)->report, json, json_size);
}
}
