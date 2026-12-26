import LuxConsumer
@testable import LuxPlayerUI
import SwiftUI
import XCTest

#if os(iOS)
final class LuxUISurfaceTapTests: XCTestCase {
    func testNearbyTapsMustStayOnTheSameHalfOfTheSurface() {
        let start = ContinuousClock.now
        let first = LuxUISurfaceTap(point: CGPoint(x: 194, y: 100), width: 390, time: start)
        let second = start.advanced(by: .milliseconds(100))
        XCTAssertFalse(LuxUISurfaceTap(point: CGPoint(x: 196, y: 100), width: 390, time: second).matches(first))
        XCTAssertTrue(LuxUISurfaceTap(point: CGPoint(x: 193, y: 100), width: 390, time: second).matches(first))
        XCTAssertFalse(LuxUISurfaceTap(point: CGPoint(x: 144, y: 100), width: 390, time: second).matches(first))
        let late = start.advanced(by: .milliseconds(301))
        XCTAssertFalse(LuxUISurfaceTap(point: first.point, width: 390, time: late).matches(first))
    }
}
#endif

final class LuxUIMessagesTests: XCTestCase {
    private func messages(_ identifier: String) -> LuxUIMessages {
        LuxUIMessages(locale: Locale(identifier: identifier))
    }

    func testEnglishPluralChoosesBetweenOneAndOther() {
        let english = messages("en")
        XCTAssertEqual(english.string(for: "ad.countdown", args: ["seconds": .integer(1)]), "Skip in 1 second")
        XCTAssertEqual(english.string(for: "ad.countdown", args: ["seconds": .integer(5)]), "Skip in 5 seconds")
        XCTAssertEqual(english.string(for: "ad.countdown", args: ["seconds": .integer(0)]), "Skip in 0 seconds")
    }

    func testRussianPluralUsesFourCategories() {
        let russian = messages("ru")
        XCTAssertEqual(
            russian.string(for: "ad.countdown", args: ["seconds": .integer(1)]), "Пропустить через 1 секунду")
        XCTAssertEqual(
            russian.string(for: "ad.countdown", args: ["seconds": .integer(3)]), "Пропустить через 3 секунды")
        XCTAssertEqual(
            russian.string(for: "ad.countdown", args: ["seconds": .integer(5)]), "Пропустить через 5 секунд")
        XCTAssertEqual(
            russian.string(for: "ad.countdown", args: ["seconds": .integer(11)]), "Пропустить через 11 секунд")
        XCTAssertEqual(
            russian.string(for: "ad.countdown", args: ["seconds": .integer(21)]), "Пропустить через 21 секунду")
        XCTAssertEqual(
            russian.string(for: "ad.countdown", args: ["seconds": .number(1.5)]), "Пропустить через 1.5 секунды")
    }

    func testSelectFallsBackToOther() {
        let english = messages("en")
        XCTAssertEqual(
            english.string(for: "error.message", args: ["category": .string("network"), "code": .integer(12)]),
            "Network error 12.")
        XCTAssertEqual(
            english.string(for: "error.message", args: ["category": .string("unheard"), "code": .integer(7)]),
            "Playback stopped. Error 7.")
        XCTAssertEqual(english.string(for: "error.message", args: ["code": .integer(7)]), "Playback stopped. Error 7.")
    }

    func testPlainArgumentsAreSubstituted() {
        XCTAssertEqual(
            messages("en").string(for: "ad.pod_position", args: ["index": .integer(2), "count": .integer(3)]),
            "Ad 2 of 3")
        XCTAssertEqual(messages("en").string(for: "ad.pod_position"), "Ad  of ")
    }

    func testUnknownKeysAndLocalesFallBack() {
        XCTAssertEqual(messages("en").string(for: "no.such.key"), "no.such.key")
        XCTAssertEqual(messages("de").string(for: "control.play"), "Play")
        XCTAssertEqual(messages("de").language, "en")
        XCTAssertEqual(messages("ru").string(for: "control.play"), "Воспроизвести")
    }

    func testPseudoLocaleAndDirection() {
        XCTAssertTrue(messages("en-XA").string(for: "control.play").hasPrefix("["))
        XCTAssertFalse(messages("en").isRightToLeft)
        XCTAssertTrue(messages("ar-XB").isRightToLeft)
    }

    func testArabicAndHebrewKeepTheirDirectionWhenLabelsFallBackToEnglish() {
        for identifier in ["ar-EG", "he-IL"] {
            let catalogue = messages(identifier)
            XCTAssertEqual(catalogue.string(for: "control.play"), "Play")
            XCTAssertTrue(catalogue.isRightToLeft)
        }
        XCTAssertFalse(messages("ar-Latn").isRightToLeft)
    }

    func testTextValueUsesItsKeyAndArguments() {
        let text = LuxUIText(key: "ad.pod_position", args: ["index": .integer(1), "count": .integer(4)])
        XCTAssertEqual(messages("en").string(for: text), "Ad 1 of 4")
    }
}

