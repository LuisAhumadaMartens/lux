#include "umbra/theme/compiled.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "json_access.h"
#include "umbra/base/json.h"
#include "umbra/theme/colour.h"
#include "umbra/theme/contexts.h"
#include "umbra/theme/feed.h"
#include "umbra/theme/layout.h"
#include "umbra/theme/options.h"
#include "umbra/theme/theme_files.h"
#include "umbra/theme/video_filter.h"

namespace umbra::theme {

namespace {

class Reader {
 public:
  explicit Reader(std::span<const std::uint8_t> bytes)
      : rest_(reinterpret_cast<const char*>(bytes.data()), bytes.size()) {}

  [[nodiscard]] bool Ok() const { return ok_; }
  [[nodiscard]] bool Done() const { return rest_.empty(); }

  std::string_view Bytes(size_t count) {
    if (count > rest_.size()) {
      ok_ = false;
      rest_ = {};
      return {};
    }
    const std::string_view taken = rest_.substr(0, count);
    rest_.remove_prefix(count);
    return taken;
  }

  std::uint32_t Number() {
    std::uint32_t value = 0;
    const std::string_view bytes = Bytes(4);
    for (size_t index = bytes.size(); index > 0; --index) {
      value = (value << 8U) | static_cast<std::uint8_t>(bytes[index - 1]);
    }
    return value;
  }

  std::uint32_t Count(size_t smallest_item) {
    const std::uint32_t count = Number();
    if (count > rest_.size() / smallest_item) {
      ok_ = false;
      return 0;
    }
    return count;
  }

  std::string_view Text() { return Bytes(Number()); }

