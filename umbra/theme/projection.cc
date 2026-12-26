#include "umbra/theme/projection.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/escaping.h"
#include "json_access.h"
#include "umbra/base/json.h"
#include "umbra/theme/animation.h"
#include "umbra/theme/colour.h"
#include "umbra/theme/contexts.h"
#include "umbra/theme/feed.h"
#include "umbra/theme/layout.h"
#include "umbra/theme/resolver.h"
#include "umbra/theme/svg_icon.h"
#include "umbra/theme/theme_files.h"
#include "umbra/theme/theme_fonts.h"
#include "umbra/theme/token_value.h"
#include "umbra/theme/video_filter.h"

namespace umbra::theme {
namespace {

constexpr double kNumberScale = 1e9;

base::JsonValue Null() { return base::JsonValue{.value = nullptr}; }

base::JsonValue Text(std::string_view text) {
  return base::JsonValue{.value = std::string(text)};
}

base::JsonValue Flag(bool flag) { return base::JsonValue{.value = flag}; }

base::JsonValue Number(double number) {
  std::array<char, 40> buffer{};
  const double scaled = number * kNumberScale;
  const double rounded = std::isfinite(scaled)
                             ? (std::round(scaled) / kNumberScale) + 0.0
                             : number;
  const auto encoded =
      std::to_chars(buffer.data(), std::to_address(buffer.end()), rounded);
  const std::string_view literal(buffer.data(), encoded.ptr);
  return base::JsonValue{
      .value =
          base::JsonNumber::FromLiteral(literal).value_or(base::JsonNumber())};
}

base::JsonValue Integer(int64_t number) {
  return base::JsonValue{
      .value = base::JsonNumber::FromLiteral(std::to_string(number))
                   .value_or(base::JsonNumber())};
}

class ObjectBuilder {
 public:
  ObjectBuilder& Add(std::string_view key, base::JsonValue value) {
    members_.push_back(
        base::JsonMember{.key = std::string(key), .value = std::move(value)});
    return *this;
  }

  base::JsonValue Build() {
    return base::JsonValue{.value = std::move(members_)};
  }