final class LuxUIViewModelTests: XCTestCase {
    private func decode<T: Decodable>(_ type: T.Type, _ json: String) throws -> T {
        try JSONDecoder().decode(type, from: Data(json.utf8))
    }

    func testSeekBarExtrapolatesThePlayheadAndClampsToTheDuration() throws {
        let seek = try decode(
            LuxUISeekBar.self,
            """
            {"version":3,"playhead":{"position_us":10000000,"rate":2.0,"anchor_us":1000},
             "duration_us":60000000,"duration_known":true,"live":false,"at_live_edge":false,
             "window_us":[0,60000000],"buffered_us":[[0,30000000]],"ad_markers":[],"scrub":null}
            """)
        XCTAssertEqual(seek.positionMicroseconds(at: 1000), 10_000_000)
        XCTAssertEqual(seek.positionMicroseconds(at: 1_001_000), 12_000_000)
        XCTAssertEqual(seek.positionMicroseconds(at: 900_000_000), 60_000_000)
        XCTAssertEqual(seek.positionMicroseconds(at: 0), 10_000_000)
        XCTAssertEqual(seek.fraction, 10.0 / 60.0, accuracy: 1e-9)
        XCTAssertEqual(seek.bufferedMicroseconds, [[0, 30_000_000]])
    }

    func testScrubOverridesThePlayhead() throws {
        let seek = try decode(
            LuxUISeekBar.self,
            """
            {"version":4,"playhead":{"position_us":0,"rate":1.0,"anchor_us":0},
             "duration_us":100,"duration_known":true,"live":false,"at_live_edge":false,
             "window_us":[0,100],"buffered_us":[],"ad_markers":[],
             "scrub":{"fraction":0.5,"position_us":50}}
            """)
        XCTAssertEqual(seek.positionMicroseconds(at: 999), 50)
        XCTAssertEqual(seek.fraction, 0.5, accuracy: 1e-9)
    }

    func testUnknownDurationGivesAZeroFraction() throws {
        let seek = try decode(
            LuxUISeekBar.self,
            """
            {"version":1,"playhead":{"position_us":5,"rate":1.0,"anchor_us":0},
             "duration_us":0,"duration_known":false,"live":true,"at_live_edge":true,
             "window_us":[0,10],"buffered_us":[],"ad_markers":[],"scrub":null}
            """)
        XCTAssertEqual(seek.fraction, 0)
        XCTAssertTrue(seek.live)
    }

    func testMenuNavigationFollowsThePath() throws {
        let menu = try decode(
            LuxUIMenu.self,
            """
            {"version":1,"open":true,"path":[1],"highlighted":0,
             "root":{"id":"root","label_key":"control.settings","kind":"submenu","selected":false,"children":[
               {"id":"a","label_key":"menu.audio","kind":"submenu","selected":false,"children":[]},
               {"id":"q","label_key":"menu.quality","kind":"submenu","selected":false,"children":[
                 {"id":"q.auto","label_key":"menu.quality.auto","kind":"choice","selected":true,"children":[]}]}]}}
            """)
        XCTAssertEqual(menu.currentLevel?.id, "q")
        XCTAssertEqual(menu.currentLevel?.children.first?.selected, true)
        let outside = LuxUIMenu(version: 1, open: true, path: [9], highlighted: 0, root: menu.root)
        XCTAssertNil(outside.currentLevel)
    }

    func testTextArgumentsDecodeEachJSONType() throws {
        let text = try decode(
            LuxUIText.self, #"{"key":"k","args":{"a":3,"b":1.5,"c":"x"}}"#)
        XCTAssertEqual(text.args["a"], .integer(3))
        XCTAssertEqual(text.args["b"], .number(1.5))
        XCTAssertEqual(text.args["c"], .string("x"))
    }

    func testModesDecodeAdAndPictureInPictureState() throws {
        let modes = try decode(
            LuxUIModes.self,
            """
            {"version":2,"phase":"playing","spinner":false,"error":{"code":4001,"retryable":true},
             "chrome_visible":true,
             "ad":{"active":true,"owner":"ui","skip":"waiting","phase":"playing","provider_owns_skip":false,
                   "show_countdown":true,"show_pod_position":true,"countdown_seconds":4,"pod_index":1,"pod_size":2},
             "presentation":"fullscreen",
             "pip":{"suspended":false,"held":true,"restore":"inline","captions_mirrored":true},
             "layout":"tv","rtl":true}
            """)
        XCTAssertEqual(modes.error?.code, 4001)
        XCTAssertEqual(modes.error?.retryable, true)
        XCTAssertTrue(modes.ad.active)
        XCTAssertEqual(modes.ad.countdownSeconds, 4)
        XCTAssertTrue(modes.pip.held)
        XCTAssertTrue(modes.rtl)
        XCTAssertFalse(modes.controlBarRightToLeft)
    }
}

final class LuxUIModelTests: XCTestCase {
    @MainActor
    private func makeModel() throws -> (LuxPlayer, LuxUI, LuxUIModel) {
        let player = try LuxPlayer()
        let ui = try LuxUI(player: player, layout: .mobile)
        let model = LuxUIModel(ui: ui, messages: LuxUIMessages(locale: Locale(identifier: "en")))
        return (player, ui, model)
    }

