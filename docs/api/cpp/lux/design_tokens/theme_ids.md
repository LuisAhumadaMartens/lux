\file lux/design_tokens/theme_ids.h
Typed identifiers for the tokens, icons and controls of the theme contract.

Generated from design/contract/contract.json by `python3 tools/design/generate_theme_ids.py`; do not edit it by hand.
The identifiers carry names and types and no values. A renderer reads the value of an identifier
from the resolved theme that the engine publishes beside the view model.

\enum lux::design_tokens::TokenType
The type of a token value.

\var lux::design_tokens::TokenType::kColor
Tokens of the color type.

\var lux::design_tokens::TokenType::kDimension
Tokens of the dimension type.

\var lux::design_tokens::TokenType::kDuration
Tokens of the duration type.

\var lux::design_tokens::TokenType::kNumber
Tokens of the number type.

\var lux::design_tokens::TokenType::kFontWeight
Tokens of the fontWeight type.

\var lux::design_tokens::TokenType::kFontFamily
Tokens of the fontFamily type.

\var lux::design_tokens::TokenType::kCubicBezier
Tokens of the cubicBezier type.

\var lux::design_tokens::TokenType::kShadow
Tokens of the shadow type.

\enum lux::design_tokens::TokenId
Identifier of a token in the theme contract.

\var lux::design_tokens::TokenId::kColorAccentPlayed
Accent color for the played seekbar track.

\var lux::design_tokens::TokenId::kColorBorderSubtle
Subtle border for controls and panels.

\var lux::design_tokens::TokenId::kColorControlBackground
Default interactive control surface.

\var lux::design_tokens::TokenId::kColorControlDisabled
Disabled control surface.

\var lux::design_tokens::TokenId::kColorControlForeground
Control label and icon color on control.background.

\var lux::design_tokens::TokenId::kColorControlHover
Hovered or D-pad highlighted control surface.

\var lux::design_tokens::TokenId::kColorControlPressed
Pressed control surface.

\var lux::design_tokens::TokenId::kColorFocusRing
Visible keyboard and D-pad focus indicator on base and elevated surfaces.

\var lux::design_tokens::TokenId::kColorSurfaceBackdrop
Opaque backdrop behind the picture where the picture does not cover the player box.

\var lux::design_tokens::TokenId::kColorSurfaceBase
Primary player surface.

\var lux::design_tokens::TokenId::kColorSurfaceElevated
Raised control and panel surface.

\var lux::design_tokens::TokenId::kColorSurfaceOverlay
Top-level player overlay surface.

\var lux::design_tokens::TokenId::kColorSurfaceScrim
Translucent scrim composited over the current video frame.

\var lux::design_tokens::TokenId::kColorTextDisabled
Disabled text; excluded from the declared WCAG text pairs because disabled controls are exempt.

\var lux::design_tokens::TokenId::kColorTextPrimary
Primary text on base and elevated surfaces.

\var lux::design_tokens::TokenId::kColorTextSecondary
Secondary text on base and elevated surfaces.

\var lux::design_tokens::TokenId::kElevationModal
Modal overlay elevation.

\var lux::design_tokens::TokenId::kElevationPanel
Panel elevation.

\var lux::design_tokens::TokenId::kElevationRaised
Raised control elevation.

\var lux::design_tokens::TokenId::kLayerAd_chrome
Player-owned ad chrome above controls and below the ad SDK container.

\var lux::design_tokens::TokenId::kLayerAd_sdk_container
Ad SDK container owns input during ad playback.

\var lux::design_tokens::TokenId::kLayerCaptions
Text tracks above video and below player controls.

\var lux::design_tokens::TokenId::kLayerControls
Player controls above text tracks.

\var lux::design_tokens::TokenId::kLayerVideo_surface
Bottom video or ad surface in the overlay stack.

\var lux::design_tokens::TokenId::kLuminanceHdr_highlight_ceiling
HDR highlight headroom in cd/m2; renderer mapping is staged.

\var lux::design_tokens::TokenId::kLuminanceReference_white
HDR UI reference white in cd/m2.

\var lux::design_tokens::TokenId::kMotionDurationInstant
No animation.

\var lux::design_tokens::TokenId::kMotionDurationLong
Long emphasis transition.