 private:
  base::JsonValue::Object members_;
};

base::JsonValue Array(base::JsonValue::Array items) {
  return base::JsonValue{.value = std::move(items)};
}

std::string Serialise(const base::JsonValue& value) {
  absl::StatusOr<std::string> text = base::SerializeCanonicalJson(value);
  return text.ok() ? *std::move(text) : std::string("{}");
}

base::JsonValue ColourValue(const Rgba& colour, Palette palette) {
  return ObjectBuilder()
      .Add("space", Text(PaletteIdentifier(palette)))
      .Add("red", Number(colour.red))
      .Add("green", Number(colour.green))
      .Add("blue", Number(colour.blue))
      .Add("alpha", Number(colour.alpha))
      .Build();
}

base::JsonValue ShadowValue(const ResolvedToken& token, Palette palette) {
  std::vector<const base::JsonValue*> layers;
  if (const base::JsonValue::Array* array = AsArray(&token.value)) {
    for (const base::JsonValue& layer : *array) {
      layers.push_back(&layer);
    }
  } else {
    layers.push_back(&token.value);
  }
  base::JsonValue::Array items;
  for (size_t index = 0; index < layers.size(); ++index) {
    const base::JsonValue::Object* layer = AsObject(layers[index]);
    if (layer == nullptr || index >= token.colours.size()) {
      continue;
    }
    items.push_back(
        ObjectBuilder()
            .Add("color", ColourValue(token.colours[index], palette))
            .Add("offsetX", Number(PixelsOf(Member(*layer, "offsetX"))))
            .Add("offsetY", Number(PixelsOf(Member(*layer, "offsetY"))))
            .Add("blur", Number(PixelsOf(Member(*layer, "blur"))))
            .Add("spread", Number(PixelsOf(Member(*layer, "spread"))))
            .Add("inset", Flag(AsBool(Member(*layer, "inset")).value_or(false)))
            .Build());
  }
  return Array(std::move(items));
}

base::JsonValue NumberList(const base::JsonValue& value) {
  base::JsonValue::Array items;
  if (const base::JsonValue::Array* array = AsArray(&value)) {
    for (const base::JsonValue& item : *array) {
      items.push_back(Number(AsNumber(&item).value_or(0)));
    }
  }
  return Array(std::move(items));
}

base::JsonValue FamilyList(const base::JsonValue& value) {
  base::JsonValue::Array items;
  if (const std::string* single = AsString(&value)) {
    items.push_back(Text(*single));
  } else if (const base::JsonValue::Array* array = AsArray(&value)) {
    for (const base::JsonValue& item : *array) {
      if (const std::string* name = AsString(&item)) {
        items.push_back(Text(*name));
      }
    }
  }
  return Array(std::move(items));
}

base::JsonValue TokenValue(const ResolvedToken& token, Palette palette) {
  const std::string& type = token.type;
  if (type == "color") {
    return token.colours.empty() ? Null()
                                 : ColourValue(token.colours.front(), palette);
  }
  if (type == "dimension") {
    return Number(PixelsOf(&token.value));
  }
  if (type == "duration") {
    return Number(MillisecondsOf(&token.value));
  }
  if (type == "number" || type == "fontWeight") {
    return Number(AsNumber(&token.value).value_or(0));
  }
  if (type == "fontFamily") {
    return FamilyList(token.value);
  }
  if (type == "cubicBezier") {
    return NumberList(token.value);
  }
  if (type == "shadow") {
    return ShadowValue(token, palette);
  }
  return Null();
}

base::JsonValue TokensBody(const ResolvedTheme& theme) {
  base::JsonValue::Object tokens;
  for (const auto& [name, token] : theme.tokens) {
    tokens.push_back(base::JsonMember{
        .key = name,
        .value = ObjectBuilder()
                     .Add("type", Text(token.type))
                     .Add("value", TokenValue(token, theme.palette))
                     .Build()});
  }
  return ObjectBuilder()
      .Add("palette", Text(PaletteIdentifier(theme.palette)))
      .Add("tokens", base::JsonValue{.value = std::move(tokens)})
      .Build();
}

bool IsShape(std::string_view element) {
  return element == "path" || element == "rect" || element == "circle" ||
         element == "ellipse" || element == "line" || element == "polyline" ||
         element == "polygon";
}

bool IsGeometryName(std::string_view name) {
  static constexpr std::array<std::string_view, 15> kNames = {
      "d",  "x", "y",  "width", "height", "rx", "ry",    "cx",
      "cy", "r", "x1", "y1",    "x2",     "y2", "points"};
  return std::ranges::find(kNames, name) != kNames.end();
}

base::JsonValue Command(const SvgCommand& command) {
  base::JsonValue::Array items;
  switch (command.op) {
    case SvgOp::kMove:
      items.push_back(Text("M"));
      break;
    case SvgOp::kLine:
      items.push_back(Text("L"));
      break;
    case SvgOp::kCubic:
      items.push_back(Text("C"));
      items.push_back(Number(command.control1.x));
      items.push_back(Number(command.control1.y));
      items.push_back(Number(command.control2.x));
      items.push_back(Number(command.control2.y));
      break;
    case SvgOp::kClose:
      items.push_back(Text("Z"));
      return Array(std::move(items));
  }
  items.push_back(Number(command.end.x));
  items.push_back(Number(command.end.y));
  return Array(std::move(items));
}

base::JsonValue IconNode(const SvgNode& node) {
  base::JsonValue::Object attributes;
  const bool shape = IsShape(node.element);
  for (const auto& [name, value] : node.attributes) {
    if (shape && IsGeometryName(name)) {
      continue;
    }
    attributes.push_back(base::JsonMember{.key = name, .value = Text(value)});
  }
  base::JsonValue::Array commands;
  for (const SvgCommand& command : node.commands) {
    commands.push_back(Command(command));
  }
  return ObjectBuilder()
      .Add("element", Text(node.element))
      .Add("parent", node.parent.has_value()
                         ? Integer(static_cast<int64_t>(*node.parent))
                         : Null())
      .Add("attributes", base::JsonValue{.value = std::move(attributes)})
      .Add("commands", Array(std::move(commands)))
      .Build();
}

base::JsonValue TextArray(std::span<const std::string> texts) {
  base::JsonValue::Array values;
  for (const std::string& text : texts) {
    values.push_back(Text(text));
  }
  return base::JsonValue{.value = std::move(values)};
}

base::JsonValue NumberArray(std::span<const double> numbers) {
  base::JsonValue::Array items;
  for (const double number : numbers) {
    items.push_back(Number(number));
  }
  return Array(std::move(items));
}

base::JsonValue Drawings(const std::map<std::string, SvgIcon>* drawings) {
  base::JsonValue::Object members;
  if (drawings != nullptr) {
    for (const auto& [name, drawing] : *drawings) {
      base::JsonValue::Array nodes;
      for (const SvgNode& node : drawing.nodes) {
        nodes.push_back(IconNode(node));
      }
      members.push_back(base::JsonMember{
          .key = name,
          .value = ObjectBuilder()
                       .Add("view_box", NumberArray(drawing.view_box))
                       .Add("nodes", Array(std::move(nodes)))
                       .Build()});
    }
  }
  return base::JsonValue{.value = std::move(members)};
}

base::JsonValue IconsBody(const ResolvedTheme& theme) {
  return ObjectBuilder()
      .Add("icons", Drawings(theme.icons.get()))
      .Add("decorations", Drawings(theme.decorations.get()))
      .Build();
}

base::JsonValue EasingValue(const ResolvedEasing& easing) {
  switch (easing.kind) {
    case EasingKind::kCurve:
      return ObjectBuilder()
          .Add("kind", Text("curve"))
          .Add("curve", NumberArray(easing.curve))
          .Build();
    case EasingKind::kSamples:
      return ObjectBuilder()
          .Add("kind", Text("samples"))
          .Add("samples", NumberArray(easing.samples))
          .Build();
    case EasingKind::kLinear:
      break;
  }
  return ObjectBuilder().Add("kind", Text("linear")).Build();
}

base::JsonValue KeyframeValue(const ResolvedKeyframe& keyframe,
                              AnimationProperty property, Palette palette) {
  if (IsColourProperty(property)) {
    return ColourValue(keyframe.colour, palette);
  }
  switch (property) {
    case AnimationProperty::kPath:
    case AnimationProperty::kClip:
      return Text(keyframe.source);
    case AnimationProperty::kTranslate:
    case AnimationProperty::kScale:
    case AnimationProperty::kTrim:
      return NumberArray(keyframe.numbers);
    default:
      return Number(keyframe.numbers[0]);
  }
}

base::JsonValue TrackValue(const ResolvedTrack& track, Palette palette) {
  base::JsonValue::Array keyframes;
  for (const ResolvedKeyframe& keyframe : track.keyframes) {
    keyframes.push_back(
        ObjectBuilder()
            .Add("offset", Number(keyframe.offset))
            .Add("value", KeyframeValue(keyframe, track.property, palette))
            .Add("easing", EasingValue(keyframe.easing))
            .Build());
  }
  return ObjectBuilder()
      .Add("target", Text(track.target))
      .Add("property", Text(PropertyName(track.property)))
      .Add("origin", NumberArray(track.origin))
      .Add("stop", Integer(track.stop))
      .Add("stagger_ms", Integer(track.stagger_ms))
      .Add("keyframes", Array(std::move(keyframes)))
      .Build();
}

base::JsonValue AnimationsBody(const ResolvedTheme& theme) {
  base::JsonValue::Object animations;
  for (const auto& [slot, animation] : theme.animations) {
    base::JsonValue::Array tracks;
    for (const ResolvedTrack& track : animation.tracks) {
      tracks.push_back(TrackValue(track, theme.palette));
    }
    animations.push_back(base::JsonMember{
        .key = slot,
        .value = ObjectBuilder()
                     .Add("loop", Flag(animation.is_loop))
                     .Add("alternate", Flag(animation.alternate))
                     .Add("duration_ms", Integer(animation.duration_ms))
                     .Add("delay_ms", Integer(animation.delay_ms))
                     .Add("tracks", Array(std::move(tracks)))
                     .Build()});
  }
  return ObjectBuilder()
      .Add("palette", Text(PaletteIdentifier(theme.palette)))
      .Add("animations", base::JsonValue{.value = std::move(animations)})
      .Add("slots", TextArray(theme.animated_slots))
      .Add("reduced_slots", TextArray(theme.reduced_animation_slots))
      .Build();
}

base::JsonValue ParameterObject(
    const std::map<std::string, double>& parameters) {
  base::JsonValue::Object members;
  for (const auto& [name, value] : parameters) {
    members.push_back(base::JsonMember{.key = name, .value = Number(value)});
  }
  return base::JsonValue{.value = std::move(members)};
}

base::JsonValue OperationValue(const ResolvedFilterOperation& operation,
                               Palette palette) {
  ObjectBuilder builder;
  builder.Add("op", Text(operation.op));
  for (const auto& [name, value] : operation.parameters) {
    builder.Add(name, Number(value));
  }
  for (const auto& [name, colour] : operation.colours) {
    builder.Add(name, ColourValue(colour, palette));
  }
  return builder.Build();
}

base::JsonValue StackValue(const ResolvedFilterStack& stack, Palette palette) {
  base::JsonValue::Array operations;
  for (const ResolvedFilterOperation& operation : stack.operations) {
    operations.push_back(OperationValue(operation, palette));
  }
  ObjectBuilder builder;
  if (!stack.effect.empty()) {
    builder.Add("effect",
                ObjectBuilder()
                    .Add("name", Text(stack.effect))
                    .Add("parameters", ParameterObject(stack.effect_parameters))
                    .Build());
  }
  builder.Add("operations", Array(std::move(operations)));
  return builder.Build();
}

std::string_view SurfaceKindName(SurfaceKind kind) {
  switch (kind) {
    case SurfaceKind::kSolid:
      return "solid";
    case SurfaceKind::kScrim:
      return "scrim";
    case SurfaceKind::kGlass:
      return "glass";
    case SurfaceKind::kNone:
      break;
  }
  return "none";
}

base::JsonValue SurfaceValue(const ResolvedSurface& surface, Palette palette) {
  ObjectBuilder builder;
  builder.Add("kind", Text(SurfaceKindName(surface.kind)));
  if (surface.colour) {
    builder.Add("color", ColourValue(*surface.colour, palette));
  }
  if (surface.tint) {
    builder.Add("tint", ColourValue(*surface.tint, palette));
  }
  if (surface.fallback) {
    builder.Add("fallback", ColourValue(*surface.fallback, palette));
  }
  if (!surface.filter.empty()) {
    builder.Add("filter", Text(surface.filter));
  }
  if (!surface.decoration.empty()) {
    builder.Add("decoration", Text(surface.decoration));
  }
  return builder.Build();
}

base::JsonValue SurfacesBody(const ResolvedTheme& theme) {
  base::JsonValue::Object surfaces;
  for (const auto& [name, surface] : theme.surfaces) {
    surfaces.push_back(base::JsonMember{
        .key = name, .value = SurfaceValue(surface, theme.palette)});
  }
  base::JsonValue::Object filters;
  for (const auto& [name, stack] : theme.filters) {
    filters.push_back(base::JsonMember{
        .key = name, .value = StackValue(stack, theme.palette)});
  }
  return ObjectBuilder()
      .Add("palette", Text(PaletteIdentifier(theme.palette)))
      .Add("surfaces", base::JsonValue{.value = std::move(surfaces)})
      .Add("filters", base::JsonValue{.value = std::move(filters)})
      .Build();
}

ThemeColours SrgbColoursOf(const ResolvedTheme& theme) {
  ThemeColours colours;
  for (const auto& [name, token] : theme.tokens) {
    if (token.type == "color" && !token.colours.empty()) {
      colours.emplace(name, token.colours.front());
    }
  }
  return colours;
}

ThemeAmbientFilters AmbientFiltersOf(const ResolvedTheme& theme) {
  ThemeAmbientFilters filters;
  for (const auto& [name, resolved] : theme.filters) {
    const PortFilterStack stack = ToVideoFilterStack(resolved, Palette::kSrgb);
    if (!stack.blur_radius_px.has_value()) {
      filters.emplace(name, stack.filter);
    }
  }
  return filters;
}

class ResolverFeed final : public ThemeFeed {
 public:
  ResolverFeed(std::unique_ptr<ThemeResolver> resolver, Selection selection,
               std::string fonts)
      : resolver_(std::move(resolver)),
        selection_(std::move(selection)),
        defaults_(selection_.contexts),
        layouts_(resolver_->Layouts()),
        fonts_(std::move(fonts)) {}