    @MainActor
    func testTheModelLoadsEverySectionOnCreation() throws {
        let (player, _, model) = try makeModel()
        XCTAssertFalse(model.viewModel.controls.items.isEmpty)
        XCTAssertNotNil(model.viewModel.control(named: "play_pause"))
        XCTAssertEqual(model.viewModel.modes.layout, "mobile")
        XCTAssertGreaterThan(model.viewModel.controls.version, 0)
        withExtendedLifetime(player) {}
    }

    @MainActor
    func testIntentsReachTheMachineAndEffectsReachTheHandler() throws {
        let (player, _, model) = try makeModel()
        var received: [LuxUIEffect] = []
        model.effectHandler = { received.append($0) }
        model.send(.toggleFullscreen)
        XCTAssertEqual(received, [.requestPresentation(.fullscreen)])
        model.notifyPresentation(.fullscreen)
        XCTAssertEqual(model.viewModel.modes.presentation, "fullscreen")
        model.send(.toggleFullscreen)
        XCTAssertEqual(received.last, .requestPresentation(.inline))
        XCTAssertNil(model.failure)
        withExtendedLifetime(player) {}
    }

    @MainActor
    func testSectionsAreReloadedWhenTheyChange() throws {
        let (player, _, model) = try makeModel()
        let before = model.viewModel.menu.version
        model.send(.openMenu)
        XCTAssertTrue(model.viewModel.menu.open)
        XCTAssertGreaterThan(model.viewModel.menu.version, before)
        model.send(.menuBack)
        XCTAssertFalse(model.viewModel.menu.open)
        withExtendedLifetime(player) {}
    }

    @MainActor
    func testFailuresAreReportedWithoutCrashing() throws {
        let (player, ui, model) = try makeModel()
        ui.close()
        model.send(.play)
        XCTAssertEqual(model.failure, .invalidHandle)
        withExtendedLifetime(player) {}
    }

    @MainActor
    func testKeysReportWhetherTheMachineHandledThem() throws {
        let (player, _, model) = try makeModel()
        XCTAssertFalse(model.sendKey("NoSuchKey"))
        withExtendedLifetime(player) {}
    }

    #if os(iOS)
    @MainActor
    func testDoubleTapSeekUsesTheLiveDeviceListAndPictureHalf() throws {
        let (player, _, model) = try makeModel()
        XCTAssertEqual(model.doubleTapSeekIntent(fraction: 0.25, device: .phone), .seek(steps: -1))
        XCTAssertEqual(model.doubleTapSeekIntent(fraction: 0.75, device: .tablet), .seek(steps: 1))

        try player.setAppSetting("tablet", for: "ui.double_tap_seek.devices")
        XCTAssertNil(model.doubleTapSeekIntent(fraction: 0.25, device: .phone))
        XCTAssertEqual(model.doubleTapSeekIntent(fraction: 0.75, device: .tablet), .seek(steps: 1))
        try player.setAppSetting("phone,desktop", for: "ui.double_tap_seek.devices")
        XCTAssertEqual(model.doubleTapSeekIntent(fraction: 0.25, device: .phone), .seek(steps: -1))
        XCTAssertNil(model.doubleTapSeekIntent(fraction: 0.75, device: .tablet))
        try player.setAppSetting("", for: "ui.double_tap_seek.devices")
        XCTAssertNil(model.doubleTapSeekIntent(fraction: 0.75, device: .phone))
    }

    @MainActor
    func testDoubleTapSeekRespectsTheLegacySwitchAndMenu() throws {
        let (player, _, model) = try makeModel()
        try player.setSetting("false", for: "ui.double_tap_seek.enabled")
        XCTAssertNil(model.doubleTapSeekIntent(fraction: 0.25, device: .phone))
        try player.setSetting("true", for: "ui.double_tap_seek.enabled")
        model.send(.openMenu)
        XCTAssertNil(model.doubleTapSeekIntent(fraction: 0.25, device: .phone))
        model.send(.menuBack)
        XCTAssertEqual(model.doubleTapSeekIntent(fraction: 0.25, device: .phone), .seek(steps: -1))
    }
    #endif
}

final class LuxUIRenderingTests: XCTestCase {
    private struct ControlBar: View {
        let model: LuxUIModel
        @FocusState private var focus: String?

