#include "umbra/theme/feed.h"

#include <cstddef>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include "absl/status/statusor.h"
#include "umbra/base/json.h"
#include "umbra/theme/colour.h"
#include "umbra/theme/contexts.h"

namespace umbra::theme {
namespace {

base::JsonMember Text(std::string_view key, std::string_view text) {
  return base::JsonMember{.key = std::string(key),
                          .value = base::JsonValue{.value = std::string(text)}};
}

base::JsonMember Object(std::string_view key, base::JsonValue::Object members) {
  return base::JsonMember{
      .key = std::string(key),
      .value = base::JsonValue{.value = std::move(members)}};
}

constexpr std::size_t kMaxSectionEntries = 1U << 16U;

absl::StatusOr<base::JsonValue> ParseSection(std::string_view body) {
  return base::ParseJson(body, {.max_nesting = base::JsonLimits{}.max_nesting,
                                .max_entries = kMaxSectionEntries});
}

bool Same(const base::JsonValue& first, const base::JsonValue& second) {
  const absl::StatusOr<std::string> left = base::SerializeCanonicalJson(first);
  const absl::StatusOr<std::string> right =
      base::SerializeCanonicalJson(second);
  return left.ok() && right.ok() && *left == *right;
}

}

std::string WithMediaValues(std::string body, std::string_view media_body,
                            std::string_view member) {
  absl::StatusOr<base::JsonValue> shown = ParseSection(body);
  const absl::StatusOr<base::JsonValue> media = ParseSection(media_body);
  if (!shown.ok() || !media.ok()) {
    return body;
  }
  auto* root = std::get_if<base::JsonValue::Object>(&shown->value);
  const base::JsonValue* values = shown->Find(member);
  const base::JsonValue* media_values = media->Find(member);
  if (root == nullptr || values == nullptr || media_values == nullptr) {
    return body;
  }
  const auto* entries =
      std::get_if<base::JsonValue::Object>(&media_values->value);
  if (entries == nullptr) {
    return body;
  }
  base::JsonValue::Object changed;
  for (const base::JsonMember& entry : *entries) {
    const base::JsonValue* current = values->Find(entry.key);
    if (current == nullptr || !Same(*current, entry.value)) {
      changed.push_back(entry);
    }
  }
  if (changed.empty()) {
    return body;
  }
  root->push_back(Object("media", std::move(changed)));
  absl::StatusOr<std::string> text = base::SerializeCanonicalJson(*shown);
  return text.ok() ? *std::move(text) : std::move(body);
}

std::string ProjectPaletteSection(
    std::string_view theme, Palette palette, const Contexts& contexts,
    const std::map<std::string, std::string>& options) {
  base::JsonValue::Object chosen;
  for (const auto& [name, value] : options) {
    chosen.push_back(Text(name, value));
  }
  base::JsonValue::Object drawn{
      Text("scheme", contexts.scheme),
      Text("contrast", contexts.high_contrast ? "high" : "normal"),
      Text("density", contexts.density),
      Text("motion", contexts.reduced_motion ? "reduced" : "full"),
      Text("dynamic_range", contexts.hdr ? "hdr" : "sdr")};
  const base::JsonValue body{.value = base::JsonValue::Object{
                                 Text("palette", PaletteIdentifier(palette)),
                                 Text("theme", theme),
                                 Object("contexts", std::move(drawn)),
                                 Object("options", std::move(chosen))}};
  absl::StatusOr<std::string> text = base::SerializeCanonicalJson(body);
  return text.ok() ? *std::move(text) : std::string("{}");
}

std::string_view ThemeSectionName(ThemeSection section) {
  switch (section) {
    case ThemeSection::kPalette:
      return "theme_palette";
    case ThemeSection::kTokens:
      return "theme_tokens";
    case ThemeSection::kIcons:
      return "theme_icons";
    case ThemeSection::kAnimations:
      return "theme_animations";
    case ThemeSection::kSurfaces:
      return "theme_surfaces";
    case ThemeSection::kFonts:
      return "theme_fonts";
  }
  return {};
}

std::string_view PaletteIdentifier(Palette palette) {
  switch (palette) {
    case Palette::kDisplayP3:
      return "display-p3";
    case Palette::kRec2020:
      return "rec2020";
    case Palette::kSrgb:
      break;
  }
  return "srgb";
}

}