  bool Select(Palette palette, const Contexts& contexts,
              std::vector<Diagnostic>& diagnostics) override {
    Selection next = selection_;
    next.palette = palette;
    next.contexts = contexts;
    const std::vector<std::string>& schemes = resolver_->Schemes();
    if (!schemes.empty() &&
        std::ranges::find(schemes, contexts.scheme) == schemes.end()) {
      next.contexts.scheme = schemes.front();
    }
    std::shared_ptr<const ResolvedTheme> standard;
    if (next.palette != Palette::kSrgb) {
      Selection reference = next;
      reference.palette = Palette::kSrgb;
      std::vector<Diagnostic> refused;
      standard = resolver_->Resolve(reference, refused);
      if (standard == nullptr) {
        diagnostics.insert(diagnostics.end(), refused.begin(), refused.end());
        return false;
      }
    }
    if (!resolver_->Select(next, diagnostics)) {
      return false;
    }
    selection_ = std::move(next);
    const std::shared_ptr<const ResolvedTheme> current = resolver_->Current();
    bodies_ = ProjectTheme(*current);
    bodies_.at(static_cast<size_t>(ThemeSection::kFonts)) = fonts_;
    AddMediaValues(current->contexts.scheme);
    settings_ = ProjectThemeSettings(*current);
    const ResolvedTheme& srgb = standard == nullptr ? *current : *standard;
    colours_ = SrgbColoursOf(srgb);
    filters_ = AmbientFiltersOf(srgb);
    return true;
  }