        var body: some View {
            let theme = LuxUITheme(context: LuxUITheme.context(
                colorScheme: .dark, contrast: .standard, reduceMotion: false, density: .phone))
            LuxUIControlBar(model: model, icons: nil, theme: theme,
                            remote: LuxRemoteController(target: model), focus: $focus)
        }
    }

    private struct Destination {
        let layout: LuxUILayout
        let density: DesignTokens.Density
        let size: CGSize

        @MainActor
        static var current: Destination {
            switch UIDevice.current.userInterfaceIdiom {
            case .tv:
                Destination(layout: .tv, density: .tv, size: CGSize(width: 960, height: 540))
            case .pad:
                Destination(layout: .mobile, density: .tablet, size: CGSize(width: 820, height: 620))
            default:
                Destination(layout: .mobile, density: .phone, size: CGSize(width: 390, height: 480))
            }
        }
    }

    @MainActor
    private func render<Content: View>(_ content: Content, size: CGSize) throws -> UIImage {
        let renderer = ImageRenderer(
            content: content.frame(width: size.width, height: size.height).background(Color.gray))
        renderer.scale = 1
        return try XCTUnwrap(renderer.uiImage)
    }

    private func distinctColours(_ cgImage: CGImage) -> Int {
        let width = cgImage.width
        let height = cgImage.height
        var pixels = [UInt8](repeating: 0, count: width * height * 4)
        let context = CGContext(
            data: &pixels, width: width, height: height, bitsPerComponent: 8, bytesPerRow: width * 4,
            space: CGColorSpaceCreateDeviceRGB(), bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)
        context?.draw(cgImage, in: CGRect(x: 0, y: 0, width: width, height: height))
        var colours = Set<UInt32>()
        for index in stride(from: 0, to: pixels.count, by: 4) {
            colours.insert(
                UInt32(pixels[index]) << 16 | UInt32(pixels[index + 1]) << 8 | UInt32(pixels[index + 2]))
        }
        return colours.count
    }

    private func edgeColumns(_ image: UIImage, inset: Int = 0) throws -> [Data] {
        let pixels = try XCTUnwrap(image.cgImage)
        return try [inset, pixels.width - 1 - inset].map { x in
            let column = try XCTUnwrap(pixels.cropping(to: CGRect(x: x, y: 0, width: 1, height: pixels.height)))
            return try XCTUnwrap(UIImage(cgImage: column).pngData())
        }
    }

    @MainActor
    private func controls(layout: LuxUILayout = .mobile, rightToLeft: Bool = false) throws -> LuxUIModel {
        let player = try LuxPlayer()
        let ui = try LuxUI(player: player, layout: layout, rightToLeft: rightToLeft)
        return LuxUIModel(ui: ui, messages: LuxUIMessages(locale: Locale(identifier: "en")))
    }

    @MainActor
    func testPlaybackGlyphsKeepTheirOrientationInBothDirections() throws {
        struct ButtonGlyph: View {
            let control: LuxUIControl
            let model: LuxUIModel
            let icons: LuxUIIcons
            @FocusState var focus: String?

            var body: some View {
                let theme = LuxUITheme(context: LuxUITheme.context(
                    colorScheme: .dark, contrast: .standard, reduceMotion: false, density: .phone))
                LuxUIControlView(control: control, model: model, icons: icons, theme: theme,
                                 remote: LuxRemoteController(target: model), focus: $focus)
            }
        }
        let model = try controls()
        let icons = try XCTUnwrap(LuxUIIcons(bundle: .module))
        let size = CGSize(width: 64, height: 64)
        for name in ["play", "seek_forward", "seek_back", "skip_ad"] {
            XCTAssertTrue(icons.contains("icon.\(name)"))
            let data = Data("""
                {"control_id":1,"name":"\(name)","kind":"button","role":"button","slot":"leading",
                 "visible":true,"enabled":true,"focusable":true,"label_key":"control.play","icon_token":"icon.\(name)"}
                """.utf8)
            let glyph = ButtonGlyph(control: try JSONDecoder().decode(LuxUIControl.self, from: data),
                                    model: model, icons: icons)
            let ltr = try render(glyph.environment(\.layoutDirection, .leftToRight), size: size)
            let rtl = try render(glyph.environment(\.layoutDirection, .rightToLeft), size: size)
            XCTAssertGreaterThan(distinctColours(try XCTUnwrap(ltr.cgImage)), 1)
            XCTAssertEqual(try XCTUnwrap(ltr.pngData()), try XCTUnwrap(rtl.pngData()), name)
        }
    }

