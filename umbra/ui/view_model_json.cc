#include "umbra/ui/view_model_json.h"

#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "umbra/ui/state.h"
#include "umbra/ui/types.h"
#include "umbra/ui/view_model.h"

namespace umbra::ui {
namespace {

template <class... Fs>
struct Overloaded : Fs... {
  using Fs::operator()...;
};
template <class... Fs>
Overloaded(Fs...) -> Overloaded<Fs...>;

constexpr std::string_view kHex = "0123456789abcdef";
constexpr std::string_view kReplacement = "\\ufffd";

std::size_t SequenceLength(std::string_view text, std::size_t offset) {
  const auto lead = static_cast<unsigned char>(text[offset]);
  std::size_t length = 0;
  if (lead >= 0xc2 && lead <= 0xdf) {
    length = 2;
  } else if (lead >= 0xe0 && lead <= 0xef) {
    length = 3;
  } else if (lead >= 0xf0 && lead <= 0xf4) {
    length = 4;
  }
  if (length == 0 || length > text.size() - offset) {
    return 0;
  }
  for (std::size_t index = 1; index < length; ++index) {
    const auto next = static_cast<unsigned char>(text[offset + index]);
    if (next < 0x80 || next > 0xbf) {
      return 0;
    }
    if (index == 1 &&
        ((lead == 0xe0 && next < 0xa0) || (lead == 0xed && next >= 0xa0) ||
         (lead == 0xf0 && next < 0x90) || (lead == 0xf4 && next >= 0x90))) {
      return 0;
    }
  }
  return length;
}

void AppendEscaped(std::string_view value, std::string& text) {
  for (std::size_t offset = 0; offset < value.size();) {
    const auto byte = static_cast<unsigned char>(value[offset]);
    if (byte == '"' || byte == '\\') {
      text += '\\';
      text += static_cast<char>(byte);
      ++offset;
    } else if (byte < 0x20) {
      text += "\\u00";
      text += kHex[(byte >> 4U) & 15U];
      text += kHex[byte & 15U];
      ++offset;
    } else if (byte < 0x80) {
      text += static_cast<char>(byte);
      ++offset;
    } else if (const std::size_t length = SequenceLength(value, offset);
               length != 0) {
      text.append(value.substr(offset, length));
      offset += length;
    } else {
      text += kReplacement;
      ++offset;
    }
  }
}

template <class E, std::size_t N>
std::string_view Name(const std::array<std::string_view, N>& names, E value) {
  return names.at(static_cast<std::size_t>(value));
}

constexpr std::array<std::string_view, 5> kControlKinds{
    "button", "toggle_button", "slider", "menu_button", "custom"};
constexpr std::array<std::string_view, 6> kRoles{
    "button",   "slider",        "menu",
    "menuitem", "menuitemradio", "menuitemcheckbox"};
constexpr std::array<std::string_view, 3> kSlots{"progress", "leading",
                                                 "trailing"};
constexpr std::array<std::string_view, 3> kLayouts{"desktop", "mobile", "tv"};
constexpr std::array<std::string_view, 2> kPoliteness{"polite", "assertive"};
constexpr std::array<std::string_view, 2> kOwners{"ui", "provider"};
constexpr std::array<std::string_view, 3> kSkips{"not_skippable", "waiting",
                                                 "available"};
constexpr std::array<std::string_view, 4> kAdPhases{"loading", "playing",
                                                    "paused", "buffering"};
constexpr std::array<std::string_view, 3> kPresentations{"inline", "fullscreen",
                                                         "picture_in_picture"};
constexpr std::array<std::string_view, 7> kPhases{
    "idle", "loading", "playing", "paused", "buffering", "ended", "error"};
constexpr std::array<std::string_view, 3> kMenuKinds{"submenu", "choice",
                                                     "toggle"};

std::string ControlName(const std::vector<ControlView>& controls,
                        ControlId id) {
  const ControlView* control = FindControl(controls, id);
  return control == nullptr ? "?" + std::to_string(static_cast<int>(id))
                            : control->name;
}

void WriteOptionalId(JsonWriter& out, const std::vector<ControlView>& controls,
                     const std::optional<ControlId>& id) {
  if (id) {
    out.String(ControlName(controls, *id));
  } else {
    out.Null();
  }
}

void WriteArgs(JsonWriter& out, const std::vector<TextArg>& args) {
  out.Begin('{');
  for (const TextArg& arg : args) {
    out.Key(arg.name);
    std::visit(
        Overloaded{[&out](std::int64_t value) { out.Int(value); },
                   [&out](double value) { out.Double(value); },
                   [&out](const std::string& value) { out.String(value); }},
        arg.value);
  }
  out.End('}');
}

void WriteControl(JsonWriter& out, const ControlView& control) {
  out.Begin('{');
  out.Key("control_id");
  out.Int(static_cast<std::int64_t>(control.id));
  out.Key("name");
  out.String(control.name);
  out.Key("kind");
  out.String(Name(kControlKinds, control.kind));
  out.Key("role");
  out.String(Name(kRoles, control.role));
  out.Key("slot");
  out.String(Name(kSlots, control.slot));
  out.Key("visible");
  out.Bool(control.visible);
  out.Key("enabled");
  out.Bool(control.enabled);
  out.Key("focusable");
  out.Bool(control.focusable);
  out.Key("pressed");
  if (control.pressed) {
    out.Bool(*control.pressed);
  } else {
    out.Null();
  }
  out.Key("expanded");
  if (control.expanded) {
    out.Bool(*control.expanded);
  } else {
    out.Null();
  }
  out.Key("label_key");
  out.String(control.label_key);
  out.Key("icon_token");
  out.String(control.icon_token);
  if (control.role == Role::kSlider) {
    out.Key("value_min");
    out.Double(control.value_min);
    out.Key("value_max");
    out.Double(control.value_max);
    out.Key("value_now");
    out.Double(control.value_now);
  }
  if (control.value_text) {
    out.Key("value_text");
    out.Begin('{');
    out.Key("key");
    out.String(control.value_text->key);
    out.Key("args");
    WriteArgs(out, control.value_text->args);
    out.End('}');
  }
  out.End('}');
}

void WriteMenuNode(JsonWriter& out, const MenuNode& node) {
  out.Begin('{');
  out.Key("id");
  out.String(node.id);
  out.Key("label_key");
  out.String(node.label_key);
  out.Key("kind");
  out.String(Name(kMenuKinds, node.kind));
  out.Key("selected");
  out.Bool(node.selected);
  if (!node.label_args.empty()) {
    out.Key("label_args");
    WriteArgs(out, node.label_args);
  }
  out.Key("children");
  out.Begin('[');
  for (const MenuNode& child : node.children) {
    WriteMenuNode(out, child);
  }
  out.End(']');
  out.End('}');
}

void WriteRange(JsonWriter& out, const TimeRange& range) {
  out.Begin('[');
  out.Int(range.start_us);
  out.Int(range.end_us);
  out.End(']');
}

void WriteControlsSection(JsonWriter& out, const ViewModel& vm) {
  out.Begin('{');
  out.Key("version");
  out.Int(static_cast<std::int64_t>(vm.controls.version));
  out.Key("items");
  out.Begin('[');
  for (const ControlView& control : vm.controls.controls) {
    WriteControl(out, control);
  }
  out.End(']');
  out.End('}');
}

void WriteMenuSection(JsonWriter& out, const ViewModel& vm) {
  out.Begin('{');
  out.Key("version");
  out.Int(static_cast<std::int64_t>(vm.menu.version));
  out.Key("open");
  out.Bool(vm.menu.open);
  out.Key("path");
  out.Begin('[');
  for (const std::uint32_t index : vm.menu.path) {
    out.Int(index);
  }
  out.End(']');
  out.Key("highlighted");
  out.Int(vm.menu.highlighted);
  out.Key("root");
  if (vm.menu.root) {
    WriteMenuNode(out, *vm.menu.root);
  } else {
    out.Null();
  }
  out.End('}');
}

void WriteSeekBarSection(JsonWriter& out, const ViewModel& vm) {
  const SeekBarSection& seek = vm.seek_bar;
  out.Begin('{');
  out.Key("version");
  out.Int(static_cast<std::int64_t>(seek.version));
  out.Key("playhead");
  out.Begin('{');
  out.Key("position_us");
  out.Int(seek.playhead.position_us);
  out.Key("rate");
  out.Double(seek.playhead.rate);
  out.Key("anchor_us");
  out.Int(seek.playhead.anchor_us);
  out.End('}');
  out.Key("duration_us");
  out.Int(seek.duration_us);
  out.Key("duration_known");
  out.Bool(seek.duration_known);
  out.Key("live");
  out.Bool(seek.live);
  out.Key("window_us");
  WriteRange(out, TimeRange{.start_us = seek.window_start_us,
                            .end_us = seek.window_end_us});
  out.Key("buffered_us");
  out.Begin('[');
  for (const TimeRange& range : seek.buffered) {
    WriteRange(out, range);
  }
  out.End(']');
  out.Key("scrub");
  if (seek.scrub) {
    out.Begin('{');
    out.Key("fraction");
    out.Double(seek.scrub->fraction);
    out.Key("position_us");
    out.Int(seek.scrub->position_us);
    out.End('}');
  } else {
    out.Null();
  }
  out.End('}');
}

void WriteFocusSection(JsonWriter& out, const ViewModel& vm) {
  const auto& controls = vm.controls.controls;
  out.Begin('{');
  out.Key("version");
  out.Int(static_cast<std::int64_t>(vm.focus.version));
  out.Key("target");
  WriteOptionalId(out, controls, vm.focus.target);
  out.Key("restore");
  out.String(ControlName(controls, vm.focus.restore));
  out.Key("edges");
  out.Begin('[');
  for (const FocusEdges& edges : vm.focus.edges) {
    out.Begin('{');
    out.Key("id");
    out.String(ControlName(controls, edges.id));
    out.Key("up");
    WriteOptionalId(out, controls, edges.up);
    out.Key("down");
    WriteOptionalId(out, controls, edges.down);
    out.Key("left");
    WriteOptionalId(out, controls, edges.left);
    out.Key("right");
    WriteOptionalId(out, controls, edges.right);
    out.End('}');
  }
  out.End(']');
  out.End('}');
}

void WriteAnnouncementsSection(JsonWriter& out, const ViewModel& vm) {
  out.Begin('{');
  out.Key("version");
  out.Int(static_cast<std::int64_t>(vm.announcements.version));
  out.Key("queue");
  out.Begin('[');
  for (const Announcement& item : vm.announcements.queue) {
    out.Begin('{');
    out.Key("sequence");
    out.Int(static_cast<std::int64_t>(item.sequence));
    out.Key("key");
    out.String(item.key);
    out.Key("args");
    WriteArgs(out, item.args);
    out.Key("politeness");
    out.String(Name(kPoliteness, item.politeness));
    out.End('}');
  }
  out.End(']');
  out.End('}');
}

void WriteModesSection(JsonWriter& out, const ViewModel& vm) {
  const ModesSection& modes = vm.modes;
  out.Begin('{');
  out.Key("version");
  out.Int(static_cast<std::int64_t>(modes.version));
  out.Key("phase");
  out.String(Name(kPhases, modes.phase));
  out.Key("spinner");
  out.Bool(modes.spinner);
  out.Key("error");
  if (modes.error) {
    out.Begin('{');
    out.Key("code");
    out.Int(static_cast<std::int64_t>(modes.error->code));
    out.Key("retryable");
    out.Bool(modes.error->retryable);
    out.End('}');
  } else {
    out.Null();
  }
  out.Key("chrome_visible");
  out.Bool(modes.chrome_visible);
  out.Key("ad");
  out.Begin('{');
  out.Key("active");
  out.Bool(modes.ad_active);
  out.Key("owner");
  out.String(Name(kOwners, modes.ad_owner));
  out.Key("skip");
  out.String(Name(kSkips, modes.ad_skip));
  out.Key("phase");
  out.String(Name(kAdPhases, modes.ad_phase));
  out.Key("provider_owns_skip");
  out.Bool(modes.ad_provider_owns_skip);
  out.Key("show_countdown");
  out.Bool(modes.ad_show_countdown);
  out.Key("show_pod_position");
  out.Bool(modes.ad_show_pod_position);
  out.Key("countdown_seconds");
  out.Int(modes.ad_countdown_seconds);
  out.Key("pod_index");
  out.Int(modes.ad_pod_index);
  out.Key("pod_size");
  out.Int(modes.ad_pod_size);
  out.End('}');
  out.Key("presentation");
  out.String(Name(kPresentations, modes.presentation));
  out.Key("pip");
  out.Begin('{');
  out.Key("suspended");
  out.Bool(modes.suspended);
  out.Key("held");
  out.Bool(modes.pip_held);
  out.Key("restore");
  out.String(Name(kPresentations, modes.pip_restore));
  out.Key("captions_mirrored");
  out.Bool(modes.captions_mirrored);
  out.End('}');
  out.Key("layout");
  out.String(Name(kLayouts, modes.layout));
  out.Key("rtl");
  out.Bool(modes.rtl);
  out.End('}');
}

}

void JsonWriter::Begin(char open) {
  Separate();
  text_ += open;
  stack_.push_back(false);
}

void JsonWriter::End(char close) {
  const bool had_items = stack_.back();
  stack_.pop_back();
  if (had_items) {
    Newline();
  }
  text_ += close;
}

void JsonWriter::Key(std::string_view key) {
  Separate();
  text_ += '"';
  AppendEscaped(key, text_);
  text_ += style_ == JsonStyle::kIndented ? "\": " : "\":";
  after_key_ = true;
}

void JsonWriter::String(std::string_view value) {
  Separate();
  text_ += '"';
  AppendEscaped(value, text_);
  text_ += '"';
}

void JsonWriter::Raw(std::string_view value) {
  Separate();
  text_ += value;
}

void JsonWriter::Int(std::int64_t value) { Raw(std::to_string(value)); }

void JsonWriter::Bool(bool value) { Raw(value ? "true" : "false"); }

void JsonWriter::Null() { Raw("null"); }

void JsonWriter::Double(double value) {
  if (!std::isfinite(value)) {
    Null();
    return;
  }
  std::array<char, 32> buffer{};
  const auto result =
      std::to_chars(buffer.data(), std::to_address(buffer.end()), value);
  Raw(std::string_view(buffer.data(), static_cast<std::size_t>(std::distance(
                                          buffer.data(), result.ptr))));
}

std::string JsonWriter::Take() {
  if (style_ == JsonStyle::kIndented) {
    text_ += '\n';
  }
  return std::move(text_);
}

void JsonWriter::Separate() {
  if (after_key_) {
    after_key_ = false;
    return;
  }
  if (stack_.empty()) {
    return;
  }
  if (stack_.back()) {
    text_ += ',';
  }
  stack_.back() = true;
  Newline();
}

void JsonWriter::Newline() {
  if (style_ != JsonStyle::kIndented) {
    return;
  }
  text_ += '\n';
  text_.append(stack_.size() * 2, ' ');
}

std::string_view SectionName(Section section) {
  constexpr std::array<std::string_view, 6> kNames{
      "controls", "menu", "seek_bar", "focus", "announcements", "modes"};
  return kNames.at(static_cast<std::size_t>(section));
}

std::string_view PresentationName(PresentationMode mode) {
  return Name(kPresentations, mode);
}

std::uint64_t SectionVersion(const ViewModel& view_model, Section section) {
  switch (section) {
    case Section::kControls:
      return view_model.controls.version;
    case Section::kMenu:
      return view_model.menu.version;
    case Section::kSeekBar:
      return view_model.seek_bar.version;
    case Section::kFocus:
      return view_model.focus.version;
    case Section::kAnnouncements:
      return view_model.announcements.version;
    case Section::kModes:
      return view_model.modes.version;
  }
  return 0;
}

void WriteSection(JsonWriter& out, const ViewModel& view_model,
                  Section section) {
  switch (section) {
    case Section::kControls:
      WriteControlsSection(out, view_model);
      break;
    case Section::kMenu:
      WriteMenuSection(out, view_model);
      break;
    case Section::kSeekBar:
      WriteSeekBarSection(out, view_model);
      break;
    case Section::kFocus:
      WriteFocusSection(out, view_model);
      break;
    case Section::kAnnouncements:
      WriteAnnouncementsSection(out, view_model);
      break;
    case Section::kModes:
      WriteModesSection(out, view_model);
      break;
  }
}

std::string SectionToJson(const ViewModel& view_model, Section section) {
  JsonWriter out(JsonStyle::kCompact);
  WriteSection(out, view_model, section);
  return out.Take();
}

}
