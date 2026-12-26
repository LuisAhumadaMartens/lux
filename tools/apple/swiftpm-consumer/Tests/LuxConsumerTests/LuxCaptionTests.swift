import AVFoundation
import CoreText
import Lux
import LuxConsumer
import SwiftUI
import UIKit
import XCTest

@testable import LuxPlayerUI

private let goldenDocuments = [
    "cea608_pop_on", "cea608_roll_up_scrolled", "cea608_roll_up_two_rows", "webvtt_alignments",
    "webvtt_default", "webvtt_percent_line", "webvtt_scroll_up_region", "webvtt_snapped_lines",
    "webvtt_styled_runs", "webvtt_vertical", "webvtt_vertical_growing_right",
]

private func golden(_ name: String) throws -> LuxCaptionDocument {
    let url = try XCTUnwrap(Bundle.module.url(forResource: name, withExtension: "json"))
    return try LuxCaptionDocument.decode(Data(contentsOf: url))
}

private func styled(
    _ text: String, bold: Bool = false, fontSize: Double = 0, colour: String? = nil,
    background: String? = nil, fontFamily: String? = nil
) -> LuxCaptionDocument.Run {
    LuxCaptionDocument.Run(
        text: text, bold: bold, italic: false, underline: false, fontFamily: fontFamily, fontSize: fontSize,
        colour: colour, background: background)
}

private func axis(
    from: String = "start", anchor: String = "start", unit: String = "percent", offset: Double = 0,
    extent: Double? = nil
) -> LuxCaptionDocument.Axis {
    LuxCaptionDocument.Axis(from: from, anchor: anchor, unit: unit, offset: offset, extent: extent)
}

private let bottomCentre = LuxCaptionDocument.Box(
    horizontal: axis(anchor: "centre", offset: 50, extent: 100),
    vertical: axis(from: "end", anchor: "end", unit: "lines"))

private func cue(
    _ id: String = "1", region: String? = nil, writingMode: String = "horizontal", placement: String = "flow",
    box: LuxCaptionDocument.Box = bottomCentre, runs: [LuxCaptionDocument.Run] = [styled("Caption")],
    ruby: String? = nil, lineHeight: Double = 0, basis: Double = 0
) -> LuxCaptionDocument.Cue {
    LuxCaptionDocument.Cue(
        track: 0, id: id, region: region, writingMode: writingMode, direction: "ltr", textAlign: "centre",
        placement: placement, box: box, fadeInUs: 0, lineHeight: lineHeight, fontSizeBasisHeight: basis,
        runs: runs, ruby: ruby)
}

private func layout(offset: Double = 0) -> LuxCaptionLayout {
    LuxCaptionLayout(
        area: CGSize(width: 400, height: 200), lineHeight: 20, offsetPercent: offset)
}

private func frames(
    _ layout: LuxCaptionLayout, _ cues: [LuxCaptionDocument.Cue], size: CGSize = CGSize(width: 100, height: 20),
    flows: [LuxCaptionDocument.RegionFlow] = []
) -> [CGRect] {
    layout.place(cues, sizes: cues.map { _ in size }, flows: flows).map(\.frame)
}

final class LuxCaptionLayoutTests: XCTestCase {
    func testEveryProjectedDocumentDecodes() throws {
        for name in goldenDocuments {
            let document = try golden(name)
            XCTAssertFalse(document.cues.isEmpty, name)
            XCTAssertFalse(document.cues[0].runs.isEmpty, name)
        }
        XCTAssertEqual(try golden("webvtt_scroll_up_region").regionFlows.first?.scroll, true)
        XCTAssertEqual(try golden("webvtt_vertical").cues.first?.writingMode, "vertical_rl")
    }

    func testAnAutomaticCueSitsAtTheBottomCentre() throws {
        let cues = try golden("webvtt_default").cues
        XCTAssertEqual(frames(layout(), Array(cues.prefix(1))), [CGRect(x: 150, y: 180, width: 100, height: 20)])
    }