  [[nodiscard]] std::shared_ptr<const ThemeLayout> SelectLayout(
      std::string_view layout_class, std::string_view requested,
      std::vector<Diagnostic>& diagnostics) override {
    if (!layouts_.Select(layout_class, requested, diagnostics)) {
      return nullptr;
    }
    return layouts_.Current();
  }

  [[nodiscard]] const Contexts& DefaultContexts() const override {
    return defaults_;
  }

  [[nodiscard]] const SectionBodies& Bodies() const override { return bodies_; }

  [[nodiscard]] std::string_view Settings() const override { return settings_; }

  [[nodiscard]] const ThemeColours& SrgbColours() const override {
    return colours_;
  }

  [[nodiscard]] const ThemeAmbientFilters& AmbientFilters() const override {
    return filters_;
  }

 private:
  void AddMediaValues(std::string_view shown_scheme) {
    if (shown_scheme == kMediaScheme ||
        std::ranges::find(resolver_->Schemes(), kMediaScheme) ==
            resolver_->Schemes().end()) {
      return;
    }
    Selection media = selection_;
    media.contexts.scheme = kMediaScheme;
    std::vector<Diagnostic> ignored;
    const std::shared_ptr<const ResolvedTheme> theme =
        resolver_->Resolve(media, ignored);
    if (theme == nullptr) {
      return;
    }
    std::string& tokens =
        bodies_.at(static_cast<size_t>(ThemeSection::kTokens));
    tokens = WithMediaValues(std::move(tokens),
                             ProjectSection(*theme, ThemeSection::kTokens),
                             "tokens");
    std::string& surfaces =
        bodies_.at(static_cast<size_t>(ThemeSection::kSurfaces));
    surfaces = WithMediaValues(std::move(surfaces),
                               ProjectSection(*theme, ThemeSection::kSurfaces),
                               "surfaces");
  }

