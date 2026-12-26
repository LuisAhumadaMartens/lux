import LuxConsumer
@testable import LuxPlayerUI
import SwiftUI
import UIKit
import XCTest

private let officialThemes = ["cat.lux.theme.classic", "cat.lux.theme.inline", "cat.lux.theme.edge"]

@MainActor
private func televisionModel(theme: String) throws -> (player: LuxPlayer, model: LuxUIModel) {
    let player = try LuxPlayer()
    try player.setSetting(theme, for: "ui.theme.id")
    try player.setSetting("60000", for: "ui.controls.auto_hide_ms")
    let ui = try LuxUI(player: player, layout: .tv, rightToLeft: false)
    return (player, LuxUIModel(ui: ui, messages: LuxUIMessages(locale: Locale(identifier: "en"))))
}

@MainActor
private func drawnLines(_ model: LuxUIModel) -> [[String]] {
    ["top", "centre", "bottom", "edge"]
        .compactMap { model.viewModel.layout.region($0) }
        .flatMap(\.rows)
        .flatMap(\.progressLines)
        .map { items in
            items.flatMap(\.controls).filter { model.viewModel.control(named: $0)?.isFocusTarget == true }
        }
        .filter { !$0.isEmpty }
}

@MainActor
private func focus(_ name: String, in model: LuxUIModel) throws {
    let control = try XCTUnwrap(model.viewModel.control(named: name), name)
    model.send(.focus(controlID: Int32(control.controlID)))
    XCTAssertEqual(model.viewModel.focus.target, name)
}

private func solid(red: Double, green: Double, blue: Double) -> DesignTokens.Color {
    let channels = DesignTokens.Rgb(red: red, green: green, blue: blue)
    return DesignTokens.Color(colorSpace: .srgb, components: channels, alpha: 1, srgb: channels)
}

private func luminance(_ color: LuxUIThemeColor) -> Double {
    func linear(_ channel: Double) -> Double {
        channel <= 0.04045 ? channel / 12.92 : pow((channel + 0.055) / 1.055, 2.4)
    }
    return 0.2126 * linear(Double(color.red)) + 0.7152 * linear(Double(color.green))
        + 0.0722 * linear(Double(color.blue))
}

private func contrast(_ first: LuxUIThemeColor, _ second: LuxUIThemeColor) -> Double {
    let values = [luminance(first), luminance(second)].sorted()
    return (values[1] + 0.05) / (values[0] + 0.05)
}

@MainActor
private func channels(_ image: UIImage, _ x: Int, _ y: Int) throws -> [Int] {
    let source = try XCTUnwrap(image.cgImage)
    let crop = try XCTUnwrap(source.cropping(to: CGRect(x: x, y: y, width: 1, height: 1)))
    var bytes = [UInt8](repeating: 0, count: 4)
    let space = try XCTUnwrap(CGColorSpace(name: CGColorSpace.sRGB))
    let context = try XCTUnwrap(
        CGContext(
            data: &bytes, width: 1, height: 1, bitsPerComponent: 8, bytesPerRow: 4, space: space,
            bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue))
    context.draw(crop, in: CGRect(x: 0, y: 0, width: 1, height: 1))
    return bytes.prefix(3).map { Int($0) }
}

final class LuxThemeFocusTests: XCTestCase {
    @MainActor
    func testEveryTelevisionLayoutDrawsControlsInFocusGraphOrder() async throws {
        let fixture = try XCTUnwrap(Bundle.module.url(forResource: "h264_high_bframes", withExtension: "mp4"))
        let server = try ClipServer(clip: Data(contentsOf: fixture))
        let address = try await server.start()
        defer { server.stop() }

        for theme in officialThemes {
            let (player, model) = try televisionModel(theme: theme)
            defer { try? player.close() }
            try await player.load(address)
            let deadline = ContinuousClock.now + .seconds(30)
            while model.viewModel.control(named: "play_pause")?.enabled != true
                || model.viewModel.control(named: "seek_bar")?.enabled != true {
                guard ContinuousClock.now < deadline else { return XCTFail("\(theme) did not become ready") }
                try await Task.sleep(for: .milliseconds(20))
            }
            model.send(.showControls)
            model.send(.focusChrome)

            let lines = drawnLines(model)
            XCTAssertEqual(
                Set(lines.joined()), Set(model.viewModel.controls.items.filter(\.isFocusTarget).map(\.name)), theme)
            for (index, line) in lines.enumerated() {
                let buttons = line.filter { $0 != "seek_bar" }
                if let first = buttons.first {
                    try focus(first, in: model)
                    for name in buttons.dropFirst() {
                        model.send(.navigate(.right))
                        XCTAssertEqual(model.viewModel.focus.target, name, theme)
                    }
                }
                let start = try XCTUnwrap(line.first)
                if index > 0 {
                    try focus(start, in: model)
                    model.send(.navigate(.up))
                    XCTAssertTrue(lines[index - 1].contains(model.viewModel.focus.target ?? ""), "\(theme) up \(start)")
                }
                if index + 1 < lines.count {
                    try focus(start, in: model)
                    model.send(.navigate(.down))
                    XCTAssertTrue(lines[index + 1].contains(model.viewModel.focus.target ?? ""), "\(theme) down \(start)")
                }
            }
        }
    }