    func testLinePlacementsCountFromEitherEdge() {
        let fromTop = LuxCaptionDocument.Box(
            horizontal: axis(offset: 10), vertical: axis(unit: "lines", offset: 2))
        let fromBottom = LuxCaptionDocument.Box(
            horizontal: axis(anchor: "end", offset: 100),
            vertical: axis(from: "end", anchor: "end", unit: "lines", offset: 2))
        XCTAssertEqual(
            frames(layout(), [cue("1", box: fromTop), cue("2", box: fromBottom)]),
            [CGRect(x: 40, y: 40, width: 100, height: 20), CGRect(x: 300, y: 140, width: 100, height: 20)])
    }

    func testFlowCuesMoveApartAndFixedCuesStay() {
        XCTAssertEqual(frames(layout(), [cue("1"), cue("2")]).map(\.minY), [180, 160])
        XCTAssertEqual(
            frames(layout(), [cue("1", placement: "fixed"), cue("2", placement: "fixed")]).map(\.minY),
            [180, 180])
    }

    func testThePositionOffsetStaysInsideTheSafeArea() {
        XCTAssertEqual(frames(layout(offset: -10), [cue("1")]).map(\.minY), [160])
        XCTAssertEqual(frames(layout(offset: 10), [cue("1")]).map(\.minY), [180])
        XCTAssertEqual(frames(layout(offset: -60), [cue("1")]).map(\.minY), [180])
    }

    func testVerticalCuesMoveTheWayTheirLinesProgress() {
        let right = LuxCaptionDocument.Box(
            horizontal: axis(from: "end", anchor: "end", unit: "lines"),
            vertical: axis(anchor: "centre", offset: 50, extent: 100))
        let column = CGSize(width: 20, height: 100)
        XCTAssertEqual(
            frames(
                layout(),
                [cue("1", writingMode: "vertical_rl", box: right), cue("2", writingMode: "vertical_rl", box: right)],
                size: column
            ).map(\.minX), [380, 360])
    }

    func testRegionCuesStackFromTheBottomAndAreClipped() {
        let flow = LuxCaptionDocument.RegionFlow(
            track: 0, region: "r", x: 10, y: 50, width: 50, height: 25, scroll: true)
        let placements = layout().place(
            [cue("1", region: "r"), cue("2", region: "r")],
            sizes: [CGSize(width: 200, height: 20), CGSize(width: 200, height: 20)], flows: [flow])
        XCTAssertEqual(placements.map(\.frame.minY), [110, 130])
        XCTAssertEqual(placements.map(\.frame.width), [200, 200])
        XCTAssertEqual(placements[0].clip, CGRect(x: 40, y: 100, width: 200, height: 50))
    }

    func testNearestTranslationClearsTwoObstaclesAndPrefersUpOnATie() {
        let home = CGRect(x: 40, y: 40, width: 20, height: 20)
        let safe = CGRect(x: 0, y: 0, width: 100, height: 100)
        let badge = CGRect(x: 48, y: 48, width: 4, height: 4)
        XCTAssertEqual(LuxCaptionMotion.destination(home: home, safe: safe, occupied: [badge]), CGVector(dx: 0, dy: -12))
        let menu = CGRect(x: 50, y: 0, width: 50, height: 48)
        XCTAssertEqual(LuxCaptionMotion.destination(home: home, safe: safe, occupied: [badge, menu]),
                       CGVector(dx: -12, dy: 0))
        XCTAssertEqual(LuxCaptionMotion.destination(home: home, safe: safe, occupied: [safe]), .zero)
        XCTAssertEqual(LuxCaptionMotion.destination(home: home, safe: safe, occupied: [home.offsetBy(dx: 20, dy: 0)]), .zero)
    }