\var lux::design_tokens::TokenId::kMotionDurationMedium
Standard state transition.

\var lux::design_tokens::TokenId::kMotionDurationShort
Short state transition.

\var lux::design_tokens::TokenId::kMotionEasingEmphasized
Emphasized easing curve.

\var lux::design_tokens::TokenId::kMotionEasingStandard
Standard easing curve.

\var lux::design_tokens::TokenId::kOpacityDisabled
Opacity for disabled controls.

\var lux::design_tokens::TokenId::kPlayerAdBandBackground
Distinct reserved ad band path used to prove injective output-name mapping.

\var lux::design_tokens::TokenId::kPlayerAd_bandBackground
Reserved ad-band surface; path mapping example preserving underscores.

\var lux::design_tokens::TokenId::kPlayerAd_chromeBadgeBackground
Reserved surface for player-owned ad chrome in M5.

\var lux::design_tokens::TokenId::kPlayerButtonBackground
Default player button surface.

\var lux::design_tokens::TokenId::kPlayerButtonBackgroundDisabled
Disabled button surface.

\var lux::design_tokens::TokenId::kPlayerButtonBackgroundFocus
Focused button fill; the separate player.focus.ring token supplies the focus indicator.

\var lux::design_tokens::TokenId::kPlayerButtonBackgroundHover
Hovered or D-pad highlighted button surface.

\var lux::design_tokens::TokenId::kPlayerButtonBackgroundPressed
Pressed button surface.

\var lux::design_tokens::TokenId::kPlayerButtonForeground
Default player button label and icon on the default surface.

\var lux::design_tokens::TokenId::kPlayerButtonForegroundDisabled
Disabled player button label and icon; disabled controls are exempt from the enabled-state contrast threshold.

\var lux::design_tokens::TokenId::kPlayerButtonForegroundFocus
Focused player button label and icon on the focused button fill.

\var lux::design_tokens::TokenId::kPlayerButtonForegroundHover
Hovered or D-pad highlighted player button label and icon.

\var lux::design_tokens::TokenId::kPlayerButtonForegroundPressed
Pressed player button label and icon.

\var lux::design_tokens::TokenId::kPlayerButtonRadius
Player button corner radius.

\var lux::design_tokens::TokenId::kPlayerCaptionsFont_size
Caption text size; reserved for M3 user-adjustable styles.

\var lux::design_tokens::TokenId::kPlayerCaptionsText
Caption text foreground; reserved for the M3 caption-style milestone.

\var lux::design_tokens::TokenId::kPlayerCaptionsWindow
Caption background window; reserved for the M3 caption-style milestone.

\var lux::design_tokens::TokenId::kPlayerFocusRing
Visible keyboard and D-pad focus ring.

\var lux::design_tokens::TokenId::kPlayerSeekbarPlayed
Played seekbar track color.

\var lux::design_tokens::TokenId::kPlayerSeekbarTrack
Unplayed seekbar track.

\var lux::design_tokens::TokenId::kPlayerVideoBackdrop
Colour of the solid video fill, and the fallback of the ambient fill, behind the letterboxed picture.

\var lux::design_tokens::TokenId::kRadiusLarge
Large panel corner radius.

\var lux::design_tokens::TokenId::kRadiusMedium
Standard corner radius.

\var lux::design_tokens::TokenId::kRadiusPill
Fully rounded control radius.

\var lux::design_tokens::TokenId::kRadiusSmall
Small corner radius.

\var lux::design_tokens::TokenId::kSpacingExtra_large
Extra large separation.

\var lux::design_tokens::TokenId::kSpacingLarge
Large separation.

\var lux::design_tokens::TokenId::kSpacingMedium
Standard separation.

\var lux::design_tokens::TokenId::kSpacingNone
No separation.

\var lux::design_tokens::TokenId::kSpacingSmall
Small separation.

\var lux::design_tokens::TokenId::kSpacingTight
Tight separation.

\var lux::design_tokens::TokenId::kTargetMinimum
Minimum interactive target width and height for the active density context.

\var lux::design_tokens::TokenId::kTypographyFont_familyUi
Platform-neutral system UI font family.

\var lux::design_tokens::TokenId::kTypographyFont_sizeBody
Default readable body size.

\var lux::design_tokens::TokenId::kTypographyFont_sizeCaption
Caption and metadata size.