 private:
  std::string_view rest_;
  bool ok_ = true;
};

bool ReadLists(Reader& reader, std::vector<std::vector<std::uint32_t>>& lists,
               const std::vector<size_t>& sizes, std::vector<size_t>& totals,
               size_t max_entries) {
  lists.resize(reader.Count(4));
  totals.reserve(lists.size());
  for (std::vector<std::uint32_t>& list : lists) {
    list.resize(reader.Count(4));
    if (list.size() > max_entries) {
      return false;
    }
    size_t bytes = 0;
    for (std::uint32_t& entry : list) {
      entry = reader.Number();
      if (entry >= sizes.size() ||
          sizes[entry] > kMaxCompiledBodyBytes - bytes) {
        return false;
      }
      bytes += sizes[entry];
    }
    totals.push_back(bytes);
  }
  return true;
}

bool ReadBodies(Reader& reader, CompiledTheme& theme) {
  std::vector<size_t> fragments;
  fragments.reserve(theme.fragments.size());
  for (const std::string_view fragment : theme.fragments) {
    if (fragment.size() > kMaxCompiledBodyBytes) {
      return false;
    }
    fragments.push_back(fragment.size());
  }
  std::vector<size_t> chunks;
  std::vector<size_t> bodies;
  return ReadLists(reader, theme.chunks, fragments, chunks,
                   kMaxCompiledChunkFragments) &&
         ReadLists(reader, theme.bodies, chunks, bodies, kMaxCompiledBodyBytes);
}

bool ReadAxis(Reader& reader, std::vector<std::string_view>& values) {
  const std::uint32_t count = reader.Count(4);
  if (count == 0 || count > kMaxCompiledAxisValues) {
    return false;
  }
  values.reserve(count);
  for (std::uint32_t index = 0; index < count; ++index) {
    values.push_back(reader.Text());
  }
  return true;
}

bool ReadSettings(Reader& reader, size_t combinations,
                  std::vector<std::string_view>& settings) {
  if (reader.Count(4) != combinations) {
    return false;
  }
  settings.reserve(combinations);
  for (size_t index = 0; index < combinations; ++index) {
    settings.push_back(reader.Text());
  }
  return true;
}

size_t CombinationIndex(const CompiledTheme& theme,
                        const std::map<std::string, std::string>& chosen) {
  size_t index = 0;
  for (const auto& [name, option] : theme.options) {
    const auto value = chosen.find(name);
    const std::string& wanted =
        value == chosen.end() ? option.default_value : value->second;
    const auto found = std::ranges::find(option.values, wanted);
    index = (index * option.values.size()) +
            static_cast<size_t>(found - option.values.begin());
  }
  return index;
}

bool ReadOption(Reader& reader, OptionDeclarations& options,
                size_t& combinations) {
  const std::string name(reader.Text());
  DeclaredOption option;
  const std::uint32_t count = reader.Count(4);
  for (std::uint32_t index = 0; index < count; ++index) {
    option.values.emplace_back(reader.Text());
  }
  const std::uint32_t initial = reader.Number();
  if (!reader.Ok() || initial >= option.values.size() ||
      option.values.size() > kMaxOptionCombinations / combinations ||
      (!options.empty() && options.rbegin()->first >= name)) {
    return false;
  }
  combinations *= option.values.size();
  option.default_value = option.values[initial];
  options.emplace(name, std::move(option));
  return true;
}

constexpr size_t kSmallestLayout = 20;
constexpr size_t kSmallestSlot = 8;
constexpr size_t kSmallestRegion = 12;
constexpr size_t kSmallestRow = 4;
constexpr size_t kSmallestItem = 12;
constexpr size_t kSmallestText = 4;
constexpr size_t kSmallestDefault = 8;

std::vector<std::string> ReadTexts(Reader& reader) {
  std::vector<std::string> texts(reader.Count(kSmallestText));
  for (std::string& text : texts) {
    text = reader.Text();
  }
  return texts;
}

bool ReadItem(Reader& reader, LayoutItem& item) {
  const std::uint32_t kind = reader.Number();
  item.slot = reader.Text();
  const std::uint32_t grow = reader.Number();
  if (kind > static_cast<std::uint32_t>(LayoutItemKind::kSlot) || grow > 1) {
    return false;
  }
  item.kind = static_cast<LayoutItemKind>(kind);
  item.grow = grow == 1;
  return true;
}

bool ReadRegion(Reader& reader, LayoutRegion& region) {
  region.name = reader.Text();
  region.surface = reader.Text();
  region.rows.resize(reader.Count(kSmallestRow));
  for (LayoutRow& row : region.rows) {
    row.items.resize(reader.Count(kSmallestItem));
    for (LayoutItem& item : row.items) {
      if (!ReadItem(reader, item)) {
        return false;
      }
    }
  }
  return true;
}

bool ReadLayout(Reader& reader, ThemeLayout& layout) {
  layout.name = reader.Text();
  layout.classes = ReadTexts(reader);
  layout.slots.resize(reader.Count(kSmallestSlot));
  for (LayoutSlot& slot : layout.slots) {
    slot.name = reader.Text();
    slot.controls = ReadTexts(reader);
  }
  layout.rest = reader.Text();
  layout.regions.resize(reader.Count(kSmallestRegion));
  for (LayoutRegion& region : layout.regions) {
    if (!ReadRegion(reader, region)) {
      return false;
    }
  }
  return true;
}

bool ReadLayoutSet(Reader& reader, LayoutSet& set) {
  set.layouts.resize(reader.Count(kSmallestLayout));
  for (ThemeLayout& layout : set.layouts) {
    if (!ReadLayout(reader, layout)) {
      return false;
    }
  }
  const std::uint32_t defaults = reader.Count(kSmallestDefault);
  for (std::uint32_t index = 0; index < defaults; ++index) {
    const std::string layout_class(reader.Text());
    const std::string_view name = reader.Text();
    if (!set.defaults.empty() && set.defaults.rbegin()->first >= layout_class) {
      return false;
    }
    set.defaults.emplace(layout_class, name);
  }
  return true;
}

constexpr size_t kMaxTokenEntries = 1U << 16U;

ThemeColours ReadColours(std::string_view tokens_body) {
  ThemeColours colours;
  const absl::StatusOr<base::JsonValue> parsed = base::ParseJson(
      tokens_body, {.max_nesting = base::JsonLimits{}.max_nesting,
                    .max_entries = kMaxTokenEntries});
  const base::JsonValue::Object* tokens =
      parsed.ok() ? AsObject(parsed->Find("tokens")) : nullptr;
  if (tokens == nullptr) {
    return colours;
  }
  for (const base::JsonMember& token : *tokens) {
    const std::string* type = AsString(token.value.Find("type"));
    const base::JsonValue* value = token.value.Find("value");
    if (type == nullptr || *type != "color" || value == nullptr) {
      continue;
    }
    const std::optional<double> red = AsNumber(value->Find("red"));
    const std::optional<double> green = AsNumber(value->Find("green"));
    const std::optional<double> blue = AsNumber(value->Find("blue"));
    const std::optional<double> alpha = AsNumber(value->Find("alpha"));
    if (red && green && blue && alpha) {
      colours.emplace(
          token.key,
          Rgba{.red = *red, .green = *green, .blue = *blue, .alpha = *alpha});
    }
  }
  return colours;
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
    const std::optional<double> red = AsNumber(member.value.Find("red"));
    const std::optional<double> green = AsNumber(member.value.Find("green"));
    const std::optional<double> blue = AsNumber(member.value.Find("blue"));
    const std::optional<double> alpha = AsNumber(member.value.Find("alpha"));
    if (red && green && blue && alpha) {
      operation.colours.emplace(
          member.key,
          Rgba{.red = *red, .green = *green, .blue = *blue, .alpha = *alpha});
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

ThemeAmbientFilters ReadAmbientFilters(std::string_view surfaces_body) {
  ThemeAmbientFilters result;
  const absl::StatusOr<base::JsonValue> parsed = base::ParseJson(
      surfaces_body, {.max_nesting = base::JsonLimits{}.max_nesting,
                      .max_entries = kMaxTokenEntries});
  const base::JsonValue::Object* filters =
      parsed.ok() ? AsObject(parsed->Find("filters")) : nullptr;
  if (filters == nullptr) {
    return result;
  }
  for (const base::JsonMember& filter : *filters) {
    const base::JsonValue::Array* operations =
        AsArray(filter.value.Find("operations"));
    if (operations == nullptr) {
      continue;
    }
    ResolvedFilterStack stack;
    for (const base::JsonValue& entry : *operations) {
      if (const base::JsonValue::Object* members = AsObject(&entry)) {
        stack.operations.push_back(ReadFilterOperation(*members));
      }
    }
    ReadFilterEffect(filter.value.Find("effect"), stack);
    const PortFilterStack port = ToVideoFilterStack(stack);
    if (!port.blur_radius_px.has_value()) {
      result.emplace(filter.key, port.filter);
    }
  }
  return result;
}

class CompiledFeed final : public ThemeFeed {
 public:
  CompiledFeed(CompiledTheme theme, std::map<std::string, std::string> chosen)
      : theme_(std::move(theme)),
        chosen_(std::move(chosen)),
        layouts_(std::move(theme_.layouts)) {
    bodies_.at(static_cast<size_t>(ThemeSection::kFonts)) = theme_.fonts;
  }

  bool Select(Palette palette, const Contexts& contexts,
              std::vector<Diagnostic>& diagnostics) override {
    const std::optional<size_t> index =
        CompiledVariantIndex(theme_, chosen_, palette, contexts);
    if (!index.has_value()) {
      Report(diagnostics, Severity::kError, "theme.context.density", "density",
             "", contexts.density + " is not a density of the compiled theme");
      return false;
    }
    Contexts shown = contexts;
    if (std::ranges::find(theme_.schemes, contexts.scheme) ==
        theme_.schemes.end()) {
      shown.scheme = theme_.schemes.front();
    }
    bodies_.at(static_cast<size_t>(ThemeSection::kPalette)) =
        ProjectPaletteSection(theme_.id, palette, shown, Chosen());
    const auto& variant = theme_.variants.at(*index);
    for (size_t stored = 0; stored < kCompiledSectionCount; ++stored) {
      std::string& body = bodies_.at(stored + 1);
      body = Assemble(variant.at(stored));
    }
    AddMediaValues(palette, shown);
    const std::optional<size_t> srgb =
        CompiledVariantIndex(theme_, chosen_, Palette::kSrgb, contexts);
    colours_ = srgb.has_value()
                   ? ReadColours(Assemble(theme_.variants.at(*srgb).at(
                         static_cast<size_t>(ThemeSection::kTokens) - 1)))
                   : ThemeColours{};
    filters_ = srgb.has_value()
                   ? ReadAmbientFilters(Assemble(theme_.variants.at(*srgb).at(
                         static_cast<size_t>(ThemeSection::kSurfaces) - 1)))
                   : ThemeAmbientFilters{};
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

  [[nodiscard]] std::string_view Settings() const override {
    return theme_.settings.at(CombinationIndex(theme_, chosen_));
  }

  [[nodiscard]] const ThemeColours& SrgbColours() const override {
    return colours_;
  }

  [[nodiscard]] const ThemeAmbientFilters& AmbientFilters() const override {
    return filters_;
  }

 private:
  void AddMediaValues(Palette palette, const Contexts& shown) {
    if (shown.scheme == kMediaScheme ||
        std::ranges::find(theme_.schemes, kMediaScheme) ==
            theme_.schemes.end()) {
      return;
    }
    Contexts media = shown;
    media.scheme = kMediaScheme;
    const std::optional<size_t> index =
        CompiledVariantIndex(theme_, chosen_, palette, media);
    if (!index.has_value()) {
      return;
    }
    const auto& variant = theme_.variants.at(*index);
    constexpr auto kTokens = static_cast<size_t>(ThemeSection::kTokens);
    constexpr auto kSurfaces = static_cast<size_t>(ThemeSection::kSurfaces);
    bodies_.at(kTokens) =
        WithMediaValues(std::move(bodies_.at(kTokens)),
                        Assemble(variant.at(kTokens - 1)), "tokens");
    bodies_.at(kSurfaces) =
        WithMediaValues(std::move(bodies_.at(kSurfaces)),
                        Assemble(variant.at(kSurfaces - 1)), "surfaces");
  }

  [[nodiscard]] std::string Assemble(std::uint32_t body) const {
    std::string text;
    for (const std::uint32_t chunk : theme_.bodies.at(body)) {
      for (const std::uint32_t fragment : theme_.chunks.at(chunk)) {
        text.append(theme_.fragments.at(fragment));
      }
    }
    return text;
  }

  [[nodiscard]] std::map<std::string, std::string> Chosen() const {
    std::map<std::string, std::string> all;
    for (const auto& [name, option] : theme_.options) {
      const auto value = chosen_.find(name);
      all.emplace(
          name, value == chosen_.end() ? option.default_value : value->second);
    }
    return all;
  }

  CompiledTheme theme_;
  std::map<std::string, std::string> chosen_;
  LayoutSelector layouts_;
  Contexts defaults_;
  SectionBodies bodies_;
  ThemeColours colours_;
  ThemeAmbientFilters filters_;
};

}

std::optional<CompiledTheme> ReadCompiledTheme(
    std::span<const std::uint8_t> bytes) {
  Reader reader(bytes);
  if (reader.Bytes(kCompiledMagic.size()) != kCompiledMagic ||
      reader.Number() != kCompiledFormat ||
      reader.Number() != static_cast<std::uint32_t>(kProjectionSchema) ||
      reader.Number() != kResolvedSectionCount) {
    return std::nullopt;
  }
  CompiledTheme theme;
  theme.id = reader.Text();
  size_t combinations = 1;
  const std::uint32_t options = reader.Count(4);
  for (std::uint32_t index = 0; index < options; ++index) {
    if (!ReadOption(reader, theme.options, combinations)) {
      return std::nullopt;
    }
  }
  if (!ReadAxis(reader, theme.schemes) || !ReadAxis(reader, theme.densities) ||
      !ReadSettings(reader, combinations, theme.settings) ||
      !ReadLayoutSet(reader, theme.layouts)) {
    return std::nullopt;
  }
  const std::uint32_t fragments = reader.Count(4);
  theme.fragments.reserve(fragments);
  for (std::uint32_t index = 0; index < fragments; ++index) {
    theme.fragments.push_back(reader.Text());
  }
  if (!ReadBodies(reader, theme)) {
    return std::nullopt;
  }
  const std::uint32_t variants = reader.Count(4 * kCompiledSectionCount);
  if (variants != CompiledVariantCount(combinations, theme.schemes.size(),
                                       theme.densities.size())) {
    return std::nullopt;
  }
  theme.variants.resize(variants);
  for (auto& variant : theme.variants) {
    for (std::uint32_t& body : variant) {
      body = reader.Number();
      if (body >= theme.bodies.size()) {
        return std::nullopt;
      }
    }
  }
  if (!reader.Done()) {
    theme.fonts = reader.Text();
    if (theme.fonts.empty() || theme.fonts.size() > kMaxCompiledBodyBytes) {
      return std::nullopt;
    }
  }
  if (!reader.Ok() || !reader.Done()) {
    return std::nullopt;
  }
  return theme;
}

size_t CompiledVariantCount(size_t combinations, size_t schemes,
                            size_t densities) {
  constexpr size_t kBinaryAxes = 8;
  return combinations * kPalettes.size() * schemes * densities * kBinaryAxes;
}

std::optional<size_t> CompiledVariantIndex(
    const CompiledTheme& theme,
    const std::map<std::string, std::string>& chosen, Palette palette,
    const Contexts& contexts) {
  const auto density = std::ranges::find(theme.densities, contexts.density);
  if (density == theme.densities.end()) {
    return std::nullopt;
  }
  auto scheme = std::ranges::find(theme.schemes, contexts.scheme);
  if (scheme == theme.schemes.end()) {
    scheme = theme.schemes.begin();
  }
  size_t index = CombinationIndex(theme, chosen);
  const auto digit = [&index](size_t base, size_t value) {
    index = (index * base) + value;
  };
  digit(kPalettes.size(),
        static_cast<size_t>(std::ranges::find(kPalettes, palette) -
                            kPalettes.begin()));
  digit(theme.schemes.size(),
        static_cast<size_t>(scheme - theme.schemes.begin()));
  digit(2, contexts.high_contrast ? 1 : 0);
  digit(theme.densities.size(),
        static_cast<size_t>(density - theme.densities.begin()));
  digit(2, contexts.reduced_motion ? 1 : 0);
  digit(2, contexts.hdr ? 1 : 0);
  return index;
}

std::unique_ptr<ThemeFeed> OpenCompiledTheme(
    CompiledTheme theme, std::span<const std::string> entries, Palette palette,
    std::vector<Diagnostic>& diagnostics) {
  std::map<std::string, std::string> chosen;
  if (!ChooseOptions(theme.options, entries, chosen, diagnostics)) {
    return nullptr;
  }
  auto feed =
      std::make_unique<CompiledFeed>(std::move(theme), std::move(chosen));
  if (!feed->Select(palette, feed->DefaultContexts(), diagnostics)) {
    return nullptr;
  }
  return feed;
}

}