    func testBriefMenuDismissalKeepsTheOffsetAndReleaseEasesHome() {
        let home = CGRect(x: 40, y: 80, width: 20, height: 20)
        let safe = CGRect(x: 0, y: 0, width: 100, height: 100)
        let band = CGRect(x: 0, y: 85, width: 100, height: 15)
        var motion = LuxCaptionMotion()
        func at(_ time: Double, _ occupied: [CGRect]) -> CGFloat {
            motion.update(home: home, safe: safe, occupied: occupied, now: time, reducedMotion: false).dy
        }
        XCTAssertEqual(at(0, []), 0)
        XCTAssertEqual(at(1, [band]), 0)
        XCTAssertEqual(at(1.0675, [band]), -13.125, accuracy: 0.001)
        XCTAssertEqual(at(1.14, [band]), -15)
        XCTAssertEqual(at(2, []), -15)
        XCTAssertEqual(at(2.09, [band]), -15)
        XCTAssertEqual(at(3, []), -15)
        XCTAssertEqual(at(3.101, []), -15)
        XCTAssertEqual(at(3.1685, []), -1.875, accuracy: 0.001)
        XCTAssertEqual(at(3.25, []), 0)
    }

    func testAMoveThatNoCollisionForcesWaitsForTheHoldThenFollows() {
        let home = CGRect(x: 40, y: 40, width: 20, height: 20)
        let safe = CGRect(x: 0, y: 0, width: 100, height: 100)
        let menu = CGRect(x: 30, y: 20, width: 40, height: 35)
        var bar = CGRect(x: 0, y: 55, width: 100, height: 45)
        var motion = LuxCaptionMotion()
        func at(_ time: Double, _ occupied: [CGRect]) -> CGVector {
            motion.update(home: home, safe: safe, occupied: occupied, now: time, reducedMotion: false)
        }
        let beside = CGVector(dx: -30, dy: -5)
        XCTAssertEqual(at(0, [bar, menu]), beside)
        XCTAssertEqual(at(0.010, [bar]), beside)
        XCTAssertTrue(motion.active)
        XCTAssertEqual(at(0.060, [bar, menu]), beside)
        XCTAssertFalse(motion.active)
        XCTAssertEqual(at(0.070, [bar]), beside)
        XCTAssertEqual(at(0.169, [bar]), beside)
        XCTAssertEqual(motion.target, beside)
        XCTAssertEqual(at(0.171, [bar]), beside)
        XCTAssertEqual(motion.target, CGVector(dx: 0, dy: -5))
        bar.origin.y = 58
        _ = at(0.180, [bar])
        XCTAssertEqual(motion.target, CGVector(dx: 0, dy: -2))
        XCTAssertEqual(at(0.320, [bar]), CGVector(dx: 0, dy: -2))
        XCTAssertFalse(motion.active)
        bar.origin.y = 60
        XCTAssertEqual(at(0.410, [bar]), CGVector(dx: 0, dy: -2))
        XCTAssertEqual(at(0.509, [bar]), CGVector(dx: 0, dy: -2))
        _ = at(0.511, [bar])
        XCTAssertEqual(motion.target, .zero)
        XCTAssertEqual(at(0.650, [bar]), .zero)
    }

    func testTheSafeAreaInsetIsAPercentageOfEachSide() {
        let safe = LuxCaptionLayout.safeArea(in: CGRect(x: 0, y: 0, width: 400, height: 200), insetPercent: 5)
        XCTAssertEqual(safe, CGRect(x: 20, y: 10, width: 360, height: 180))
    }
}

@MainActor
final class LuxCaptionPaintTests: XCTestCase {
    private let style = LuxCaptionStyle(
        fontSize: 20,
        text: LuxCaptionColour(red: 1, green: 1, blue: 1, alpha: 1),
        window: LuxCaptionColour(red: 0, green: 0, blue: 0, alpha: 0.8))

