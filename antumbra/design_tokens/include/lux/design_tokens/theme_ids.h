#ifndef LUX_DESIGN_TOKENS_THEME_IDS_H_
#define LUX_DESIGN_TOKENS_THEME_IDS_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>

namespace lux::design_tokens {

enum class TokenType : std::uint8_t {
  kColor,
  kDimension,
  kDuration,
  kNumber,
  kFontWeight,
  kFontFamily,
  kCubicBezier,
  kShadow,
};

enum class TokenId : std::uint16_t {
  kColorAccentPlayed,
  kColorBorderSubtle,
  kColorControlBackground,
  kColorControlDisabled,
  kColorControlForeground,
  kColorControlHover,
  kColorControlPressed,
  kColorFocusRing,
  kColorSurfaceBackdrop,
  kColorSurfaceBase,
  kColorSurfaceElevated,
  kColorSurfaceOverlay,
  kColorSurfaceScrim,
  kColorTextDisabled,
  kColorTextPrimary,
  kColorTextSecondary,
  kElevationModal,
  kElevationPanel,
  kElevationRaised,
  kLayerAd_chrome,
  kLayerAd_sdk_container,
  kLayerCaptions,
  kLayerControls,
  kLayerVideo_surface,
  kLuminanceHdr_highlight_ceiling,
  kLuminanceReference_white,
  kMotionDurationInstant,
  kMotionDurationLong,
  kMotionDurationMedium,
  kMotionDurationShort,
  kMotionEasingEmphasized,
  kMotionEasingStandard,
  kOpacityDisabled,
  kPlayerAdBandBackground,
  kPlayerAd_bandBackground,
  kPlayerAd_chromeBadgeBackground,
  kPlayerButtonBackground,
  kPlayerButtonBackgroundDisabled,
  kPlayerButtonBackgroundFocus,
  kPlayerButtonBackgroundHover,
  kPlayerButtonBackgroundPressed,
  kPlayerButtonForeground,
  kPlayerButtonForegroundDisabled,
  kPlayerButtonForegroundFocus,
  kPlayerButtonForegroundHover,
  kPlayerButtonForegroundPressed,
  kPlayerButtonRadius,
  kPlayerCaptionsFont_size,
  kPlayerCaptionsText,
  kPlayerCaptionsWindow,
  kPlayerFocusRing,
  kPlayerSeekbarPlayed,
  kPlayerSeekbarTrack,
  kPlayerVideoBackdrop,
  kRadiusLarge,
  kRadiusMedium,
  kRadiusPill,
  kRadiusSmall,
  kSpacingExtra_large,
  kSpacingLarge,
  kSpacingMedium,
  kSpacingNone,
  kSpacingSmall,
  kSpacingTight,
  kTargetMinimum,
  kTypographyFont_familyUi,
  kTypographyFont_sizeBody,
  kTypographyFont_sizeCaption,
  kTypographyFont_sizeDisplay,
  kTypographyFont_sizeTitle,
  kTypographyFont_weightBold,
  kTypographyFont_weightMedium,
  kTypographyFont_weightRegular,
  kTypographyLine_heightBody,
  kTypographyLine_heightCompact,
};

inline constexpr std::array<TokenId, 75> kTokenIds = {{
    TokenId::kColorAccentPlayed,
    TokenId::kColorBorderSubtle,
    TokenId::kColorControlBackground,
    TokenId::kColorControlDisabled,
    TokenId::kColorControlForeground,
    TokenId::kColorControlHover,
    TokenId::kColorControlPressed,
    TokenId::kColorFocusRing,
    TokenId::kColorSurfaceBackdrop,
    TokenId::kColorSurfaceBase,
    TokenId::kColorSurfaceElevated,
    TokenId::kColorSurfaceOverlay,
    TokenId::kColorSurfaceScrim,
    TokenId::kColorTextDisabled,
    TokenId::kColorTextPrimary,
    TokenId::kColorTextSecondary,
    TokenId::kElevationModal,
    TokenId::kElevationPanel,
    TokenId::kElevationRaised,
    TokenId::kLayerAd_chrome,
    TokenId::kLayerAd_sdk_container,
    TokenId::kLayerCaptions,
    TokenId::kLayerControls,
    TokenId::kLayerVideo_surface,
    TokenId::kLuminanceHdr_highlight_ceiling,
    TokenId::kLuminanceReference_white,
    TokenId::kMotionDurationInstant,
    TokenId::kMotionDurationLong,
    TokenId::kMotionDurationMedium,
    TokenId::kMotionDurationShort,
    TokenId::kMotionEasingEmphasized,
    TokenId::kMotionEasingStandard,
    TokenId::kOpacityDisabled,
    TokenId::kPlayerAdBandBackground,
    TokenId::kPlayerAd_bandBackground,
    TokenId::kPlayerAd_chromeBadgeBackground,
    TokenId::kPlayerButtonBackground,
    TokenId::kPlayerButtonBackgroundDisabled,
    TokenId::kPlayerButtonBackgroundFocus,
    TokenId::kPlayerButtonBackgroundHover,
    TokenId::kPlayerButtonBackgroundPressed,
    TokenId::kPlayerButtonForeground,
    TokenId::kPlayerButtonForegroundDisabled,
    TokenId::kPlayerButtonForegroundFocus,
    TokenId::kPlayerButtonForegroundHover,
    TokenId::kPlayerButtonForegroundPressed,
    TokenId::kPlayerButtonRadius,
    TokenId::kPlayerCaptionsFont_size,
    TokenId::kPlayerCaptionsText,
    TokenId::kPlayerCaptionsWindow,
    TokenId::kPlayerFocusRing,
    TokenId::kPlayerSeekbarPlayed,
    TokenId::kPlayerSeekbarTrack,
    TokenId::kPlayerVideoBackdrop,
    TokenId::kRadiusLarge,
    TokenId::kRadiusMedium,
    TokenId::kRadiusPill,
    TokenId::kRadiusSmall,
    TokenId::kSpacingExtra_large,
    TokenId::kSpacingLarge,
    TokenId::kSpacingMedium,
    TokenId::kSpacingNone,
    TokenId::kSpacingSmall,
    TokenId::kSpacingTight,
    TokenId::kTargetMinimum,
    TokenId::kTypographyFont_familyUi,
    TokenId::kTypographyFont_sizeBody,
    TokenId::kTypographyFont_sizeCaption,
    TokenId::kTypographyFont_sizeDisplay,
    TokenId::kTypographyFont_sizeTitle,
    TokenId::kTypographyFont_weightBold,
    TokenId::kTypographyFont_weightMedium,
    TokenId::kTypographyFont_weightRegular,
    TokenId::kTypographyLine_heightBody,
    TokenId::kTypographyLine_heightCompact,
}};

[[nodiscard]] constexpr std::string_view TokenName(TokenId id) {
  switch (id) {
    case TokenId::kColorAccentPlayed:
      return "color.accent.played";
    case TokenId::kColorBorderSubtle:
      return "color.border.subtle";
    case TokenId::kColorControlBackground:
      return "color.control.background";
    case TokenId::kColorControlDisabled:
      return "color.control.disabled";
    case TokenId::kColorControlForeground:
      return "color.control.foreground";
    case TokenId::kColorControlHover:
      return "color.control.hover";
    case TokenId::kColorControlPressed:
      return "color.control.pressed";
    case TokenId::kColorFocusRing:
      return "color.focus.ring";
    case TokenId::kColorSurfaceBackdrop:
      return "color.surface.backdrop";
    case TokenId::kColorSurfaceBase:
      return "color.surface.base";
    case TokenId::kColorSurfaceElevated:
      return "color.surface.elevated";
    case TokenId::kColorSurfaceOverlay:
      return "color.surface.overlay";
    case TokenId::kColorSurfaceScrim:
      return "color.surface.scrim";
    case TokenId::kColorTextDisabled:
      return "color.text.disabled";
    case TokenId::kColorTextPrimary:
      return "color.text.primary";
    case TokenId::kColorTextSecondary:
      return "color.text.secondary";
    case TokenId::kElevationModal:
      return "elevation.modal";
    case TokenId::kElevationPanel:
      return "elevation.panel";
    case TokenId::kElevationRaised:
      return "elevation.raised";
    case TokenId::kLayerAd_chrome:
      return "layer.ad_chrome";
    case TokenId::kLayerAd_sdk_container:
      return "layer.ad_sdk_container";
    case TokenId::kLayerCaptions:
      return "layer.captions";
    case TokenId::kLayerControls:
      return "layer.controls";
    case TokenId::kLayerVideo_surface:
      return "layer.video_surface";
    case TokenId::kLuminanceHdr_highlight_ceiling:
      return "luminance.hdr_highlight_ceiling";
    case TokenId::kLuminanceReference_white:
      return "luminance.reference_white";
    case TokenId::kMotionDurationInstant:
      return "motion.duration.instant";
    case TokenId::kMotionDurationLong:
      return "motion.duration.long";
    case TokenId::kMotionDurationMedium:
      return "motion.duration.medium";
    case TokenId::kMotionDurationShort:
      return "motion.duration.short";
    case TokenId::kMotionEasingEmphasized:
      return "motion.easing.emphasized";
    case TokenId::kMotionEasingStandard:
      return "motion.easing.standard";
    case TokenId::kOpacityDisabled:
      return "opacity.disabled";
    case TokenId::kPlayerAdBandBackground:
      return "player.ad.band.background";
    case TokenId::kPlayerAd_bandBackground:
      return "player.ad_band.background";
    case TokenId::kPlayerAd_chromeBadgeBackground:
      return "player.ad_chrome.badge.background";
    case TokenId::kPlayerButtonBackground:
      return "player.button.background";
    case TokenId::kPlayerButtonBackgroundDisabled:
      return "player.button.background.disabled";
    case TokenId::kPlayerButtonBackgroundFocus:
      return "player.button.background.focus";
    case TokenId::kPlayerButtonBackgroundHover:
      return "player.button.background.hover";
    case TokenId::kPlayerButtonBackgroundPressed:
      return "player.button.background.pressed";
    case TokenId::kPlayerButtonForeground:
      return "player.button.foreground";
    case TokenId::kPlayerButtonForegroundDisabled:
      return "player.button.foreground.disabled";
    case TokenId::kPlayerButtonForegroundFocus:
      return "player.button.foreground.focus";
    case TokenId::kPlayerButtonForegroundHover:
      return "player.button.foreground.hover";
    case TokenId::kPlayerButtonForegroundPressed:
      return "player.button.foreground.pressed";
    case TokenId::kPlayerButtonRadius:
      return "player.button.radius";
    case TokenId::kPlayerCaptionsFont_size:
      return "player.captions.font_size";
    case TokenId::kPlayerCaptionsText:
      return "player.captions.text";
    case TokenId::kPlayerCaptionsWindow:
      return "player.captions.window";
    case TokenId::kPlayerFocusRing:
      return "player.focus.ring";
    case TokenId::kPlayerSeekbarPlayed:
      return "player.seekbar.played";
    case TokenId::kPlayerSeekbarTrack:
      return "player.seekbar.track";
    case TokenId::kPlayerVideoBackdrop:
      return "player.video.backdrop";
    case TokenId::kRadiusLarge:
      return "radius.large";
    case TokenId::kRadiusMedium:
      return "radius.medium";
    case TokenId::kRadiusPill:
      return "radius.pill";
    case TokenId::kRadiusSmall:
      return "radius.small";
    case TokenId::kSpacingExtra_large:
      return "spacing.extra_large";
    case TokenId::kSpacingLarge:
      return "spacing.large";
    case TokenId::kSpacingMedium:
      return "spacing.medium";
    case TokenId::kSpacingNone:
      return "spacing.none";
    case TokenId::kSpacingSmall:
      return "spacing.small";
    case TokenId::kSpacingTight:
      return "spacing.tight";
    case TokenId::kTargetMinimum:
      return "target.minimum";
    case TokenId::kTypographyFont_familyUi:
      return "typography.font_family.ui";
    case TokenId::kTypographyFont_sizeBody:
      return "typography.font_size.body";
    case TokenId::kTypographyFont_sizeCaption:
      return "typography.font_size.caption";
    case TokenId::kTypographyFont_sizeDisplay:
      return "typography.font_size.display";
    case TokenId::kTypographyFont_sizeTitle:
      return "typography.font_size.title";
    case TokenId::kTypographyFont_weightBold:
      return "typography.font_weight.bold";
    case TokenId::kTypographyFont_weightMedium:
      return "typography.font_weight.medium";
    case TokenId::kTypographyFont_weightRegular:
      return "typography.font_weight.regular";
    case TokenId::kTypographyLine_heightBody:
      return "typography.line_height.body";
    case TokenId::kTypographyLine_heightCompact:
      return "typography.line_height.compact";
  }
  return {};
}

[[nodiscard]] constexpr TokenType TokenTypeOf(TokenId id) {
  switch (id) {
    case TokenId::kColorAccentPlayed:
    case TokenId::kColorBorderSubtle:
    case TokenId::kColorControlBackground:
    case TokenId::kColorControlDisabled:
    case TokenId::kColorControlForeground:
    case TokenId::kColorControlHover:
    case TokenId::kColorControlPressed:
    case TokenId::kColorFocusRing:
    case TokenId::kColorSurfaceBackdrop:
    case TokenId::kColorSurfaceBase:
    case TokenId::kColorSurfaceElevated:
    case TokenId::kColorSurfaceOverlay:
    case TokenId::kColorSurfaceScrim:
    case TokenId::kColorTextDisabled:
    case TokenId::kColorTextPrimary:
    case TokenId::kColorTextSecondary:
      return TokenType::kColor;
    case TokenId::kElevationModal:
    case TokenId::kElevationPanel:
    case TokenId::kElevationRaised:
      return TokenType::kShadow;
    case TokenId::kLayerAd_chrome:
    case TokenId::kLayerAd_sdk_container:
    case TokenId::kLayerCaptions:
    case TokenId::kLayerControls:
    case TokenId::kLayerVideo_surface:
    case TokenId::kLuminanceHdr_highlight_ceiling:
    case TokenId::kLuminanceReference_white:
      return TokenType::kNumber;
    case TokenId::kMotionDurationInstant:
    case TokenId::kMotionDurationLong:
    case TokenId::kMotionDurationMedium:
    case TokenId::kMotionDurationShort:
      return TokenType::kDuration;
    case TokenId::kMotionEasingEmphasized:
    case TokenId::kMotionEasingStandard:
      return TokenType::kCubicBezier;
    case TokenId::kOpacityDisabled:
      return TokenType::kNumber;
    case TokenId::kPlayerAdBandBackground:
    case TokenId::kPlayerAd_bandBackground:
    case TokenId::kPlayerAd_chromeBadgeBackground:
    case TokenId::kPlayerButtonBackground:
    case TokenId::kPlayerButtonBackgroundDisabled:
    case TokenId::kPlayerButtonBackgroundFocus:
    case TokenId::kPlayerButtonBackgroundHover:
    case TokenId::kPlayerButtonBackgroundPressed:
    case TokenId::kPlayerButtonForeground:
    case TokenId::kPlayerButtonForegroundDisabled:
    case TokenId::kPlayerButtonForegroundFocus:
    case TokenId::kPlayerButtonForegroundHover:
    case TokenId::kPlayerButtonForegroundPressed:
      return TokenType::kColor;
    case TokenId::kPlayerButtonRadius:
    case TokenId::kPlayerCaptionsFont_size:
      return TokenType::kDimension;
    case TokenId::kPlayerCaptionsText:
    case TokenId::kPlayerCaptionsWindow:
    case TokenId::kPlayerFocusRing:
    case TokenId::kPlayerSeekbarPlayed:
    case TokenId::kPlayerSeekbarTrack:
    case TokenId::kPlayerVideoBackdrop:
      return TokenType::kColor;
    case TokenId::kRadiusLarge:
    case TokenId::kRadiusMedium:
    case TokenId::kRadiusPill:
    case TokenId::kRadiusSmall:
    case TokenId::kSpacingExtra_large:
    case TokenId::kSpacingLarge:
    case TokenId::kSpacingMedium:
    case TokenId::kSpacingNone:
    case TokenId::kSpacingSmall:
    case TokenId::kSpacingTight:
    case TokenId::kTargetMinimum:
      return TokenType::kDimension;
    case TokenId::kTypographyFont_familyUi:
      return TokenType::kFontFamily;
    case TokenId::kTypographyFont_sizeBody:
    case TokenId::kTypographyFont_sizeCaption:
    case TokenId::kTypographyFont_sizeDisplay:
    case TokenId::kTypographyFont_sizeTitle:
      return TokenType::kDimension;
    case TokenId::kTypographyFont_weightBold:
    case TokenId::kTypographyFont_weightMedium:
    case TokenId::kTypographyFont_weightRegular:
      return TokenType::kFontWeight;
    case TokenId::kTypographyLine_heightBody:
    case TokenId::kTypographyLine_heightCompact:
      return TokenType::kNumber;
  }
  return TokenType::kColor;
}

[[nodiscard]] constexpr std::optional<TokenId> FindToken(
    std::string_view name) {
  for (const TokenId id : kTokenIds) {
    if (TokenName(id) == name) {
      return id;
    }
  }
  return std::nullopt;
}

enum class IconId : std::uint16_t {
  kAirplay,
  kCaptions,
  kCast,
  kDot,
  kError,
  kFullscreen_enter,
  kFullscreen_exit,
  kOpen_external,
  kPause,
  kPip,
  kPlay,
  kSeek,
  kSeek_back,
  kSeek_forward,
  kSettings,
  kSkip_ad,
  kSpinner,
  kVolume_low,
  kVolume_off,
  kVolume_on,
};

inline constexpr std::array<IconId, 20> kIconIds = {{
    IconId::kAirplay,
    IconId::kCaptions,
    IconId::kCast,
    IconId::kDot,
    IconId::kError,
    IconId::kFullscreen_enter,
    IconId::kFullscreen_exit,
    IconId::kOpen_external,
    IconId::kPause,
    IconId::kPip,
    IconId::kPlay,
    IconId::kSeek,
    IconId::kSeek_back,
    IconId::kSeek_forward,
    IconId::kSettings,
    IconId::kSkip_ad,
    IconId::kSpinner,
    IconId::kVolume_low,
    IconId::kVolume_off,
    IconId::kVolume_on,
}};

[[nodiscard]] constexpr std::string_view IconName(IconId id) {
  switch (id) {
    case IconId::kAirplay:
      return "airplay";
    case IconId::kCaptions:
      return "captions";
    case IconId::kCast:
      return "cast";
    case IconId::kDot:
      return "dot";
    case IconId::kError:
      return "error";
    case IconId::kFullscreen_enter:
      return "fullscreen_enter";
    case IconId::kFullscreen_exit:
      return "fullscreen_exit";
    case IconId::kOpen_external:
      return "open_external";
    case IconId::kPause:
      return "pause";
    case IconId::kPip:
      return "pip";
    case IconId::kPlay:
      return "play";
    case IconId::kSeek:
      return "seek";
    case IconId::kSeek_back:
      return "seek_back";
    case IconId::kSeek_forward:
      return "seek_forward";
    case IconId::kSettings:
      return "settings";
    case IconId::kSkip_ad:
      return "skip_ad";
    case IconId::kSpinner:
      return "spinner";
    case IconId::kVolume_low:
      return "volume_low";
    case IconId::kVolume_off:
      return "volume_off";
    case IconId::kVolume_on:
      return "volume_on";
  }
  return {};
}

[[nodiscard]] constexpr std::optional<IconId> FindIcon(std::string_view name) {
  for (const IconId id : kIconIds) {
    if (IconName(id) == name) {
      return id;
    }
  }
  return std::nullopt;
}

enum class ControlId : std::uint16_t {
  kAd_learn_more,
  kFullscreen,
  kLive,
  kMute,
  kPip,
  kPlay_pause,
  kSeek_bar,
  kSettings,
  kSkip_ad,
  kVolume,
};

inline constexpr std::array<ControlId, 10> kControlIds = {{
    ControlId::kAd_learn_more,
    ControlId::kFullscreen,
    ControlId::kLive,
    ControlId::kMute,
    ControlId::kPip,
    ControlId::kPlay_pause,
    ControlId::kSeek_bar,
    ControlId::kSettings,
    ControlId::kSkip_ad,
    ControlId::kVolume,
}};

[[nodiscard]] constexpr std::string_view ControlName(ControlId id) {
  switch (id) {
    case ControlId::kAd_learn_more:
      return "ad_learn_more";
    case ControlId::kFullscreen:
      return "fullscreen";
    case ControlId::kLive:
      return "live";
    case ControlId::kMute:
      return "mute";
    case ControlId::kPip:
      return "pip";
    case ControlId::kPlay_pause:
      return "play_pause";
    case ControlId::kSeek_bar:
      return "seek_bar";
    case ControlId::kSettings:
      return "settings";
    case ControlId::kSkip_ad:
      return "skip_ad";
    case ControlId::kVolume:
      return "volume";
  }
  return {};
}

[[nodiscard]] constexpr std::optional<ControlId> FindControl(
    std::string_view name) {
  for (const ControlId id : kControlIds) {
    if (ControlName(id) == name) {
      return id;
    }
  }
  return std::nullopt;
}

}

#endif