    @MainActor
    func testPlayedRangeStartsAtTheEffectiveLeadingEdge() throws {
        let player = try LuxPlayer()
        let ui = try LuxUI(player: player, layout: .mobile, rightToLeft: true)
        let model = LuxUIModel(ui: ui)
        model.apply(LuxUIFrame(changedSections: [.controls, .seekBar], nowMicroseconds: 0, versions: [])) { section in
            if section == .controls {
                return Data("""
                    {"version":1,"items":[{"control_id":2,"name":"seek_bar","kind":"slider","role":"slider",
                     "slot":"progress","visible":true,"enabled":true,"focusable":true,
                     "label_key":"control.seek","icon_token":"icon.seek"}]}
                    """.utf8)
            }
            return Data("""
                {"version":1,"playhead":{"position_us":15000000,"rate":0,"anchor_us":0},
                 "duration_us":60000000,"duration_known":true,"live":false,"at_live_edge":false,
                 "window_us":[0,60000000],"buffered_us":[],"ad_markers":[],"scrub":null}
                """.utf8)
        }
        let bar = ControlBar(model: model)
        var modes = try XCTUnwrap(JSONSerialization.jsonObject(with: ui.sectionJSON(.modes)) as? [String: Any])
        func columns(mirrored: Bool) throws -> [Data] {
            modes["control_bar_rtl"] = mirrored
            let data = try JSONSerialization.data(withJSONObject: modes)
            model.apply(LuxUIFrame(changedSections: [.modes], nowMicroseconds: 0, versions: [])) { _ in data }
            let image = try render(bar, size: CGSize(width: 320, height: 64))
            return try edgeColumns(image, inset: 40)
        }
        let menusOnly = try columns(mirrored: false)
        let mirrored = try columns(mirrored: true)
        XCTAssertNotEqual(menusOnly.first, menusOnly.last)
        XCTAssertEqual(mirrored, Array(menusOnly.reversed()))
    }

    @MainActor
    func testNarrowControlBarWrapsAtTheLargestAccessibilityTextSize() throws {
        let bar = ControlBar(model: try controls()).dynamicTypeSize(.accessibility5)
        let narrowRenderer = ImageRenderer(content: bar)
        narrowRenderer.proposedSize = ProposedViewSize(width: 390, height: nil)
        let wideRenderer = ImageRenderer(content: bar)
        wideRenderer.proposedSize = ProposedViewSize(width: 2_000, height: nil)
        let narrow = try XCTUnwrap(narrowRenderer.uiImage)
        let wide = try XCTUnwrap(wideRenderer.uiImage)
        XCTAssertLessThanOrEqual(narrow.size.width, 390)
        XCTAssertGreaterThan(narrow.size.height, wide.size.height)
    }

    @MainActor
    private func renderOverlay(_ model: LuxUIModel, at destination: Destination, scheme: ColorScheme) throws -> UIImage {
        let icons = try XCTUnwrap(LuxUIIcons(bundle: .module))
        return try render(
            LuxPlayerControls(model: model, icons: icons, density: destination.density)
                .environment(\.colorScheme, scheme)
                .dynamicTypeSize(.accessibility5),
            size: destination.size)
    }

    @MainActor
    private func renderPlayback(
        _ model: LuxUIModel, icons: LuxUIIcons, at destination: Destination, scheme: ColorScheme
    ) throws -> UIImage {
        try render(
            ZStack {
                LinearGradient(colors: [.indigo, .teal], startPoint: .topLeading, endPoint: .bottomTrailing)
                LuxPlayerControls(model: model, icons: icons, density: destination.density)
            }
            .environment(\.colorScheme, scheme)
            .dynamicTypeSize(.accessibility5),
            size: destination.size)
    }

    @MainActor
    func testPlaybackAndScrubSnapshotsOverMediaAtTheLargestAccessibilityTextSize() throws {
        let destination = Destination.current
        let model = try controls(layout: destination.layout)
        let frame = LuxUIFrame(changedSections: [.controls, .seekBar], nowMicroseconds: 0, versions: [])
        let icons = try XCTUnwrap(LuxUIIcons(bundle: .module))
        XCTAssertTrue(icons.contains("icon.play"))
        XCTAssertTrue(icons.contains("icon.pause"))

        func updateTransport(playing: Bool, scrubbing: Bool, labelAction: String? = nil) {
            let action = playing ? "pause" : "play"
            let scrub = scrubbing ? #"{"fraction":0.75,"position_us":45000000}"# : "null"
            model.apply(frame) { section in
                switch section {
                case .controls:
                    Data("""
                        {"version":1,"items":[
                          {"control_id":2,"name":"seek_bar","kind":"slider","role":"slider","slot":"progress",
                           "visible":true,"enabled":true,"focusable":true,"label_key":"control.seek",
                           "icon_token":"icon.seek"},
                          {"control_id":1,"name":"play_pause","kind":"button","role":"button","slot":"leading",
                           "visible":true,"enabled":true,"focusable":true,"label_key":"control.\(labelAction ?? action)",
                           "icon_token":"icon.\(action)"}
                        ]}
                        """.utf8)
                default:
                    Data("""
                        {"version":1,"playhead":{"position_us":15000000,"rate":\(playing ? 1 : 0),"anchor_us":0},
                         "duration_us":60000000,"duration_known":true,"live":false,"at_live_edge":false,
                         "window_us":[0,60000000],"buffered_us":[[0,30000000]],"ad_markers":[],"scrub":\(scrub)}
                        """.utf8)
                }
            }
        }

        func capture(_ name: String, scheme: ColorScheme) throws -> Data {
            let image = try renderPlayback(model, icons: icons, at: destination, scheme: scheme)
            try attach(image, at: destination, scheme: scheme, name: name)
            return try XCTUnwrap(image.pngData())
        }

        for scheme in [ColorScheme.light, .dark] {
            updateTransport(playing: false, scrubbing: false)
            XCTAssertEqual(model.viewModel.control(named: "play_pause")?.iconToken, "icon.play")
            XCTAssertEqual(model.viewModel.seekBar.fraction, 0.25)
            let paused = try capture("paused", scheme: scheme)

            updateTransport(playing: true, scrubbing: false, labelAction: "play")
            let pauseGlyph = try renderPlayback(model, icons: icons, at: destination, scheme: scheme)
            XCTAssertNotEqual(try XCTUnwrap(pauseGlyph.pngData()), paused)

            updateTransport(playing: true, scrubbing: false)
            XCTAssertEqual(model.viewModel.control(named: "play_pause")?.iconToken, "icon.pause")
            let playing = try capture("playing", scheme: scheme)

            updateTransport(playing: true, scrubbing: true)
            XCTAssertEqual(model.viewModel.seekBar.fraction, 0.75)
            XCTAssertNotEqual(try capture("scrubbing", scheme: scheme), playing)
        }
    }