    private func text(
        _ cue: LuxCaptionDocument.Cue,
        _ preferences: LuxCaptionDocument.Preferences = LuxCaptionDocument.Preferences()
    ) -> LuxCaptionText {
        LuxCaptionText(cue: cue, preferences: preferences, style: style, frameHeight: 200)
    }

    private func size(_ text: LuxCaptionText) -> CGSize {
        text.size(fitting: CGSize(width: 1000, height: 1000))
    }

    private func attribute(_ text: LuxCaptionText, _ name: CFString) -> Any? {
        text.string.attribute(NSAttributedString.Key(name as String), at: 0, effectiveRange: nil)
    }

    private func components(_ text: LuxCaptionText) throws -> [CGFloat] {
        let value = try XCTUnwrap(attribute(text, kCTForegroundColorAttributeName))
        return try XCTUnwrap((value as! CGColor).components)
    }

    private func font(_ text: LuxCaptionText) throws -> UIFont {
        try XCTUnwrap(text.string.attribute(.font, at: 0, effectiveRange: nil) as? UIFont)
    }

    func testAUsersFieldReplacesTheAuthorsAndNothingElse() throws {
        let authored = cue(runs: [styled("Red", bold: true, colour: "#ff0000ff")])
        XCTAssertEqual(try components(text(authored)), [1, 0, 0, 1])

        var colour = LuxCaptionDocument.Preferences()
        colour.textColor = "#00ff00"
        XCTAssertEqual(try components(text(authored, colour)), [0, 1, 0, 1])
        XCTAssertTrue(try font(text(authored, colour)).fontDescriptor.symbolicTraits.contains(.traitBold))

        var opacity = LuxCaptionDocument.Preferences()
        opacity.textOpacity = 0.5
        XCTAssertEqual(try components(text(authored, opacity)), [1, 0, 0, 0.5])
    }

    func testSizesFollowThePreferenceAndTheAuthoredBasis() throws {
        XCTAssertEqual(try font(text(cue())).pointSize, 20)
        var larger = LuxCaptionDocument.Preferences()
        larger.fontSizeScale = 2
        XCTAssertEqual(try font(text(cue(), larger)).pointSize, 40)
        XCTAssertGreaterThan(size(text(cue(), larger)).height, size(text(cue())).height)
        let authored = cue(runs: [styled("Sized", fontSize: 36)], basis: 360)
        XCTAssertEqual(try font(text(authored)).pointSize, 20)
    }

    func testFamiliesMapToSystemFonts() throws {
        var preferences = LuxCaptionDocument.Preferences()
        preferences.fontFamily = "monospace_sans"
        XCTAssertEqual(try font(text(cue(), preferences)).familyName, "Menlo")
        XCTAssertEqual(try font(text(cue(runs: [styled("A", fontFamily: "serif")]))).familyName, "Georgia")
        XCTAssertEqual(
            try font(text(cue(runs: [styled("A", fontFamily: "No Such Face")]))).familyName,
            UIFont.systemFont(ofSize: 20).familyName)
    }

    func testLinesBreaksVerticalWritingAndRubyChangeTheBox() {
        let one = size(text(cue(runs: [styled("Caption")])))
        let two = size(text(cue(runs: [styled("Caption\nCaption")])))
        XCTAssertEqual(two.height, one.height * 2, accuracy: 3)
        let vertical = size(text(cue(writingMode: "vertical_rl", runs: [styled("縦書きの字幕")])))
        XCTAssertGreaterThan(vertical.height, vertical.width * 2)
        let sideways = size(text(cue(writingMode: "vertical_rl", runs: [styled("Caption")])))
        XCTAssertEqual(sideways.height, one.width, accuracy: 3)
        XCTAssertEqual(sideways.width, one.height, accuracy: 3)
        XCTAssertNil(
            attribute(text(cue(writingMode: "vertical_rl", runs: [styled("Caption")])), kCTVerticalFormsAttributeName))
        XCTAssertNotNil(
            attribute(text(cue(writingMode: "vertical_rl", runs: [styled("縦")])), kCTVerticalFormsAttributeName))
        let plain = size(text(cue(runs: [styled("漢字")])))
        XCTAssertGreaterThan(size(text(cue(runs: [styled("漢字")], ruby: "かんじ"))).height, plain.height)
        XCTAssertEqual(size(text(cue(runs: []))), .zero)
    }

