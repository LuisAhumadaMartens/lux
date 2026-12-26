#ifndef UMBRA_THEME_SECTION_DECODE_H_
#define UMBRA_THEME_SECTION_DECODE_H_

#include <map>
#include <optional>
#include <string>
#include <string_view>

#include "absl/status/statusor.h"
#include "umbra/theme/animation.h"
#include "umbra/theme/resolver.h"
#include "umbra/theme/svg_icon.h"
#include "umbra/theme/video_filter.h"

namespace umbra::theme {

using TokenMap = std::map<std::string, ResolvedToken>;
using IconMap = std::map<std::string, SvgIcon>;

[[nodiscard]] absl::StatusOr<std::string> DecodeThemeId(
    std::string_view palette_body);

[[nodiscard]] absl::StatusOr<TokenMap> DecodeTokensSection(
    std::string_view body);

[[nodiscard]] absl::StatusOr<IconMap> DecodeIconsSection(std::string_view body);

[[nodiscard]] absl::StatusOr<IconMap> DecodeDecorationsSection(
    std::string_view body);

using AnimationMap = std::map<std::string, ResolvedAnimation>;

[[nodiscard]] absl::StatusOr<AnimationMap> DecodeAnimationsSection(
    std::string_view body);

struct DecodedSurface {
  SurfaceKind kind = SurfaceKind::kNone;
  std::optional<Rgba> colour;
  std::optional<Rgba> tint;
  std::optional<Rgba> fallback;
  std::string filter;
};

struct SurfaceSet {
  std::map<std::string, DecodedSurface, std::less<>> surfaces;
  std::map<std::string, ResolvedFilterStack, std::less<>> filters;
};

[[nodiscard]] absl::StatusOr<SurfaceSet> DecodeSurfacesSection(
    std::string_view body);

}

#endif
