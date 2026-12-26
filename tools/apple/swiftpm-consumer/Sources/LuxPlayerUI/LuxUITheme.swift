import SwiftUI
import UIKit

public struct LuxUITheme: Sendable {
    public let context: DesignTokens.Context
    public let tokens: DesignTokens.Tokens
    private let overrides: DesignTokens.Overrides
    let resolved: LuxUIResolvedTheme?
    let inheritedFont: String?

    public init(context: DesignTokens.Context, overrides: DesignTokens.Overrides = DesignTokens.Overrides()) {
        self.init(context: context, overrides: overrides, resolved: nil, inheritedFont: nil)
    }

    init(
        context: DesignTokens.Context, overrides: DesignTokens.Overrides, resolved: LuxUIResolvedTheme?,
        inheritedFont: String?
    ) {
        self.context = context
        self.overrides = overrides
        self.resolved = resolved
        self.inheritedFont = inheritedFont
        self.tokens = DesignTokens.Tokens(context: context, overrides: overrides)
    }

    public var onScrim: LuxUITheme {
        guard resolved == nil else { return self }
        var context = context
        context.scheme = .dark
        return LuxUITheme(context: context, overrides: overrides)
    }

    public static func context(
        colorScheme: ColorScheme,
        contrast: ColorSchemeContrast,
        reduceMotion: Bool,
        density: DesignTokens.Density
    ) -> DesignTokens.Context {
        DesignTokens.Context(
            scheme: colorScheme == .dark ? .dark : .light,
            contrast: contrast == .increased ? .high : .normal,
            density: density,
            motion: reduceMotion ? .reduced : .full,
            dynamicRange: .sdr)
    }
}

extension DesignTokens.Color {
    var luxColor: Color { swiftUIColor }
}

extension LuxUITheme {
    private func color(
        _ id: ThemeTokenId, override: DesignTokens.Color?, fallback: DesignTokens.Color
    ) -> Color {
        override?.luxColor ?? resolved?.color(id)?.color ?? fallback.luxColor
    }

    private func number(_ id: ThemeTokenId, override: Double?, fallback: Double) -> CGFloat {
        CGFloat(override ?? resolved?.number(id) ?? fallback)
    }

    var textPrimary: Color {
        color(
            .colorTextPrimary, override: overrides.lux_token_color_stext_sprimary,
            fallback: tokens.lux_token_color_stext_sprimary)
    }

    var mediaForeground: Color {
        if let override = overrides.lux_token_color_stext_sprimary {
            return override.luxColor
        }
        var dark = context
        dark.scheme = .dark
        return DesignTokens.Tokens(context: dark).lux_token_color_stext_sprimary.luxColor
    }

    var textDisabled: Color {
        color(
            .colorTextDisabled, override: overrides.lux_token_color_stext_sdisabled,
            fallback: tokens.lux_token_color_stext_sdisabled)
    }

    var scrim: Color {
        color(
            .colorSurfaceScrim, override: overrides.lux_token_color_ssurface_sscrim,
            fallback: tokens.lux_token_color_ssurface_sscrim)
    }

    var elevated: Color {
        color(
            .colorSurfaceElevated, override: overrides.lux_token_color_ssurface_selevated,
            fallback: tokens.lux_token_color_ssurface_selevated)
    }

    var seekPlayed: Color {
        guard resolved != nil else { return tokens.lux_token_color_saccent_splayed.luxColor }
        return color(
            .playerSeekbarPlayed,
            override: overrides.lux_token_player_sseekbar_splayed ?? overrides.lux_token_color_saccent_splayed,
            fallback: tokens.lux_token_player_sseekbar_splayed)
    }

    var seekTrack: Color {
        guard resolved != nil else { return textDisabled }
        return color(
            .playerSeekbarTrack, override: overrides.lux_token_player_sseekbar_strack,
            fallback: tokens.lux_token_player_sseekbar_strack)
    }

    var focusRing: Color {
        color(
            .playerFocusRing, override: overrides.lux_token_player_sfocus_sring,
            fallback: tokens.lux_token_player_sfocus_sring)
    }

    var focusBacking: Color {
        color(
            .colorSurfaceBase, override: overrides.lux_token_color_ssurface_sbase,
            fallback: tokens.lux_token_color_ssurface_sbase)
    }

    var focusRingWidth: CGFloat {
        max(2, spacingTight / 2)
    }

    func buttonForeground(enabled: Bool, pressed: Bool, focused: Bool = false) -> Color {
        guard resolved != nil else { return enabled ? textPrimary : textDisabled }
        if !enabled {
            return color(
                .playerButtonForegroundDisabled,
                override: overrides.lux_token_player_sbutton_sforeground_sdisabled,
                fallback: tokens.lux_token_player_sbutton_sforeground_sdisabled)
        }
        if pressed {
            return color(
                .playerButtonForegroundPressed,
                override: overrides.lux_token_player_sbutton_sforeground_spressed,
                fallback: tokens.lux_token_player_sbutton_sforeground_spressed)
        }
        if focused {
            return color(
                .playerButtonForegroundFocus,
                override: overrides.lux_token_player_sbutton_sforeground_sfocus,
                fallback: tokens.lux_token_player_sbutton_sforeground_sfocus)
        }
        return color(
            .playerButtonForeground, override: overrides.lux_token_player_sbutton_sforeground,
            fallback: tokens.lux_token_player_sbutton_sforeground)
    }