    private func overlay(_ document: LuxCaptionDocument, inset: CGFloat = 0) -> LuxCaptionOverlayView {
        let view = LuxCaptionOverlayView(
            context: DesignTokens.Context(
                scheme: .dark, contrast: .normal, density: .phone, motion: .full, dynamicRange: .sdr))
        view.frame = CGRect(x: 0, y: 0, width: 320, height: 180)
        view.bottomInset = inset
        view.show(document)
        return view
    }

    private func image(_ view: UIView) -> UIImage {
        let format = UIGraphicsImageRendererFormat()
        format.scale = 1
        format.opaque = false
        return UIGraphicsImageRenderer(bounds: view.bounds, format: format).image { context in
            view.layer.render(in: context.cgContext)
        }
    }

    private func paintedPixels(_ view: UIView, in rect: CGRect) throws -> (total: Int, bright: Int) {
        let picture = try XCTUnwrap(image(view).cgImage?.cropping(to: rect.integral))
        var pixels = [UInt8](repeating: 0, count: picture.width * picture.height * 4)
        let context = CGContext(
            data: &pixels, width: picture.width, height: picture.height, bitsPerComponent: 8,
            bytesPerRow: picture.width * 4, space: CGColorSpaceCreateDeviceRGB(),
            bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)
        context?.draw(picture, in: CGRect(x: 0, y: 0, width: picture.width, height: picture.height))
        var total = 0
        var bright = 0
        for index in stride(from: 0, to: pixels.count, by: 4) where pixels[index + 3] > 0 {
            total += 1
            if pixels[index] > 200, pixels[index + 1] > 200, pixels[index + 2] > 200 {
                bright += 1
            }
        }
        return (total, bright)
    }

    private func attach(_ view: UIView, name: String) {
        let attachment = XCTAttachment(image: image(view))
        attachment.name = name
        attachment.lifetime = .keepAlways
        add(attachment)
    }

    func testEveryProjectedDocumentPaintsInsideThePlayer() throws {
        for name in goldenDocuments {
            let document = try golden(name)
            let view = overlay(document)
            XCTAssertEqual(view.cueFrames.count, document.cues.count, name)
            let visible = view.cueFrames.values.filter { $0.height > 10 }
            XCTAssertFalse(visible.isEmpty, name)
            for frame in visible {
                XCTAssertTrue(view.bounds.insetBy(dx: -1, dy: -1).contains(frame), "\(name) \(frame)")
                XCTAssertGreaterThan(try paintedPixels(view, in: frame).bright, 0, name)
            }
            attach(view, name: "captions-\(name)")
        }
    }

