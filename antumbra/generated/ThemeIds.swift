public enum ThemeTokenType: String, CaseIterable, Sendable {
  case color
  case dimension
  case duration
  case number
  case fontWeight
  case fontFamily
  case cubicBezier
  case shadow
}

public enum ThemeTokenId: String, CaseIterable, Sendable {
  case colorAccentPlayed = "color.accent.played"
  case colorBorderSubtle = "color.border.subtle"
  case colorControlBackground = "color.control.background"
  case colorControlDisabled = "color.control.disabled"
  case colorControlForeground = "color.control.foreground"
  case colorControlHover = "color.control.hover"
  case colorControlPressed = "color.control.pressed"
  case colorFocusRing = "color.focus.ring"
  case colorSurfaceBackdrop = "color.surface.backdrop"
  case colorSurfaceBase = "color.surface.base"
  case colorSurfaceElevated = "color.surface.elevated"
  case colorSurfaceOverlay = "color.surface.overlay"
  case colorSurfaceScrim = "color.surface.scrim"
  case colorTextDisabled = "color.text.disabled"
  case colorTextPrimary = "color.text.primary"
  case colorTextSecondary = "color.text.secondary"
  case elevationModal = "elevation.modal"
  case elevationPanel = "elevation.panel"
  case elevationRaised = "elevation.raised"
  case layerAd_chrome = "layer.ad_chrome"
  case layerAd_sdk_container = "layer.ad_sdk_container"
  case layerCaptions = "layer.captions"
  case layerControls = "layer.controls"
  case layerVideo_surface = "layer.video_surface"
  case luminanceHdr_highlight_ceiling = "luminance.hdr_highlight_ceiling"
  case luminanceReference_white = "luminance.reference_white"
  case motionDurationInstant = "motion.duration.instant"
  case motionDurationLong = "motion.duration.long"
  case motionDurationMedium = "motion.duration.medium"
  case motionDurationShort = "motion.duration.short"
  case motionEasingEmphasized = "motion.easing.emphasized"
  case motionEasingStandard = "motion.easing.standard"
  case opacityDisabled = "opacity.disabled"
  case playerAdBandBackground = "player.ad.band.background"
  case playerAd_bandBackground = "player.ad_band.background"
  case playerAd_chromeBadgeBackground = "player.ad_chrome.badge.background"
  case playerButtonBackground = "player.button.background"
  case playerButtonBackgroundDisabled = "player.button.background.disabled"
  case playerButtonBackgroundFocus = "player.button.background.focus"
  case playerButtonBackgroundHover = "player.button.background.hover"
  case playerButtonBackgroundPressed = "player.button.background.pressed"
  case playerButtonForeground = "player.button.foreground"
  case playerButtonForegroundDisabled = "player.button.foreground.disabled"
  case playerButtonForegroundFocus = "player.button.foreground.focus"
  case playerButtonForegroundHover = "player.button.foreground.hover"
  case playerButtonForegroundPressed = "player.button.foreground.pressed"
  case playerButtonRadius = "player.button.radius"
  case playerCaptionsFont_size = "player.captions.font_size"
  case playerCaptionsText = "player.captions.text"
  case playerCaptionsWindow = "player.captions.window"
  case playerFocusRing = "player.focus.ring"
  case playerSeekbarPlayed = "player.seekbar.played"
  case playerSeekbarTrack = "player.seekbar.track"
  case playerVideoBackdrop = "player.video.backdrop"
  case radiusLarge = "radius.large"
  case radiusMedium = "radius.medium"
  case radiusPill = "radius.pill"
  case radiusSmall = "radius.small"
  case spacingExtra_large = "spacing.extra_large"
  case spacingLarge = "spacing.large"
  case spacingMedium = "spacing.medium"
  case spacingNone = "spacing.none"
  case spacingSmall = "spacing.small"
  case spacingTight = "spacing.tight"
  case targetMinimum = "target.minimum"
  case typographyFont_familyUi = "typography.font_family.ui"
  case typographyFont_sizeBody = "typography.font_size.body"
  case typographyFont_sizeCaption = "typography.font_size.caption"
  case typographyFont_sizeDisplay = "typography.font_size.display"
  case typographyFont_sizeTitle = "typography.font_size.title"
  case typographyFont_weightBold = "typography.font_weight.bold"
  case typographyFont_weightMedium = "typography.font_weight.medium"
  case typographyFont_weightRegular = "typography.font_weight.regular"
  case typographyLine_heightBody = "typography.line_height.body"
  case typographyLine_heightCompact = "typography.line_height.compact"

