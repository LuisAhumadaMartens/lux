#ifndef UMBRA_THEME_FEED_H_
#define UMBRA_THEME_FEED_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "penumbra/interface/port_types.h"
#include "umbra/theme/colour.h"
#include "umbra/theme/contexts.h"
#include "umbra/theme/layout.h"
#include "umbra/theme/theme_files.h"

namespace umbra::theme {

inline constexpr int kProjectionSchema = 1;

enum class ThemeSection : std::uint8_t {
  kPalette,
  kTokens,
  kIcons,
  kAnimations,
  kSurfaces,
  kFonts
};

inline constexpr size_t kThemeSectionCount = 6;
inline constexpr size_t kResolvedSectionCount = 5;
inline constexpr std::string_view kNoFonts = R"({"fonts":{}})";

inline constexpr std::array<ThemeSection, kThemeSectionCount> kThemeSections = {
    ThemeSection::kPalette,    ThemeSection::kTokens,   ThemeSection::kIcons,
    ThemeSection::kAnimations, ThemeSection::kSurfaces, ThemeSection::kFonts};

using SectionBodies = std::array<std::string, kThemeSectionCount>;
using ThemeColours = std::map<std::string, Rgba, std::less<>>;
using ThemeAmbientFilters =
    std::map<std::string, penumbra::VideoFilterStack, std::less<>>;

[[nodiscard]] std::string_view ThemeSectionName(ThemeSection section);

[[nodiscard]] std::string_view PaletteIdentifier(Palette palette);

[[nodiscard]] std::string ProjectPaletteSection(
    std::string_view theme, Palette palette, const Contexts& contexts,
    const std::map<std::string, std::string>& options);

[[nodiscard]] std::string WithMediaValues(std::string body,
                                          std::string_view media_body,
                                          std::string_view member);

[[nodiscard]] inline std::string WrapSection(std::uint64_t version,
                                             std::string_view body) {
  std::string text = "{\"version\":" + std::to_string(version) +
                     ",\"schema\":" + std::to_string(kProjectionSchema);
  if (body.size() > 2) {
    text.push_back(',');
    text.append(body.substr(1));
  } else {
    text.push_back('}');
  }
  return text;
}

class ThemeFeed {
 public:
  ThemeFeed() = default;
  ThemeFeed(const ThemeFeed&) = delete;
  ThemeFeed& operator=(const ThemeFeed&) = delete;
  virtual ~ThemeFeed() = default;

  virtual bool Select(Palette palette, const Contexts& contexts,
                      std::vector<Diagnostic>& diagnostics) = 0;

  [[nodiscard]] virtual std::shared_ptr<const ThemeLayout> SelectLayout(
      std::string_view layout_class, std::string_view requested,
      std::vector<Diagnostic>& diagnostics) = 0;

  [[nodiscard]] virtual const Contexts& DefaultContexts() const = 0;

  [[nodiscard]] virtual const SectionBodies& Bodies() const = 0;

  [[nodiscard]] virtual std::string_view Settings() const = 0;

  [[nodiscard]] virtual const ThemeColours& SrgbColours() const = 0;

  [[nodiscard]] virtual const ThemeAmbientFilters& AmbientFilters() const = 0;
};

}

#endif