    func testAuthoredRegionMovesTogetherOnlyWhenABadgeOverlaps() throws {
        let source = try golden("webvtt_scroll_up_region")
        let flow = try XCTUnwrap(source.regionFlows.first)
        let background = LuxCaptionDocument.RegionBackground(
            track: flow.track, region: flow.region, x: flow.x, y: flow.y, width: flow.width, height: flow.height,
            colour: "#ff0000ff")
        let document = LuxCaptionDocument(
            version: source.version, safeArea: source.safeArea, avoidControls: true, preferences: source.preferences,
            cues: source.cues, regionBackgrounds: [background], regionFlows: source.regionFlows)
        let view = overlay(document)
        let region = try XCTUnwrap(view.regionFrames[flow.key])
        view.restyle(context: DesignTokens.Context(
            scheme: .dark, contrast: .normal, density: .phone, motion: .reduced, dynamicRange: .sdr))
        let key = try XCTUnwrap(document.cues.last?.key)
        let home = try XCTUnwrap(view.cueFrames[key])
        view.occupied = [CGRect(x: 0, y: 0, width: 4, height: 4)]
        XCTAssertEqual(view.cueFrames[key], home)
        let badge = CGRect(x: home.midX - 2, y: home.maxY - 2, width: 4, height: 4)
        view.occupied = [badge]
        let raised = try XCTUnwrap(view.cueFrames[key])
        XCTAssertEqual(raised.midX, home.midX)
        XCTAssertEqual(raised.maxY, badge.minY, accuracy: 0.001)
        let movedRegion = try XCTUnwrap(view.regionFrames[flow.key])
        XCTAssertEqual(movedRegion.minY - region.minY, raised.minY - home.minY, accuracy: 0.001)
        let shown = view.cueFrames.values.filter { !$0.isEmpty }
        XCTAssertTrue(shown.allSatisfy { !LuxCaptionMotion.overlaps($0, badge) })
    }

    func testStandaloneInsetMovesAnOverlappingFixedCue() throws {
        let document = LuxCaptionDocument(
            version: 1, safeArea: LuxCaptionDocument.SafeArea(insetPercent: 0), avoidControls: true,
            preferences: LuxCaptionDocument.Preferences(), cues: [cue(placement: "fixed")],
            regionBackgrounds: [], regionFlows: [])
        let view = overlay(document, inset: 40)
        XCTAssertEqual(try XCTUnwrap(view.cueFrames["0:1"]).maxY, 140, accuracy: 0.001)
    }

    func testAControlCannotPushOneCaptionIntoAClearNeighbour() throws {
        let document = LuxCaptionDocument(
            version: 1, safeArea: LuxCaptionDocument.SafeArea(insetPercent: 0), avoidControls: true,
            preferences: LuxCaptionDocument.Preferences(), cues: [cue("lower"), cue("upper")],
            regionBackgrounds: [], regionFlows: [])
        let view = overlay(document)
        view.restyle(context: DesignTokens.Context(
            scheme: .dark, contrast: .normal, density: .phone, motion: .reduced, dynamicRange: .sdr))
        let lower = try XCTUnwrap(view.cueFrames["0:lower"])
        let upper = try XCTUnwrap(view.cueFrames["0:upper"])
        let band = CGRect(x: 0, y: lower.minY, width: view.bounds.width, height: lower.height)
        view.occupied = [band]
        XCTAssertEqual(view.cueFrames["0:upper"], upper)
        let moved = try XCTUnwrap(view.cueFrames["0:lower"])
        XCTAssertFalse(LuxCaptionMotion.overlaps(moved, upper))
        XCTAssertFalse(LuxCaptionMotion.overlaps(moved, band))
    }

    func testCaptionsMoveAboveTheControlsAndTurnOff() throws {
        let document = try golden("webvtt_default")
        let clear = try XCTUnwrap(overlay(document).cueFrames.values.first)
        let raised = try XCTUnwrap(overlay(document, inset: 80).cueFrames.values.first)
        XCTAssertGreaterThan(clear.maxY, 100)
        XCTAssertLessThanOrEqual(raised.maxY, 100.5)

        var preferences = document.preferences
        preferences.enabled = false
        let off = overlay(
            LuxCaptionDocument(
                version: 2, safeArea: document.safeArea, avoidControls: true, preferences: preferences,
                cues: document.cues, regionBackgrounds: [], regionFlows: []))
        XCTAssertTrue(off.cueFrames.isEmpty)
        XCTAssertEqual(try paintedPixels(off, in: off.bounds).total, 0)
    }

