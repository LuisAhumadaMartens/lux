#include "umbra/theme/section_decode.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "json_access.h"
#include "umbra/base/json.h"
#include "umbra/theme/animation.h"
#include "umbra/theme/colour.h"
#include "umbra/theme/resolver.h"
#include "umbra/theme/svg_icon.h"
#include "umbra/theme/video_filter.h"

namespace umbra::theme {
namespace {

constexpr base::JsonLimits kSectionLimits{.max_nesting = 32,
                                          .max_entries = 1U << 14U};

constexpr int64_t kMaxDurationMs = 10000;
constexpr int64_t kMaxDelayMs = 1000;
constexpr int64_t kMaxStaggerStepMs = 200;
constexpr base::JsonLimits kAnimationLimits{.max_nesting = 32,
                                            .max_entries = 1U << 18U};

absl::Status Malformed() {
  return absl::InvalidArgumentError("A theme section is malformed");
}

absl::StatusOr<base::JsonValue> Parse(std::string_view body) {
  return base::ParseJson(body, kSectionLimits);
}

std::optional<Rgba> ReadColour(const base::JsonValue* value) {
  const base::JsonValue::Object* object = AsObject(value);
  if (object == nullptr) {
    return std::nullopt;
  }
  const std::optional<double> red = AsNumber(Member(*object, "red"));
  const std::optional<double> green = AsNumber(Member(*object, "green"));
  const std::optional<double> blue = AsNumber(Member(*object, "blue"));
  const std::optional<double> alpha = AsNumber(Member(*object, "alpha"));
  if (!red || !green || !blue || !alpha) {
    return std::nullopt;
  }
  return Rgba{.red = *red, .green = *green, .blue = *blue, .alpha = *alpha};
}

absl::StatusOr<ResolvedToken> ReadToken(const base::JsonValue& entry) {
  const base::JsonValue::Object* object = AsObject(&entry);
  if (object == nullptr) {
    return Malformed();
  }
  const std::string* type = AsString(Member(*object, "type"));
  const base::JsonValue* value = Member(*object, "value");
  if (type == nullptr || value == nullptr) {
    return Malformed();
  }
  ResolvedToken token{.type = *type, .value = *value, .colours = {}};
  if (*type == "color") {
    if (const std::optional<Rgba> colour = ReadColour(value)) {
      token.colours.push_back(*colour);
    }
  } else if (*type == "shadow") {
    if (const base::JsonValue::Array* layers = AsArray(value)) {
      for (const base::JsonValue& layer : *layers) {
        const base::JsonValue::Object* members = AsObject(&layer);
        const std::optional<Rgba> colour =
            members == nullptr ? std::nullopt
                               : ReadColour(Member(*members, "color"));
        if (!colour) {
          return Malformed();
        }
        token.colours.push_back(*colour);
      }
    }
  }
  return token;
}

ResolvedFilterOperation ReadFilterOperation(
    const base::JsonValue::Object& members) {
  ResolvedFilterOperation operation;
  for (const base::JsonMember& member : members) {
    if (const std::string* text = AsString(&member.value)) {
      if (member.key == "op") {
        operation.op = *text;
      }
      continue;
    }
    if (const std::optional<double> number = AsNumber(&member.value)) {
      operation.parameters.emplace(member.key, *number);
      continue;
    }
    if (const std::optional<Rgba> colour = ReadColour(&member.value)) {
      operation.colours.emplace(member.key, *colour);
    }
  }
  return operation;
}

void ReadFilterEffect(const base::JsonValue* effect,
                      ResolvedFilterStack& stack) {
  const std::string* name =
      effect != nullptr ? AsString(effect->Find("name")) : nullptr;
  if (name == nullptr) {
    return;
  }
  stack.effect = *name;
  const base::JsonValue::Object* parameters =
      AsObject(effect->Find("parameters"));
  if (parameters == nullptr) {
    return;
  }
  for (const base::JsonMember& parameter : *parameters) {
    if (const std::optional<double> number = AsNumber(&parameter.value)) {
      stack.effect_parameters.emplace(parameter.key, *number);
    }
  }
}

SurfaceKind SurfaceKindOf(std::string_view name) {
  if (name == "solid") {
    return SurfaceKind::kSolid;
  }
  if (name == "scrim") {
    return SurfaceKind::kScrim;
  }
  return name == "glass" ? SurfaceKind::kGlass : SurfaceKind::kNone;
}

bool ReadNumbers(const base::JsonValue::Array& items, size_t first,
                 SvgPoint& point) {
  const std::optional<double> x = AsNumber(&items[first]);
  const std::optional<double> y = AsNumber(&items[first + 1]);
  if (!x || !y) {
    return false;
  }
  point = SvgPoint{.x = *x, .y = *y};
  return true;
}

absl::StatusOr<SvgCommand> ReadCommand(const base::JsonValue& value) {
  const base::JsonValue::Array* items = AsArray(&value);
  if (items == nullptr || items->empty()) {
    return Malformed();
  }
  const std::string* op = AsString(&items->front());
  if (op == nullptr) {
    return Malformed();
  }
  SvgCommand command{
      .op = SvgOp::kClose, .end = {}, .control1 = {}, .control2 = {}};
  if (*op == "Z" && items->size() == 1) {
    return command;
  }
  if (*op == "C" && items->size() == 7) {
    command.op = SvgOp::kCubic;
    if (!ReadNumbers(*items, 1, command.control1) ||
        !ReadNumbers(*items, 3, command.control2) ||
        !ReadNumbers(*items, 5, command.end)) {
      return Malformed();
    }
    return command;
  }
  if ((*op == "M" || *op == "L") && items->size() == 3) {
    command.op = *op == "M" ? SvgOp::kMove : SvgOp::kLine;
    if (!ReadNumbers(*items, 1, command.end)) {
      return Malformed();
    }
    return command;
  }
  return Malformed();
}

absl::StatusOr<SvgNode> ReadNode(const base::JsonValue& value, size_t index) {
  const base::JsonValue::Object* object = AsObject(&value);
  if (object == nullptr) {
    return Malformed();
  }
  const std::string* element = AsString(Member(*object, "element"));
  const base::JsonValue* parent = Member(*object, "parent");
  const base::JsonValue::Object* attributes =
      AsObject(Member(*object, "attributes"));
  const base::JsonValue::Array* commands = AsArray(Member(*object, "commands"));
  if (element == nullptr || parent == nullptr || attributes == nullptr ||
      commands == nullptr || commands->size() > kMaxSvgCommands) {
    return Malformed();
  }
  SvgNode node{.element = *element,
               .attributes = {},
               .parent = std::nullopt,
               .commands = {}};
  if (const std::optional<int64_t> above = AsInteger(parent)) {
    if (*above < 0 || std::cmp_greater_equal(*above, index)) {
      return Malformed();
    }
    node.parent = static_cast<size_t>(*above);
  }
  for (const base::JsonMember& member : *attributes) {
    const std::string* text = AsString(&member.value);
    if (text == nullptr) {
      return Malformed();
    }
    node.attributes.emplace(member.key, *text);
  }
  node.commands.reserve(commands->size());
  for (const base::JsonValue& item : *commands) {
    absl::StatusOr<SvgCommand> command = ReadCommand(item);
    if (!command.ok()) {
      return command.status();
    }
    node.commands.push_back(*command);
  }
  return node;
}

absl::StatusOr<SvgIcon> ReadIcon(const base::JsonValue& value) {
  const base::JsonValue::Object* object = AsObject(&value);
  if (object == nullptr) {
    return Malformed();
  }
  const base::JsonValue::Array* view_box = AsArray(Member(*object, "view_box"));
  const base::JsonValue::Array* nodes = AsArray(Member(*object, "nodes"));
  SvgIcon icon{.view_box = {}, .nodes = {}};
  if (view_box == nullptr || nodes == nullptr ||
      view_box->size() != icon.view_box.size()) {
    return Malformed();
  }
  for (size_t side = 0; side < icon.view_box.size(); ++side) {
    const std::optional<double> number = AsNumber(&(*view_box)[side]);
    if (!number) {
      return Malformed();
    }
    icon.view_box.at(side) = *number;
  }
  icon.nodes.reserve(nodes->size());
  for (size_t index = 0; index < nodes->size(); ++index) {
    absl::StatusOr<SvgNode> node = ReadNode((*nodes)[index], index);
    if (!node.ok()) {
      return node.status();
    }
    icon.nodes.push_back(*std::move(node));
  }
  return icon;
}

absl::StatusOr<IconMap> ReadDrawings(std::string_view body,
                                     std::string_view member_name) {
  const absl::StatusOr<base::JsonValue> parsed = Parse(body);
  if (!parsed.ok()) {
    return parsed.status();
  }
  const base::JsonValue::Object* root = AsObject(&*parsed);
  const base::JsonValue::Object* icons =
      root == nullptr ? nullptr : AsObject(Member(*root, member_name));
  if (icons == nullptr) {
    return Malformed();
  }
  IconMap map;
  for (const base::JsonMember& member : *icons) {
    absl::StatusOr<SvgIcon> icon = ReadIcon(member.value);
    if (!icon.ok()) {
      return icon.status();
    }
    map.emplace(member.key, *std::move(icon));
  }
  return map;
}

bool ReadValues(const base::JsonValue* value, std::span<double> numbers) {
  const base::JsonValue::Array* items = AsArray(value);
  if (items == nullptr || items->size() != numbers.size()) {
    return false;
  }
  for (size_t index = 0; index < numbers.size(); ++index) {
    const std::optional<double> number = AsNumber(&(*items)[index]);
    if (!number) {
      return false;
    }
    numbers[index] = *number;
  }
  return true;
}

absl::StatusOr<ResolvedEasing> ReadEasing(const base::JsonValue* value) {
  const base::JsonValue::Object* object = AsObject(value);
  if (object == nullptr) {
    return Malformed();
  }
  const std::string* kind = AsString(Member(*object, "kind"));
  if (kind == nullptr) {
    return Malformed();
  }
  ResolvedEasing easing;
  if (*kind == "curve") {
    easing.kind = EasingKind::kCurve;
    if (!ReadValues(Member(*object, "curve"), easing.curve)) {
      return Malformed();
    }
  } else if (*kind == "samples") {
    easing.kind = EasingKind::kSamples;
    const base::JsonValue::Array* samples = AsArray(Member(*object, "samples"));
    if (samples == nullptr || samples->size() < 2 ||
        samples->size() > kMaxSpringSamples) {
      return Malformed();
    }
    easing.samples.resize(samples->size());
    if (!ReadValues(Member(*object, "samples"), easing.samples)) {
      return Malformed();
    }
  } else if (*kind != "linear") {
    return Malformed();
  }
  return easing;
}

absl::StatusOr<ResolvedKeyframe> ReadKeyframe(const base::JsonValue& entry,
                                              AnimationProperty property) {
  const base::JsonValue::Object* object = AsObject(&entry);
  if (object == nullptr) {
    return Malformed();
  }
  const std::optional<double> offset = AsNumber(Member(*object, "offset"));
  const base::JsonValue* value = Member(*object, "value");
  absl::StatusOr<ResolvedEasing> easing = ReadEasing(Member(*object, "easing"));
  if (!offset || value == nullptr || !easing.ok()) {
    return Malformed();
  }
  ResolvedKeyframe keyframe{.offset = *offset,
                            .numbers = {0, 0},
                            .source = {},
                            .colour = {},
                            .easing = *std::move(easing)};
  if (IsColourProperty(property)) {
    const std::optional<Rgba> colour = ReadColour(value);
    if (!colour) {
      return Malformed();
    }
    keyframe.colour = *colour;
    return keyframe;
  }
  switch (property) {
    case AnimationProperty::kPath:
    case AnimationProperty::kClip: {
      const std::string* source = AsString(value);
      if (source == nullptr) {
        return Malformed();
      }
      keyframe.source = *source;
      break;
    }
    case AnimationProperty::kTranslate:
    case AnimationProperty::kScale:
    case AnimationProperty::kTrim:
      if (!ReadValues(value, keyframe.numbers)) {
        return Malformed();
      }
      break;
    default: {
      const std::optional<double> number = AsNumber(value);
      if (!number) {
        return Malformed();
      }
      keyframe.numbers[0] = *number;
    }
  }
  return keyframe;
}

absl::StatusOr<ResolvedTrack> ReadTrack(const base::JsonValue& entry) {
  const base::JsonValue::Object* object = AsObject(&entry);
  if (object == nullptr) {
    return Malformed();
  }
  const std::string* target = AsString(Member(*object, "target"));
  const std::string* name = AsString(Member(*object, "property"));
  const std::optional<int64_t> stop = AsInteger(Member(*object, "stop"));
  const std::optional<int64_t> stagger =
      AsInteger(Member(*object, "stagger_ms"));
  const base::JsonValue::Array* keyframes =
      AsArray(Member(*object, "keyframes"));
  if (target == nullptr || name == nullptr || !stop || !stagger ||
      *stagger < 0 || *stagger > kMaxStaggerStepMs || keyframes == nullptr ||
      keyframes->empty()) {
    return Malformed();
  }
  const std::optional<AnimationProperty> property = PropertyNamed(*name);
  if (!property) {
    return Malformed();
  }
  ResolvedTrack track;
  track.target = *target;
  track.property = *property;
  track.stop = *stop;
  track.stagger_ms = *stagger;
  if (!ReadValues(Member(*object, "origin"), track.origin)) {
    return Malformed();
  }
  track.keyframes.reserve(keyframes->size());
  for (const base::JsonValue& item : *keyframes) {
    absl::StatusOr<ResolvedKeyframe> keyframe = ReadKeyframe(item, *property);
    if (!keyframe.ok()) {
      return keyframe.status();
    }
    track.keyframes.push_back(*std::move(keyframe));
  }
  return track;
}

absl::StatusOr<ResolvedAnimation> ReadAnimation(const std::string& slot,
                                                const base::JsonValue& entry) {
  const base::JsonValue::Object* object = AsObject(&entry);
  if (object == nullptr) {
    return Malformed();
  }
  const std::optional<bool> loop = AsBool(Member(*object, "loop"));
  const std::optional<bool> alternate = AsBool(Member(*object, "alternate"));
  const std::optional<int64_t> duration =
      AsInteger(Member(*object, "duration_ms"));
  const std::optional<int64_t> delay = AsInteger(Member(*object, "delay_ms"));
  const base::JsonValue::Array* tracks = AsArray(Member(*object, "tracks"));
  if (!loop || !alternate || !duration || !delay || tracks == nullptr ||
      *duration <= 0 || *duration > kMaxDurationMs || *delay < 0 ||
      *delay > kMaxDelayMs) {
    return Malformed();
  }
  ResolvedAnimation animation{.slot = slot,
                              .is_loop = *loop,
                              .alternate = *alternate,
                              .duration_ms = *duration,
                              .delay_ms = *delay,
                              .tracks = {}};
  animation.tracks.reserve(tracks->size());
  for (const base::JsonValue& item : *tracks) {
    absl::StatusOr<ResolvedTrack> track = ReadTrack(item);
    if (!track.ok()) {
      return track.status();
    }
    animation.tracks.push_back(*std::move(track));
  }
  return animation;
}

}

absl::StatusOr<SurfaceSet> DecodeSurfacesSection(std::string_view body) {
  const absl::StatusOr<base::JsonValue> parsed = Parse(body);
  if (!parsed.ok()) {
    return parsed.status();
  }
  const base::JsonValue::Object* surfaces = AsObject(parsed->Find("surfaces"));
  const base::JsonValue::Object* filters = AsObject(parsed->Find("filters"));
  if (surfaces == nullptr || filters == nullptr) {
    return Malformed();
  }
  SurfaceSet set;
  for (const base::JsonMember& filter : *filters) {
    const base::JsonValue::Array* operations =
        AsArray(filter.value.Find("operations"));
    if (operations == nullptr) {
      return Malformed();
    }
    ResolvedFilterStack stack;
    for (const base::JsonValue& entry : *operations) {
      const base::JsonValue::Object* members = AsObject(&entry);
      if (members == nullptr) {
        return Malformed();
      }
      stack.operations.push_back(ReadFilterOperation(*members));
    }
    ReadFilterEffect(filter.value.Find("effect"), stack);
    set.filters.emplace(filter.key, std::move(stack));
  }
  for (const base::JsonMember& member : *surfaces) {
    const std::string* kind = AsString(member.value.Find("kind"));
    if (kind == nullptr) {
      return Malformed();
    }
    const std::string* filter = AsString(member.value.Find("filter"));
    set.surfaces.emplace(
        member.key,
        DecodedSurface{.kind = SurfaceKindOf(*kind),
                       .colour = ReadColour(member.value.Find("color")),
                       .tint = ReadColour(member.value.Find("tint")),
                       .fallback = ReadColour(member.value.Find("fallback")),
                       .filter = filter == nullptr ? std::string() : *filter});
  }
  return set;
}

absl::StatusOr<std::string> DecodeThemeId(std::string_view palette_body) {
  const absl::StatusOr<base::JsonValue> parsed = Parse(palette_body);
  if (!parsed.ok()) {
    return parsed.status();
  }
  const base::JsonValue::Object* root = AsObject(&*parsed);
  const std::string* theme =
      root == nullptr ? nullptr : AsString(Member(*root, "theme"));
  if (theme == nullptr) {
    return Malformed();
  }
  return *theme;
}

absl::StatusOr<TokenMap> DecodeTokensSection(std::string_view body) {
  const absl::StatusOr<base::JsonValue> parsed = Parse(body);
  if (!parsed.ok()) {
    return parsed.status();
  }
  const base::JsonValue::Object* root = AsObject(&*parsed);
  const base::JsonValue::Object* tokens =
      root == nullptr ? nullptr : AsObject(Member(*root, "tokens"));
  if (tokens == nullptr) {
    return Malformed();
  }
  TokenMap map;
  for (const base::JsonMember& member : *tokens) {
    absl::StatusOr<ResolvedToken> token = ReadToken(member.value);
    if (!token.ok()) {
      return token.status();
    }
    map.emplace(member.key, *std::move(token));
  }
  return map;
}

absl::StatusOr<IconMap> DecodeIconsSection(std::string_view body) {
  return ReadDrawings(body, "icons");
}

absl::StatusOr<IconMap> DecodeDecorationsSection(std::string_view body) {
  return ReadDrawings(body, "decorations");
}

absl::StatusOr<AnimationMap> DecodeAnimationsSection(std::string_view body) {
  const absl::StatusOr<base::JsonValue> parsed =
      base::ParseJson(body, kAnimationLimits);
  if (!parsed.ok()) {
    return parsed.status();
  }
  const base::JsonValue::Object* root = AsObject(&*parsed);
  const base::JsonValue::Object* animations =
      root == nullptr ? nullptr : AsObject(Member(*root, "animations"));
  if (animations == nullptr) {
    return Malformed();
  }
  AnimationMap map;
  for (const base::JsonMember& member : *animations) {
    absl::StatusOr<ResolvedAnimation> animation =
        ReadAnimation(member.key, member.value);
    if (!animation.ok()) {
      return animation.status();
    }
    map.emplace(member.key, *std::move(animation));
  }
  return map;
}

}