    func buttonBackground(enabled: Bool, pressed: Bool, focused: Bool = false) -> Color {
        guard resolved != nil else { return .clear }
        if !enabled {
            return color(
                .playerButtonBackgroundDisabled,
                override: overrides.lux_token_player_sbutton_sbackground_sdisabled,
                fallback: tokens.lux_token_player_sbutton_sbackground_sdisabled)
        }
        if pressed {
            return color(
                .playerButtonBackgroundPressed,
                override: overrides.lux_token_player_sbutton_sbackground_spressed,
                fallback: tokens.lux_token_player_sbutton_sbackground_spressed)
        }
        if focused {
            return color(
                .playerButtonBackgroundFocus,
                override: overrides.lux_token_player_sbutton_sbackground_sfocus,
                fallback: tokens.lux_token_player_sbutton_sbackground_sfocus)
        }
        return color(
            .playerButtonBackground, override: overrides.lux_token_player_sbutton_sbackground,
            fallback: tokens.lux_token_player_sbutton_sbackground)
    }

    var buttonRadius: CGFloat {
        number(
            .playerButtonRadius, override: overrides.lux_token_player_sbutton_sradius,
            fallback: tokens.lux_token_player_sbutton_sradius)
    }

    var disabledOpacity: Double {
        overrides.lux_token_opacity_sdisabled ?? resolved?.number(.opacityDisabled) ?? 1
    }

    var spacingTight: CGFloat {
        number(.spacingTight, override: overrides.lux_token_spacing_stight, fallback: tokens.lux_token_spacing_stight)
    }

    var spacingSmall: CGFloat {
        number(.spacingSmall, override: overrides.lux_token_spacing_ssmall, fallback: tokens.lux_token_spacing_ssmall)
    }

    var spacingMedium: CGFloat {
        number(
            .spacingMedium, override: overrides.lux_token_spacing_smedium,
            fallback: tokens.lux_token_spacing_smedium)
    }

    var spacingLarge: CGFloat {
        number(.spacingLarge, override: overrides.lux_token_spacing_slarge, fallback: tokens.lux_token_spacing_slarge)
    }

    var radiusMedium: CGFloat {
        number(.radiusMedium, override: overrides.lux_token_radius_smedium, fallback: tokens.lux_token_radius_smedium)
    }

    var targetMinimum: CGFloat {
        number(.targetMinimum, override: overrides.lux_token_target_sminimum, fallback: tokens.lux_token_target_sminimum)
    }

    func surfaceFill(_ surface: LuxUIThemeSurface) -> Color? {
        if surface.kind == "scrim", let override = overrides.lux_token_color_ssurface_sscrim {
            return override.luxColor
        }
        return surface.fill?.color
    }

    var fontFamily: String? {
        let entries =
            overrides.lux_token_typography_sfont_ufamily_sui ?? resolved?.families(.typographyFont_familyUi)
            ?? ["inherit", "system"]
        for entry in entries {
            if entry == "inherit", let inheritedFont, UIFont(name: inheritedFont, size: 12) != nil
                || !UIFont.fontNames(forFamilyName: inheritedFont).isEmpty {
                return inheritedFont
            }
            if entry == "system" {
                return nil
            }
        }
        return nil
    }

    var bodySize: CGFloat {
        number(
            .typographyFont_sizeBody, override: overrides.lux_token_typography_sfont_usize_sbody,
            fallback: tokens.lux_token_typography_sfont_usize_sbody)
    }

    var titleSize: CGFloat {
        number(
            .typographyFont_sizeTitle, override: overrides.lux_token_typography_sfont_usize_stitle,
            fallback: tokens.lux_token_typography_sfont_usize_stitle)
    }
}

struct LuxUIThemeFont: ViewModifier {
    let theme: LuxUITheme
    var isTitle = false

    func body(content: Content) -> some View {
        if theme.resolved == nil {
            content.font(isTitle ? .headline : .body)
        } else {
            content.font(font)
        }
    }

    private var font: Font {
        let size = isTitle ? theme.titleSize : theme.bodySize
        let weight: Font.Weight = isTitle ? .semibold : .regular
        let family = theme.fontFamily ?? UIFont.systemFont(ofSize: size).familyName
        return .custom(family, size: size, relativeTo: .body).weight(weight)
    }
}

extension View {
    func luxFont(_ theme: LuxUITheme, title: Bool = false) -> some View {
        modifier(LuxUIThemeFont(theme: theme, isTitle: title))
    }
}