    @MainActor
    private func snapshot(_ model: LuxUIModel, at destination: Destination, scheme: ColorScheme, name: String) throws -> UIImage {
        let image = try renderOverlay(model, at: destination, scheme: scheme)
        try attach(image, at: destination, scheme: scheme, name: name)
        return image
    }

    private func attach(_ image: UIImage, at destination: Destination, scheme: ColorScheme, name: String) throws {
        XCTAssertEqual(image.size, destination.size)
        let attachment = XCTAttachment(data: try XCTUnwrap(image.pngData()), uniformTypeIdentifier: "public.png")
        attachment.name = "\(destination.density.rawValue)-\(name)-\(scheme == .dark ? "dark" : "light")"
        attachment.lifetime = .keepAlways
        add(attachment)
    }

    @MainActor
    func testOverlaySnapshotsAtTheLargestAccessibilityTextSize() throws {
        let destination = Destination.current
        let model = try controls(layout: destination.layout)
        let background = try XCTUnwrap(render(Color.clear, size: destination.size).pngData())

        XCTAssertTrue(model.viewModel.modes.chromeVisible)
        let chromeLight = try snapshot(model, at: destination, scheme: .light, name: "controls")
        let chromeDark = try snapshot(model, at: destination, scheme: .dark, name: "controls")
        let chromePixels = try XCTUnwrap(chromeLight.cgImage)
        let buttonAreaHeight = chromePixels.height / 4
        let buttonArea = try XCTUnwrap(chromePixels.cropping(to: CGRect(
            x: 0, y: chromePixels.height - buttonAreaHeight, width: chromePixels.width, height: buttonAreaHeight)))
        XCTAssertGreaterThan(distinctColours(buttonArea), 2)
        XCTAssertEqual(try edgeColumns(chromeLight), try edgeColumns(chromeDark))

        model.send(.openMenu)
        XCTAssertTrue(model.viewModel.menu.open)
        let menuLight = try snapshot(model, at: destination, scheme: .light, name: "menu")
        let menuDark = try snapshot(model, at: destination, scheme: .dark, name: "menu")
        XCTAssertNotEqual(menuLight.pngData(), chromeLight.pngData())
        XCTAssertNotEqual(menuDark.pngData(), chromeDark.pngData())
        XCTAssertNotEqual(menuLight.pngData(), menuDark.pngData())
        XCTAssertEqual(try edgeColumns(menuLight), try edgeColumns(chromeLight))
        XCTAssertEqual(try edgeColumns(menuDark), try edgeColumns(chromeDark))

        model.send(.menuBack)
        model.send(.hideControls)
        XCTAssertFalse(model.viewModel.menu.open)
        XCTAssertFalse(model.viewModel.modes.chromeVisible)
        let hiddenLight = try snapshot(model, at: destination, scheme: .light, name: "hidden")
        let hiddenDark = try snapshot(model, at: destination, scheme: .dark, name: "hidden")
        XCTAssertEqual(hiddenLight.pngData(), background)
        XCTAssertEqual(hiddenDark.pngData(), background)
    }

