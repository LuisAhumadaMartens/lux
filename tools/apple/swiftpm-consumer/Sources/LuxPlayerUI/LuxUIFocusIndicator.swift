import SwiftUI

enum LuxUIPlatform {
    #if os(tvOS)
    static let isTelevision = true
    #else
    static let isTelevision = false
    #endif
}

extension LuxUILayout {
    public static var platformDefault: LuxUILayout {
        LuxUIPlatform.isTelevision ? .tv : .desktop
    }
}

extension DesignTokens.Density {
    public static var platformDefault: DesignTokens.Density {
        LuxUIPlatform.isTelevision ? .tv : .phone
    }
}

struct LuxUIFocusIndicator: ViewModifier {
    let isFocused: Bool
    let theme: LuxUITheme
    var outset = true

    func body(content: Content) -> some View {
        content.overlay {
            if isFocused {
                let width = theme.focusRingWidth
                let outline = RoundedRectangle(cornerRadius: theme.buttonRadius + width * 2)
                ZStack {
                    outline.strokeBorder(theme.focusBacking, lineWidth: width * 3)
                    outline.inset(by: width).strokeBorder(theme.focusRing, lineWidth: width)
                }
                .padding(outset ? -width * 2 : 0)
                .allowsHitTesting(false)
                .accessibilityHidden(true)
            }
        }
    }
}

private struct LuxUIFocusedLabel<Label: View>: View {
    let theme: LuxUITheme
    let outset: Bool
    let label: Label

    @Environment(\.isFocused) private var isFocused

    var body: some View {
        label.modifier(LuxUIFocusIndicator(isFocused: isFocused, theme: theme, outset: outset))
    }
}

struct LuxUIFocusButtonStyle: ButtonStyle {
    let theme: LuxUITheme
    var outset = true

    func makeBody(configuration: Configuration) -> some View {
        LuxUIFocusedLabel(theme: theme, outset: outset, label: configuration.label)
    }
}

struct LuxUIControlButtonStyle: ViewModifier {
    let theme: LuxUITheme

    func body(content: Content) -> some View {
        #if os(tvOS)
        content.buttonStyle(LuxUIFocusButtonStyle(theme: theme))
        #else
        content.buttonStyle(.plain)
        #endif
    }
}

struct LuxUIMenuRowStyle: ViewModifier {
    let theme: LuxUITheme

    func body(content: Content) -> some View {
        #if os(tvOS)
        content.buttonStyle(LuxUIFocusButtonStyle(theme: theme, outset: false))
        #else
        content.buttonStyle(.plain)
        #endif
    }
}

struct LuxUIMenuBackStyle: ViewModifier {
    let theme: LuxUITheme

    func body(content: Content) -> some View {
        #if os(tvOS)
        content.buttonStyle(LuxUIFocusButtonStyle(theme: theme))
        #else
        content
        #endif
    }
}