  std::unique_ptr<ThemeResolver> resolver_;
  Selection selection_;
  Contexts defaults_;
  LayoutSelector layouts_;
  std::string fonts_;
  SectionBodies bodies_;
  std::string settings_;
  ThemeColours colours_;
  ThemeAmbientFilters filters_;
};

}

std::string ProjectFonts(const ThemeFonts& fonts) {
  base::JsonValue::Object families;
  for (const ThemeFontFamily& family : fonts.families) {
    base::JsonValue::Array faces;
    for (const ThemeFontFace& face : family.faces) {
      faces.push_back(base::JsonValue{
          .value = base::JsonValue::Object{
              {.key = "weight",
               .value = base::JsonValue{.value =
                                            base::JsonValue::Array{
                                                Integer(face.weight_low),
                                                Integer(face.weight_high)}}},
              {.key = "style",
               .value = Text(face.italic ? "italic" : "normal")},
              {.key = "data", .value = Text(absl::Base64Escape(face.bytes))}}});
    }
    families.push_back(
        {.key = family.key,
         .value = base::JsonValue{
             .value = base::JsonValue::Object{
                 {.key = "family", .value = Text(family.family)},
                 {.key = "faces",
                  .value = base::JsonValue{.value = std::move(faces)}}}}});
  }
  return Serialise(base::JsonValue{
      .value = base::JsonValue::Object{
          {.key = "fonts",
           .value = base::JsonValue{.value = std::move(families)}}}});
}

std::string ProjectThemeSettings(const ResolvedTheme& theme) {
  base::JsonValue::Object members;
  members.reserve(theme.settings.size());
  for (const auto& [key, value] : theme.settings) {
    members.push_back(base::JsonMember{.key = key, .value = value});
  }
  return Serialise(base::JsonValue{.value = std::move(members)});
}

std::string ProjectSection(const ResolvedTheme& theme, ThemeSection section) {
  switch (section) {
    case ThemeSection::kPalette:
      return ProjectPaletteSection(theme.id, theme.palette, theme.contexts,
                                   theme.options);
    case ThemeSection::kTokens:
      return Serialise(TokensBody(theme));
    case ThemeSection::kIcons:
      return Serialise(IconsBody(theme));
    case ThemeSection::kAnimations:
      return Serialise(AnimationsBody(theme));
    case ThemeSection::kSurfaces:
      return Serialise(SurfacesBody(theme));
    case ThemeSection::kFonts:
      return std::string(kNoFonts);
  }
  return "{}";
}

SectionBodies ProjectTheme(const ResolvedTheme& theme) {
  SectionBodies bodies;
  for (const ThemeSection section : kThemeSections) {
    bodies.at(static_cast<size_t>(section)) = ProjectSection(theme, section);
  }
  return bodies;
}

std::unique_ptr<ThemeFeed> MakeThemeFeed(
    std::unique_ptr<ThemeResolver> resolver, Selection selection,
    std::vector<Diagnostic>& diagnostics, const ThemeFonts& fonts) {
  if (resolver == nullptr) {
    return nullptr;
  }
  const Palette palette = selection.palette;
  const Contexts contexts = selection.contexts;
  auto feed = std::make_unique<ResolverFeed>(
      std::move(resolver), std::move(selection), ProjectFonts(fonts));
  if (!feed->Select(palette, contexts, diagnostics)) {
    return nullptr;
  }
  return feed;
}

}