    @MainActor
    func testLongCaptionMenuScrollsWithinThePlayerAtTheLargestAccessibilityTextSize() throws {
        let destination = Destination.current
        let model = try controls(layout: destination.layout)
        let choices = (1...24).map { number in
            """
            {"id":"text:\(number)","label_key":"menu.literal",
             "label_args":{"text":"Caption track \(number) — English audio descriptions"},
             "kind":"choice","selected":\(number == 24),"children":[]}
            """
        }.joined(separator: ",")
        model.apply(LuxUIFrame(changedSections: [.menu], nowMicroseconds: 0, versions: [])) { _ in
            Data("""
                {"version":1,"open":true,"path":[0],"highlighted":0,
                 "root":{"id":"root","label_key":"control.settings","kind":"submenu","selected":false,"children":[
                   {"id":"captions","label_key":"menu.captions","kind":"submenu","selected":false,"children":[
                     {"id":"text:off","label_key":"menu.captions.off","kind":"choice","selected":false,"children":[]},
                     \(choices)]}]}}
                """.utf8)
        }
        XCTAssertEqual(model.viewModel.menu.currentLevel?.children.count, 25)

        func scrollView(in view: UIView) -> UIScrollView? {
            if let scroll = view as? UIScrollView { return scroll }
            return view.subviews.lazy.compactMap { scrollView(in: $0) }.first
        }

        let bounds = CGRect(origin: .zero, size: destination.size)
        let icons = try XCTUnwrap(LuxUIIcons(bundle: .module))
        for scheme in [ColorScheme.light, .dark] {
            let host = UIHostingController(rootView:
                LuxPlayerControls(model: model, icons: icons, density: destination.density)
                    .environment(\.colorScheme, scheme)
                    .dynamicTypeSize(.accessibility5)
                    .frame(width: bounds.width, height: bounds.height)
                    .background(Color.gray)
                    .ignoresSafeArea())
            let window = UIWindow(frame: bounds)
            window.rootViewController = host
            window.isHidden = false
            defer { window.isHidden = true }
            host.view.layoutIfNeeded()

            let scroll = try XCTUnwrap(scrollView(in: host.view))
            let viewport = scroll.convert(scroll.bounds, to: host.view)
            XCTAssertTrue(bounds.contains(viewport))
            XCTAssertGreaterThan(viewport.height, 0)
            XCTAssertGreaterThan(scroll.contentSize.height, viewport.height)
            XCTAssertEqual(scroll.contentOffset.y, -scroll.adjustedContentInset.top, accuracy: 1)

            let format = UIGraphicsImageRendererFormat()
            format.scale = 1
            let renderer = UIGraphicsImageRenderer(bounds: bounds, format: format)
            let start = renderer.image { host.view.layer.render(in: $0.cgContext) }
            try attach(start, at: destination, scheme: scheme, name: "captions-start")

            let endOffset = scroll.contentSize.height + scroll.adjustedContentInset.bottom - viewport.height
            scroll.setContentOffset(CGPoint(x: scroll.contentOffset.x, y: endOffset), animated: false)
            host.view.layoutIfNeeded()
            XCTAssertEqual(scroll.contentOffset.y, endOffset, accuracy: 1)
            let end = renderer.image { host.view.layer.render(in: $0.cgContext) }
            try attach(end, at: destination, scheme: scheme, name: "captions-end")
            XCTAssertNotEqual(try XCTUnwrap(start.pngData()), try XCTUnwrap(end.pngData()))
        }
    }