    private func centre(
        of view: UIView, matching: (UInt8, UInt8, UInt8) -> Bool
    ) throws -> CGPoint {
        let picture = try XCTUnwrap(image(view).cgImage)
        var pixels = [UInt8](repeating: 0, count: picture.width * picture.height * 4)
        let context = CGContext(
            data: &pixels, width: picture.width, height: picture.height, bitsPerComponent: 8,
            bytesPerRow: picture.width * 4, space: CGColorSpaceCreateDeviceRGB(),
            bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)
        context?.draw(picture, in: CGRect(x: 0, y: 0, width: picture.width, height: picture.height))
        var sum = CGPoint.zero
        var count = 0
        for index in stride(from: 0, to: pixels.count, by: 4)
        where pixels[index + 3] > 128 && matching(pixels[index], pixels[index + 1], pixels[index + 2]) {
            sum.x += CGFloat((index / 4) % picture.width)
            sum.y += CGFloat((index / 4) / picture.width)
            count += 1
        }
        XCTAssertGreaterThan(count, 0)
        return CGPoint(x: sum.x / CGFloat(max(count, 1)), y: sum.y / CGFloat(max(count, 1)))
    }

    func testADropShadowFallsDownAndToTheRight() throws {
        var preferences = LuxCaptionDocument.Preferences()
        preferences.backgroundOpacity = 0
        preferences.fontSizeScale = 3
        preferences.edgeStyle = "drop_shadow"
        let view = overlay(
            LuxCaptionDocument(
                version: 1, safeArea: LuxCaptionDocument.SafeArea(insetPercent: 0), avoidControls: false,
                preferences: preferences, cues: [cue(runs: [styled("HHHH", colour: "#00ff00ff")])],
                regionBackgrounds: [], regionFlows: []))
        attach(view, name: "captions-drop-shadow")
        let text = try centre(of: view) { red, green, _ in green > 200 && red < 80 }
        let shadow = try centre(of: view) { red, green, blue in red < 80 && green < 80 && blue < 80 }
        XCTAssertGreaterThan(shadow.x, text.x)
        XCTAssertGreaterThan(shadow.y, text.y)
    }

    func testTheSwiftUIViewsShareTheControlBarHeight() async throws {
        let player = try LuxPlayer()
        defer { try? player.close() }
        let model = LuxUIModel(ui: try LuxUI(player: player, layout: .mobile))
        model.send(.showControls)
        XCTAssertTrue(model.viewModel.modes.chromeVisible)
        let host = UIHostingController(
            rootView: ZStack {
                LuxVideoView(player: player, captionBottomInset: 40)
                LuxPlayerControls(model: model)
            })
        let window = UIWindow(frame: CGRect(x: 0, y: 0, width: 390, height: 480))
        window.rootViewController = host
        window.isHidden = false
        defer { window.isHidden = true }
        window.layoutIfNeeded()

        func video(in view: UIView) -> LuxVideoUIView? {
            view as? LuxVideoUIView ?? view.subviews.lazy.compactMap { video(in: $0) }.first
        }
        let deadline = ContinuousClock.now + .seconds(30)
        while model.controlBarHeight == 0 || video(in: host.view) == nil, ContinuousClock.now < deadline {
            try await Task.sleep(for: .milliseconds(20))
        }
        XCTAssertGreaterThan(model.controlBarHeight, 0)
        XCTAssertEqual(try XCTUnwrap(video(in: host.view)).captionBottomInset, 40)

        model.send(.hideControls)
        XCTAssertFalse(model.viewModel.modes.chromeVisible)
        while model.controlBarHeight > 0, ContinuousClock.now < deadline {
            try await Task.sleep(for: .milliseconds(20))
        }
        XCTAssertEqual(model.controlBarHeight, 0)
    }