  public var type: ThemeTokenType {
    switch self {
    case .colorAccentPlayed: .color
    case .colorBorderSubtle: .color
    case .colorControlBackground: .color
    case .colorControlDisabled: .color
    case .colorControlForeground: .color
    case .colorControlHover: .color
    case .colorControlPressed: .color
    case .colorFocusRing: .color
    case .colorSurfaceBackdrop: .color
    case .colorSurfaceBase: .color
    case .colorSurfaceElevated: .color
    case .colorSurfaceOverlay: .color
    case .colorSurfaceScrim: .color
    case .colorTextDisabled: .color
    case .colorTextPrimary: .color
    case .colorTextSecondary: .color
    case .elevationModal: .shadow
    case .elevationPanel: .shadow
    case .elevationRaised: .shadow
    case .layerAd_chrome: .number
    case .layerAd_sdk_container: .number
    case .layerCaptions: .number
    case .layerControls: .number
    case .layerVideo_surface: .number
    case .luminanceHdr_highlight_ceiling: .number
    case .luminanceReference_white: .number
    case .motionDurationInstant: .duration
    case .motionDurationLong: .duration
    case .motionDurationMedium: .duration
    case .motionDurationShort: .duration
    case .motionEasingEmphasized: .cubicBezier
    case .motionEasingStandard: .cubicBezier
    case .opacityDisabled: .number
    case .playerAdBandBackground: .color
    case .playerAd_bandBackground: .color
    case .playerAd_chromeBadgeBackground: .color
    case .playerButtonBackground: .color
    case .playerButtonBackgroundDisabled: .color
    case .playerButtonBackgroundFocus: .color
    case .playerButtonBackgroundHover: .color
    case .playerButtonBackgroundPressed: .color
    case .playerButtonForeground: .color
    case .playerButtonForegroundDisabled: .color
    case .playerButtonForegroundFocus: .color
    case .playerButtonForegroundHover: .color
    case .playerButtonForegroundPressed: .color
    case .playerButtonRadius: .dimension
    case .playerCaptionsFont_size: .dimension
    case .playerCaptionsText: .color
    case .playerCaptionsWindow: .color
    case .playerFocusRing: .color
    case .playerSeekbarPlayed: .color
    case .playerSeekbarTrack: .color
    case .playerVideoBackdrop: .color
    case .radiusLarge: .dimension
    case .radiusMedium: .dimension
    case .radiusPill: .dimension
    case .radiusSmall: .dimension
    case .spacingExtra_large: .dimension
    case .spacingLarge: .dimension
    case .spacingMedium: .dimension
    case .spacingNone: .dimension
    case .spacingSmall: .dimension
    case .spacingTight: .dimension
    case .targetMinimum: .dimension
    case .typographyFont_familyUi: .fontFamily
    case .typographyFont_sizeBody: .dimension
    case .typographyFont_sizeCaption: .dimension
    case .typographyFont_sizeDisplay: .dimension
    case .typographyFont_sizeTitle: .dimension
    case .typographyFont_weightBold: .fontWeight
    case .typographyFont_weightMedium: .fontWeight
    case .typographyFont_weightRegular: .fontWeight
    case .typographyLine_heightBody: .number
    case .typographyLine_heightCompact: .number
    }
  }
}

public enum ThemeIconId: String, CaseIterable, Sendable {
  case airplay = "airplay"
  case captions = "captions"
  case cast = "cast"
  case dot = "dot"
  case error = "error"
  case fullscreen_enter = "fullscreen_enter"
  case fullscreen_exit = "fullscreen_exit"
  case open_external = "open_external"
  case pause = "pause"
  case pip = "pip"
  case play = "play"
  case seek = "seek"
  case seek_back = "seek_back"
  case seek_forward = "seek_forward"
  case settings = "settings"
  case skip_ad = "skip_ad"
  case spinner = "spinner"
  case volume_low = "volume_low"
  case volume_off = "volume_off"
  case volume_on = "volume_on"
}

public enum ThemeControlId: String, CaseIterable, Sendable {
  case ad_learn_more = "ad_learn_more"
  case fullscreen = "fullscreen"
  case live = "live"
  case mute = "mute"
  case pip = "pip"
  case play_pause = "play_pause"
  case seek_bar = "seek_bar"
  case settings = "settings"
  case skip_ad = "skip_ad"
  case volume = "volume"
}