    @MainActor
    func testBufferingAndErrorSnapshotsAtTheLargestAccessibilityTextSize() throws {
        let destination = Destination.current
        let model = try controls(layout: destination.layout)
        let frame = LuxUIFrame(changedSections: [.modes], nowMicroseconds: 0, versions: [])

        func renderHosted(scheme: ColorScheme, name: String? = nil) throws -> UIImage {
            let bounds = CGRect(origin: .zero, size: destination.size)
            let icons = try XCTUnwrap(LuxUIIcons(bundle: .module))
            let host = UIHostingController(rootView:
                LuxPlayerControls(model: model, icons: icons, density: destination.density)
                    .environment(\.colorScheme, scheme)
                    .dynamicTypeSize(.accessibility5)
                    .frame(width: destination.size.width, height: destination.size.height)
                    .background(Color.gray)
                    .ignoresSafeArea())
            let window = UIWindow(frame: bounds)
            window.rootViewController = host
            window.isHidden = false
            defer { window.isHidden = true }
            host.view.layoutIfNeeded()
            let format = UIGraphicsImageRendererFormat()
            format.scale = 1
            let image = UIGraphicsImageRenderer(bounds: bounds, format: format).image { context in
                host.view.layer.render(in: context.cgContext)
            }
            if let name {
                try attach(image, at: destination, scheme: scheme, name: name)
            }
            return image
        }

        func updateModes(phase: String, spinner: Bool, error: String, chromeVisible: Bool = true) {
            model.apply(frame) { _ in
                Data("""
                    {"version":1,"phase":"\(phase)","spinner":\(spinner),"error":\(error),
                     "chrome_visible":\(chromeVisible),
                     "ad":{"active":false,"owner":"ui","skip":"not_skippable","phase":"loading",
                           "provider_owns_skip":false,"show_countdown":false,"show_pod_position":false,
                           "countdown_seconds":0,"pod_index":0,"pod_size":0},
                     "presentation":"inline",
                     "pip":{"suspended":false,"held":false,"restore":"inline","captions_mirrored":false},
                     "layout":"\(destination.layout == .tv ? "tv" : "mobile")","rtl":false}
                    """.utf8)
            }
        }

        let controlsLight = try renderHosted(scheme: .light)
        let controlsDark = try renderHosted(scheme: .dark)
        updateModes(phase: "buffering", spinner: true, error: "null")
        XCTAssertTrue(model.viewModel.modes.spinner)
        XCTAssertTrue(model.viewModel.modes.chromeVisible)
        let bufferingLight = try renderHosted(scheme: .light, name: "buffering")
        let bufferingDark = try renderHosted(scheme: .dark, name: "buffering")
        XCTAssertNotEqual(bufferingLight.pngData(), controlsLight.pngData())
        XCTAssertNotEqual(bufferingDark.pngData(), controlsDark.pngData())
        let lightEdges = try edgeColumns(controlsLight)
        let darkEdges = try edgeColumns(controlsDark)
        XCTAssertEqual(try edgeColumns(bufferingLight), lightEdges)
        XCTAssertEqual(try edgeColumns(bufferingDark), darkEdges)

        let error = #"{"code":1006,"retryable":false}"#
        updateModes(phase: "error", spinner: false, error: error)
        XCTAssertFalse(model.viewModel.modes.spinner)
        XCTAssertEqual(model.viewModel.modes.error?.code, 1006)
        let errorLight = try renderHosted(scheme: .light, name: "error")
        let errorDark = try renderHosted(scheme: .dark, name: "error")
        XCTAssertNotEqual(errorLight.pngData(), controlsLight.pngData())
        XCTAssertNotEqual(errorDark.pngData(), controlsDark.pngData())
        XCTAssertNotEqual(errorLight.pngData(), bufferingLight.pngData())
        XCTAssertNotEqual(errorDark.pngData(), bufferingDark.pngData())
        XCTAssertNotEqual(errorLight.pngData(), errorDark.pngData())
        XCTAssertEqual(try edgeColumns(errorLight), lightEdges)
        XCTAssertEqual(try edgeColumns(errorDark), darkEdges)

        func centrePixels(_ image: UIImage) throws -> Data {
            let pixels = try XCTUnwrap(image.cgImage)
            let centre = CGRect(x: pixels.width * 3 / 8, y: pixels.height * 3 / 8,
                                width: pixels.width / 4, height: pixels.height / 4)
            let crop = try XCTUnwrap(pixels.cropping(to: centre))
            return try XCTUnwrap(UIImage(cgImage: crop).pngData())
        }

        updateModes(phase: "error", spinner: false, error: error, chromeVisible: false)
        let errorAlone = try renderHosted(scheme: .dark)
        XCTAssertEqual(try centrePixels(errorDark), try centrePixels(errorAlone))
    }

    @MainActor
    func testTheMenuAndRightToLeftLayoutRender() throws {
        let leftToRight = try controls()
        let rightToLeft = try controls(rightToLeft: true)
        leftToRight.send(.openMenu)
        rightToLeft.send(.openMenu)
        XCTAssertTrue(leftToRight.viewModel.menu.open)
        XCTAssertTrue(rightToLeft.viewModel.menu.open)
        XCTAssertFalse(leftToRight.viewModel.modes.rtl)
        XCTAssertTrue(rightToLeft.viewModel.modes.rtl)
        let size = CGSize(width: 390, height: 400)
        let leftImage = try render(LuxPlayerControls(model: leftToRight), size: size)
        let rightImage = try render(LuxPlayerControls(model: rightToLeft), size: size)
        XCTAssertGreaterThan(distinctColours(try XCTUnwrap(rightImage.cgImage)), 2)
        XCTAssertNotEqual(try XCTUnwrap(leftImage.pngData()), try XCTUnwrap(rightImage.pngData()))
    }

    @MainActor
    func testATokenOverrideRestylesTheOverlay() throws {
        let model = try controls()
        var overrides = DesignTokens.Overrides()
        overrides.lux_token_color_ssurface_sscrim = DesignTokens.Color(
            colorSpace: .srgb, components: DesignTokens.Rgb(red: 1, green: 0, blue: 0), alpha: 1,
            srgb: DesignTokens.Rgb(red: 1, green: 0, blue: 0))
        let base = try render(LuxPlayerControls(model: model), size: CGSize(width: 390, height: 220))
        let restyled = try render(
            LuxPlayerControls(model: model, overrides: overrides), size: CGSize(width: 390, height: 220))
        XCTAssertNotEqual(base.pngData(), restyled.pngData())
    }
}