    @MainActor
    func testAProgressBarSharingARowTakesItsOwnLine() throws {
        let (classicPlayer, classic) = try televisionModel(theme: "cat.lux.theme.classic")
        let (inlinePlayer, inline) = try televisionModel(theme: "cat.lux.theme.inline")

        for row in try XCTUnwrap(classic.viewModel.layout.region("bottom")).rows {
            XCTAssertEqual(row.progressLines, [row])
        }
        let shared = try XCTUnwrap(inline.viewModel.layout.region("bottom")?.rows.first)
        let lines = shared.progressLines
        XCTAssertEqual(lines.count, 2)
        XCTAssertEqual(lines.first?.map(\.item), ["progress"])
        XCTAssertEqual(lines.last?.count, shared.count)
        XCTAssertFalse(lines.last?.contains { $0.item == "progress" } ?? true)
        withExtendedLifetime((classicPlayer, inlinePlayer)) {}
    }

    @MainActor
    func testTheFocusRingStandsOutInEveryOfficialThemeAndContext() throws {
        for theme in officialThemes {
            let (player, model) = try televisionModel(theme: theme)
            for scheme in [LuxUIContexts.Scheme.dark, .light] {
                for highContrast in [false, true] {
                    model.report(contexts: LuxUIContexts(scheme: scheme, highContrast: highContrast, density: .tv))
                    let resolved = model.viewModel.theme
                    let ring = try XCTUnwrap(resolved.color(.playerFocusRing))
                    for surface in [ThemeTokenId.colorSurfaceBase, .colorSurfaceElevated] {
                        let background = try XCTUnwrap(resolved.color(surface))
                        XCTAssertGreaterThanOrEqual(
                            contrast(ring, background), 3,
                            "\(theme) \(scheme) high=\(highContrast) \(surface.rawValue)")
                    }
                }
            }
            withExtendedLifetime(player) {}
        }
    }

    @MainActor
    func testTheFocusRingSurroundsAFocusedControlBetweenTwoBandsOfSurface() throws {
        var overrides = DesignTokens.Overrides()
        overrides.lux_token_color_ssurface_sbase = solid(red: 0, green: 0, blue: 1)
        overrides.lux_token_player_sfocus_sring = solid(red: 1, green: 0, blue: 0)
        let theme = LuxUITheme(
            context: LuxUITheme.context(colorScheme: .dark, contrast: .standard, reduceMotion: false, density: .tv),
            overrides: overrides)
        let width = Int(theme.focusRingWidth)
        let inset = 40

        func picture(focused: Bool) throws -> UIImage {
            let renderer = ImageRenderer(
                content: Color.black
                    .frame(width: 80, height: 80)
                    .modifier(LuxUIFocusIndicator(isFocused: focused, theme: theme))
                    .frame(width: CGFloat(80 + 2 * inset), height: CGFloat(80 + 2 * inset))
                    .background(Color.white))
            renderer.scale = 1
            return try XCTUnwrap(renderer.uiImage)
        }

        let focused = try picture(focused: true)
        let middle = inset + 40
        XCTAssertEqual(try channels(focused, inset - width / 2, middle), [255, 0, 0])
        XCTAssertEqual(try channels(focused, inset - width - width / 2, middle), [0, 0, 255])
        XCTAssertEqual(try channels(focused, inset + width / 2, middle), [0, 0, 255])
        XCTAssertEqual(try channels(focused, middle, middle), [0, 0, 0])
        XCTAssertEqual(try channels(focused, inset - 2 * width - 2, middle), [255, 255, 255])

        let plain = try picture(focused: false)
        XCTAssertEqual(try channels(plain, inset - width / 2, middle), [255, 255, 255])
    }

    @MainActor
    func testAFocusedButtonTakesTheFocusFillUnlessItIsPressedOrDisabled() throws {
        let (player, model) = try televisionModel(theme: "cat.lux.theme.classic")
        let marker = solid(red: 1, green: 0, blue: 1)
        var overrides = DesignTokens.Overrides()
        overrides.lux_token_player_sbutton_sbackground_sfocus = marker
        overrides.lux_token_player_sbutton_sforeground_sfocus = marker
        let theme = LuxUITheme(
            context: LuxUITheme.context(colorScheme: .dark, contrast: .standard, reduceMotion: false, density: .tv),
            overrides: overrides,
            resolved: model.viewModel.theme,
            inheritedFont: nil)

        XCTAssertEqual(theme.buttonBackground(enabled: true, pressed: false, focused: true), marker.luxColor)
        XCTAssertEqual(theme.buttonForeground(enabled: true, pressed: false, focused: true), marker.luxColor)
        for (enabled, pressed, focused) in [(true, false, false), (true, true, true), (false, false, true)] {
            XCTAssertNotEqual(
                theme.buttonBackground(enabled: enabled, pressed: pressed, focused: focused), marker.luxColor)
            XCTAssertNotEqual(
                theme.buttonForeground(enabled: enabled, pressed: pressed, focused: focused), marker.luxColor)
        }
        withExtendedLifetime(player) {}
    }

    @MainActor
    func testTheDefaultLayoutAndDensityFollowThePlatform() throws {
        let television = UIDevice.current.userInterfaceIdiom == .tv
        XCTAssertEqual(LuxUILayout.platformDefault, television ? .tv : .desktop)
        XCTAssertEqual(DesignTokens.Density.platformDefault, television ? .tv : .phone)

        let player = try LuxPlayer()
        let model = LuxUIModel(ui: try LuxUI(player: player))
        XCTAssertEqual(model.viewModel.layout.name, "two_row" + (television ? "_tv" : ""))
        XCTAssertEqual(LuxPlayerView(player: player, model: model).density, .platformDefault)
        withExtendedLifetime(player) {}
    }
}