\var lux::design_tokens::TokenId::kTypographyFont_sizeDisplay
Prominent display size.

\var lux::design_tokens::TokenId::kTypographyFont_sizeTitle
Player title size.

\var lux::design_tokens::TokenId::kTypographyFont_weightBold
Strong text weight.

\var lux::design_tokens::TokenId::kTypographyFont_weightMedium
Emphasized text weight.

\var lux::design_tokens::TokenId::kTypographyFont_weightRegular
Default text weight.

\var lux::design_tokens::TokenId::kTypographyLine_heightBody
Body line-height ratio.

\var lux::design_tokens::TokenId::kTypographyLine_heightCompact
Compact line-height ratio.

\var lux::design_tokens::kTokenIds
Every TokenId, in declaration order.

\fn std::string_view lux::design_tokens::TokenName(TokenId id)
Returns the name of a token as the contract and the theme files write it.

\fn TokenType lux::design_tokens::TokenTypeOf(TokenId id)
Returns the type of the token's value.

\fn std::optional<TokenId> lux::design_tokens::FindToken(std::string_view name)
Returns the identifier of the token with the given name, or no value when the contract has none.

\enum lux::design_tokens::IconId
Identifier of a icon in the theme contract.

\var lux::design_tokens::IconId::kAirplay
The airplay icon.

\var lux::design_tokens::IconId::kCaptions
The captions icon.

\var lux::design_tokens::IconId::kCast
The cast icon.

\var lux::design_tokens::IconId::kDot
The dot icon.

\var lux::design_tokens::IconId::kError
The error icon.

\var lux::design_tokens::IconId::kFullscreen_enter
The fullscreen enter icon.

\var lux::design_tokens::IconId::kFullscreen_exit
The fullscreen exit icon.

\var lux::design_tokens::IconId::kOpen_external
The open external icon.

\var lux::design_tokens::IconId::kPause
The pause icon.

\var lux::design_tokens::IconId::kPip
The pip icon.

\var lux::design_tokens::IconId::kPlay
The play icon.

\var lux::design_tokens::IconId::kSeek
The seek icon.

\var lux::design_tokens::IconId::kSeek_back
The seek back icon.

\var lux::design_tokens::IconId::kSeek_forward
The seek forward icon.

\var lux::design_tokens::IconId::kSettings
The settings icon.

\var lux::design_tokens::IconId::kSkip_ad
The skip ad icon.

\var lux::design_tokens::IconId::kSpinner
The spinner icon.

\var lux::design_tokens::IconId::kVolume_low
The volume low icon.

\var lux::design_tokens::IconId::kVolume_off
The volume off icon.

\var lux::design_tokens::IconId::kVolume_on
The volume on icon.

\var lux::design_tokens::kIconIds
Every IconId, in declaration order.

\fn std::string_view lux::design_tokens::IconName(IconId id)
Returns the name of a icon as the contract and the theme files write it.

\fn std::optional<IconId> lux::design_tokens::FindIcon(std::string_view name)
Returns the identifier of the icon with the given name, or no value when the contract has none.

\enum lux::design_tokens::ControlId
Identifier of a control in the theme contract.

\var lux::design_tokens::ControlId::kAd_learn_more
The ad learn more control.

\var lux::design_tokens::ControlId::kFullscreen
The fullscreen control.

\var lux::design_tokens::ControlId::kLive
The live control.

\var lux::design_tokens::ControlId::kMute
The mute control.

\var lux::design_tokens::ControlId::kPip
The pip control.

\var lux::design_tokens::ControlId::kPlay_pause
The play pause control.

\var lux::design_tokens::ControlId::kSeek_bar
The seek bar control.

\var lux::design_tokens::ControlId::kSettings
The settings control.

\var lux::design_tokens::ControlId::kSkip_ad
The skip ad control.

\var lux::design_tokens::ControlId::kVolume
The volume control.

\var lux::design_tokens::kControlIds
Every ControlId, in declaration order.

\fn std::string_view lux::design_tokens::ControlName(ControlId id)
Returns the name of a control as the contract and the theme files write it.

\fn std::optional<ControlId> lux::design_tokens::FindControl(std::string_view name)
Returns the identifier of the control with the given name, or no value when the contract has none.