    func testACueKeepsItsViewUntilItLeaves() throws {
        let document = try golden("webvtt_default")
        let view = overlay(document)
        let key = try XCTUnwrap(document.cues.first?.key)
        let first = try XCTUnwrap(view.cueView(for: key))
        view.show(document)
        XCTAssertTrue(view.cueView(for: key) === first)
        view.show(
            LuxCaptionDocument(
                version: 3, safeArea: document.safeArea, avoidControls: true, preferences: document.preferences,
                cues: [], regionBackgrounds: [], regionFlows: []))
        XCTAssertNil(view.cueView(for: key))
        XCTAssertNil(first.superview)
    }
}

@MainActor
final class LuxCaptionPlaybackTests: XCTestCase {
    private func wait(for condition: () -> Bool) async throws {
        let deadline = ContinuousClock.now + .seconds(30)
        while !condition() {
            if ContinuousClock.now > deadline {
                XCTFail("The captions did not reach the expected state")
                return
            }
            try await Task.sleep(for: .milliseconds(20))
        }
    }

    func testTheVideoViewPaintsAShowingCaptionTrack() async throws {
        let fixture = try XCTUnwrap(Bundle.module.url(forResource: "h264_high_bframes", withExtension: "mp4"))
        let server = try ClipServer(
            clip: Data(contentsOf: fixture),
            captions: Data("WEBVTT\n\n00:00.000 --> 10:00.000\nHello from Lux\n".utf8))
        let address = try await server.start()
        defer { server.stop() }
        let player = try LuxPlayer()
        defer { try? player.close() }
        let view = LuxVideoUIView(player: player)
        view.frame = CGRect(x: 0, y: 0, width: 320, height: 180)
        let captions = try XCTUnwrap(view.captions)
        XCTAssertFalse(captions.isPolling)

        try await player.load(address)
        let url = address.replacingOccurrences(of: "clip.mp4", with: "captions.vtt")
        var track: lux_track_handle = 0
        let empty: [CChar] = [0]
        let status = url.utf8CString.withUnsafeBufferPointer { bytes in
            lux_player_add_text_track_from_url(
                player.rawHandle, UInt32(LUX_TEXT_TRACK_CAPTIONS), bytes.baseAddress, bytes.count - 1,
                empty, 0, empty, 0, &track)
        }
        XCTAssertEqual(status, LUX_STATUS_OK)
        defer { _ = lux_text_track_release(track) }
        XCTAssertEqual(lux_text_track_set_mode(track, UInt32(LUX_TEXT_TRACK_SHOWING)), LUX_STATUS_OK)

        try await wait { captions.isPolling }
        func painted() -> Bool {
            captions.refresh()
            return captions.overlay?.document?.cues.first?.runs.first?.text == "Hello from Lux"
        }
        try await wait(for: painted)
        let overlay = try XCTUnwrap(captions.overlay)
        XCTAssertTrue(overlay.superview === view)
        XCTAssertEqual(overlay.frame, view.bounds)
        XCTAssertEqual(overlay.cueFrames.count, 1)
        XCTAssertTrue(view.layer.sublayers?.first is AVSampleBufferDisplayLayer)
        XCTAssertFalse(overlay.isHidden)
        view.captionsSuspended = true
        XCTAssertTrue(overlay.isHidden)

        XCTAssertEqual(lux_text_track_set_mode(track, UInt32(LUX_TEXT_TRACK_HIDDEN)), LUX_STATUS_OK)
        captions.refresh()
        XCTAssertNil(captions.overlay)
        XCTAssertNil(overlay.superview)

        XCTAssertEqual(lux_text_track_set_mode(track, UInt32(LUX_TEXT_TRACK_SHOWING)), LUX_STATUS_OK)
        try await wait(for: painted)
        XCTAssertNotNil(captions.overlay?.superview)
        XCTAssertEqual(captions.overlay?.isHidden, true)
        view.captionsSuspended = false
        XCTAssertEqual(captions.overlay?.isHidden, false)
        view.player = nil
        XCTAssertNil(view.captions)
        XCTAssertFalse(view.subviews.contains { $0 is LuxCaptionOverlayView })
    }
}
