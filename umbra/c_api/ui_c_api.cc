#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "umbra/base/tick_clock.h"
#include "umbra/c_api/abi.h"
#include "umbra/c_api/c_api.h"
#include "umbra/c_api/player_bridge.h"
#include "umbra/c_api/ui_testing.h"
#include "umbra/player/events.h"
#include "umbra/player_ui/player_ui_adapter.h"
#include "umbra/ui/driver.h"
#include "umbra/ui/effect.h"
#include "umbra/ui/input.h"
#include "umbra/ui/types.h"
#include "umbra/ui/view_model.h"
#include "umbra/ui/view_model_json.h"

namespace {

static_assert(std::variant_size_v<umbra::ui::Intent> ==
              LUX_UI_INTENT_TOGGLE_CAPTIONS + 1);
static_assert(umbra::ui::kSections.size() == LUX_UI_SECTION_COUNT);

struct UiContext {
  lux_handle player = 0;
  std::unique_ptr<umbra::player_ui::PlayerUiAdapter> adapter;
  std::unique_ptr<umbra::ui::UiDriver> driver;
  std::shared_ptr<const umbra::ui::ViewModel> frame;
  std::array<std::optional<std::string>, LUX_UI_SECTION_COUNT> json;
  umbra::player::Subscription config_watch;
};

struct UiSlot {
  uint32_t generation = 1;
  std::shared_ptr<UiContext> ui;
};

struct UiRegistry {
  std::mutex mutex;
  std::vector<UiSlot> slots;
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
    default:
      return std::nullopt;
  }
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
  } else if (const auto* mirroring =
                 std::get_if<ui::SetCaptionMirroring>(&sequenced.effect)) {
    view.effect.kind = LUX_UI_EFFECT_SET_CAPTION_MIRRORING;
    view.effect.enabled = mirroring->enabled ? 1U : 0U;
  }
  return view;
}

}

namespace umbra::c_api::internal {

void ReleasePlayerUi(lux_handle player) {
  std::vector<std::shared_ptr<UiContext>> released;
  {
    const std::scoped_lock lock(GetRegistry().mutex);
    for (UiSlot& slot : GetRegistry().slots) {
      if (slot.ui != nullptr && slot.ui->player == player) {
        released.push_back(std::move(slot.ui));
        Retire(slot);
      }
    }
  }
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
  auto context = std::make_shared<UiContext>();
  context->player = player;
  context->adapter =
      std::make_unique<umbra::player_ui::PlayerUiAdapter>(*bridge.player);
  umbra::ui::UiDriver::Options options;
  options.config = umbra::player_ui::UiConfigFromSettings(
      *bridge.player, *layout, config->right_to_left != 0);
  options.post_delayed_task = [post = std::move(bridge.post_task)](
                                  std::function<void()> task,
                                  umbra::ui::Micros delay_us) {
    post(std::move(task), std::chrono::microseconds(delay_us));
  };
  options.request_frame = std::move(bridge.notify);
  context->driver = std::make_unique<umbra::ui::UiDriver>(
      umbra::base::GetDefaultTickClock(), *context->adapter,
      std::move(options));
  context->config_watch = umbra::player_ui::WatchUiConfig(
      *bridge.player, *layout, config->right_to_left != 0,
      [driver = context->driver.get()](umbra::ui::UiConfig updated) {
        driver->SetConfig(std::move(updated));
      });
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

lux_status lux_ui_take_frame(lux_ui_handle ui, lux_ui_frame* frame) {
  const Resolved resolved = Resolve(ui);
  if (resolved.status != LUX_STATUS_OK) {
    return resolved.status;
  }
  if (frame == nullptr || frame->struct_size < sizeof(lux_ui_frame)) {
    return LUX_STATUS_INVALID_ARGUMENT;
  }
  UiContext& context = *resolved.ui;
  const std::shared_ptr<const umbra::ui::ViewModel> previous = context.frame;
  context.frame = context.driver->TakeSnapshot();
  frame->changed_sections = 0;
  frame->now_us = context.driver->NowMicros();
  const std::span<uint64_t, LUX_UI_SECTION_COUNT> versions(
      frame->section_versions);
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
}
