#include "umbra/text/caption_preferences.h"

#include <cstdint>
#include <optional>
#include <string>

#include "penumbra/interface/port_types.h"
#include "umbra/settings/setting_types.h"
#include "umbra/settings/settings_keys.h"
#include "umbra/settings/store.h"

namespace umbra::text {
namespace {

template <typename T, typename U, typename Convert>
std::optional<U> Resolve(const settings::Snapshot& snapshot,
                         settings::Key<T> key, const std::optional<U>& platform,
                         bool use_platform, Convert convert) {
  if (snapshot.IsExplicitlySet(key)) {
    return convert(snapshot.Get(key));
  }
  return use_platform ? platform : std::nullopt;
}

std::uint8_t HexByte(char high, char low) {
  const auto digit = [](char c) {
    if (c >= '0' && c <= '9') {
      return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
      return c - 'a' + 10;
    }
    return c - 'A' + 10;
  };
  return static_cast<std::uint8_t>((digit(high) * 16) + digit(low));
}

penumbra::CaptionColor Color(const std::string& value) {
  return {.red = HexByte(value[1], value[2]),
          .green = HexByte(value[3], value[4]),
          .blue = HexByte(value[5], value[6])};
}

penumbra::CaptionFontFamily FontFamily(settings::TextFontFamily value) {
  switch (value) {
    case settings::TextFontFamily::kDefault:
      return penumbra::CaptionFontFamily::kDefault;
    case settings::TextFontFamily::kMonospaceSerif:
      return penumbra::CaptionFontFamily::kMonospaceSerif;
    case settings::TextFontFamily::kProportionalSerif:
      return penumbra::CaptionFontFamily::kProportionalSerif;
    case settings::TextFontFamily::kMonospaceSans:
      return penumbra::CaptionFontFamily::kMonospaceSans;
    case settings::TextFontFamily::kProportionalSans:
      return penumbra::CaptionFontFamily::kProportionalSans;
    case settings::TextFontFamily::kCasual:
      return penumbra::CaptionFontFamily::kCasual;
    case settings::TextFontFamily::kCursive:
      return penumbra::CaptionFontFamily::kCursive;
    case settings::TextFontFamily::kSmallCaps:
      return penumbra::CaptionFontFamily::kSmallCaps;
  }
  return penumbra::CaptionFontFamily::kDefault;
}

penumbra::CaptionEdgeStyle Edge(settings::TextEdge value) {
  switch (value) {
    case settings::TextEdge::kNone:
      return penumbra::CaptionEdgeStyle::kNone;
    case settings::TextEdge::kRaised:
      return penumbra::CaptionEdgeStyle::kRaised;
    case settings::TextEdge::kDepressed:
      return penumbra::CaptionEdgeStyle::kDepressed;
    case settings::TextEdge::kUniform:
      return penumbra::CaptionEdgeStyle::kUniform;
    case settings::TextEdge::kDropShadow:
      return penumbra::CaptionEdgeStyle::kDropShadow;
  }
  return penumbra::CaptionEdgeStyle::kNone;
}

}

penumbra::CaptionPreferences ResolveCaptionPreferences(
    const settings::Snapshot& settings,
    const penumbra::CaptionPreferences& platform) {
  const bool use_platform = settings.Get(settings::kTextStyleSource) ==
                            settings::TextStyleSource::kPlatform;
  const auto identity = [](bool value) { return value; };
  const auto fraction = [](std::int64_t value) {
    return static_cast<double>(value) / 100.0;
  };
  const auto position = [](std::int64_t value) {
    return static_cast<std::int32_t>(value);
  };
  return {
      .enabled = Resolve(settings, settings::kTextEnabled, platform.enabled,
                         use_platform, identity),
      .font_family = Resolve(settings, settings::kTextFontFamily,
                             platform.font_family, use_platform, FontFamily),
      .font_size_scale =
          Resolve(settings, settings::kTextFontSizePercent,
                  platform.font_size_scale, use_platform, fraction),
      .text_color = Resolve(settings, settings::kTextTextColour,
                            platform.text_color, use_platform, Color),
      .text_opacity = Resolve(settings, settings::kTextTextOpacityPercent,
                              platform.text_opacity, use_platform, fraction),
      .background_color =
          Resolve(settings, settings::kTextBackgroundColour,
                  platform.background_color, use_platform, Color),
      .background_opacity =
          Resolve(settings, settings::kTextBackgroundOpacityPercent,
                  platform.background_opacity, use_platform, fraction),
      .window_color = Resolve(settings, settings::kTextWindowColour,
                              platform.window_color, use_platform, Color),
      .window_opacity =
          Resolve(settings, settings::kTextWindowOpacityPercent,
                  platform.window_opacity, use_platform, fraction),
      .edge_style = Resolve(settings, settings::kTextEdge, platform.edge_style,
                            use_platform, Edge),
      .position_offset_percent =
          Resolve(settings, settings::kTextPositionOffsetPercent,
                  platform.position_offset_percent, use_platform, position),
  };
}

}
