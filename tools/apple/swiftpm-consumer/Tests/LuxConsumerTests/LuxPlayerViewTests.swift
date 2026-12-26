import LuxConsumer
@testable import LuxPlayerUI
import SwiftUI
import XCTest

@MainActor
private final class RecordingHost: LuxPresentationHost {
    var isFullscreen = false
    var requests: [LuxUIPresentation] = []

    func present(_ presentation: LuxUIPresentation) {
        requests.append(presentation)
    }
}

private struct AdProbe: UIViewRepresentable {
    static let identifier = "test.ad"

    func makeUIView(context: Context) -> UIView {
        let view = UIView()
        view.accessibilityIdentifier = Self.identifier
        return view
    }

    func updateUIView(_ view: UIView, context: Context) {}
}

@MainActor
private func descendants(of view: UIView) -> [UIView] {
    view.subviews.flatMap { [$0] + descendants(of: $0) }
}

final class LuxPresentationRoutingTests: XCTestCase {
    @MainActor
    private func makeModel() throws -> (LuxPlayer, LuxUIModel, RecordingHost) {
        let player = try LuxPlayer()
        let ui = try LuxUI(player: player, layout: .mobile)
        let model = LuxUIModel(ui: ui, messages: LuxUIMessages(locale: Locale(identifier: "en")))
        return (player, model, RecordingHost())
    }

    @MainActor
    func testTheHostPerformsFullscreenInsteadOfTheApp() throws {
        let (player, model, host) = try makeModel()
        var received: [LuxUIEffect] = []
        model.effectHandler = { received.append($0) }
        model.presentationHost = host
        model.send(.toggleFullscreen)
        XCTAssertEqual(host.requests, [.fullscreen])
        model.notifyPresentation(.fullscreen)
        model.send(.toggleFullscreen)
        XCTAssertEqual(host.requests, [.fullscreen, .inline])
        XCTAssertEqual(received, [])
        withExtendedLifetime(player) {}
    }

    @MainActor
    func testOtherEffectsStillReachTheApp() throws {
        let (player, model, host) = try makeModel()
        var received: [LuxUIEffect] = []
        model.effectHandler = { received.append($0) }
        model.presentationHost = host
        model.deliver(.requestPresentation(.pictureInPicture))
        model.deliver(.adPause)
        model.deliver(.backToApp)
        XCTAssertEqual(received, [.requestPresentation(.pictureInPicture), .adPause, .backToApp])
        XCTAssertEqual(host.requests, [])
        withExtendedLifetime(player) {}
    }

    @MainActor
    func testBackLeavesFullscreenBeforeItReachesTheApp() throws {
        let (player, model, host) = try makeModel()
        var received: [LuxUIEffect] = []
        model.effectHandler = { received.append($0) }
        model.presentationHost = host
        host.isFullscreen = true
        model.deliver(.backToApp)
        XCTAssertEqual(host.requests, [.inline])
        XCTAssertEqual(received, [])
        withExtendedLifetime(player) {}
    }

    @MainActor
    func testLeavingPictureInPictureAlsoReachesTheApp() throws {
        let (player, model, host) = try makeModel()
        var received: [LuxUIEffect] = []
        model.effectHandler = { received.append($0) }
        model.presentationHost = host
        model.notifyPresentation(.pictureInPicture)
        XCTAssertEqual(model.viewModel.modes.presentation, "picture_in_picture")
        received.removeAll()
        model.deliver(.requestPresentation(.inline))
        XCTAssertEqual(host.requests, [])
        model.deliver(.requestPresentation(.fullscreen))
        XCTAssertEqual(host.requests, [.fullscreen])
        host.isFullscreen = true
        model.deliver(.requestPresentation(.inline))
        XCTAssertEqual(host.requests, [.fullscreen, .inline])
        XCTAssertEqual(
            received,
            [.requestPresentation(.inline), .requestPresentation(.fullscreen), .requestPresentation(.inline)])
        withExtendedLifetime(player) {}
    }
}

final class LuxPlayerStageTests: XCTestCase {
    @MainActor
    private func makeStage(
        allowsPictureInPicture: Bool = false
    ) throws -> (LuxPlayer, LuxUIModel, LuxPlayerStage<AdProbe>) {
        let player = try LuxPlayer()
        let ui = try LuxUI(player: player, layout: .mobile)
        let model = LuxUIModel(ui: ui, messages: LuxUIMessages(locale: Locale(identifier: "en")))
        model.send(.showControls)
        let stage = LuxPlayerStage(
            player: player, model: model, icons: LuxUIIcons(bundle: .module), density: .tablet,
            overrides: DesignTokens.Overrides(), remote: nil, allowsPictureInPicture: allowsPictureInPicture,
            adLayer: AdProbe())
        return (player, model, stage)
    }

    @MainActor
    private func settle(_ view: UIView) {
        for _ in 0..<10 {
            view.setNeedsLayout()
            view.layoutIfNeeded()
            RunLoop.main.run(until: Date(timeIntervalSinceNow: 0.01))
        }
    }

    @MainActor
    private func assertMeasuresTheControlBar(
        _ model: LuxUIModel, file: StaticString = #filePath, line: UInt = #line
    ) {
        for _ in 0..<500 where model.controlBarHeight <= 0 {
            RunLoop.main.run(until: Date(timeIntervalSinceNow: 0.01))
        }
        XCTAssertGreaterThan(model.controlBarHeight, 0, file: file, line: line)
    }

    @MainActor
    private func video(in view: UIView) throws -> LuxVideoUIView {
        try XCTUnwrap(descendants(of: view).compactMap { $0 as? LuxVideoUIView }.first)
    }

    @MainActor
    func testPictureInPictureIsSetUpOnlyWhenTheAppAllowsIt() throws {
        for allowed in [false, true] {
            let (player, _, stage) = try makeStage(allowsPictureInPicture: allowed)
            let controller = LuxPlayerStageController(rootView: stage)
            let window = UIWindow(frame: CGRect(x: 0, y: 0, width: 390, height: 844))
            window.rootViewController = controller
            window.isHidden = false
            defer { window.isHidden = true }
            settle(controller.view)
            XCTAssertEqual(try video(in: controller.view).pictureInPicture != nil, allowed)
            withExtendedLifetime(player) {}
        }
    }

    @MainActor
    func testTheCaptionOverlayIsSuspendedWhileInPictureInPicture() throws {
        let (player, model, stage) = try makeStage()
        let controller = LuxPlayerStageController(rootView: stage)
        let window = UIWindow(frame: CGRect(x: 0, y: 0, width: 390, height: 844))
        window.rootViewController = controller
        window.isHidden = false
        defer { window.isHidden = true }
        settle(controller.view)
        let view = try video(in: controller.view)
        XCTAssertFalse(view.captionsSuspended)

        model.notifyPresentation(.pictureInPicture)
        settle(controller.view)
        XCTAssertTrue(view.captionsSuspended)

        model.notifyPresentation(.inline)
        settle(controller.view)
        XCTAssertFalse(view.captionsSuspended)
        withExtendedLifetime(player) {}
    }

    @MainActor
    func testStageMeasuresVisibleChromeAndThePaintedBadgeInsideItsOverlaySlot() throws {
        let (player, model, _) = try makeStage()
        let stage = LuxPlayerStage(
            player: player, model: model, icons: nil, density: .phone, overrides: DesignTokens.Overrides(),
            remote: nil, adLayer: VStack {
                Color.white.frame(width: 37, height: 19).luxCaptionObstacle()
                Spacer()
            })
        let controller = LuxPlayerStageController(rootView: stage)
        let window = UIWindow(frame: CGRect(x: 0, y: 0, width: 390, height: 480))
        window.rootViewController = controller
        window.isHidden = false
        defer { window.isHidden = true }
        settle(controller.view)
        let view = try video(in: controller.view)
        assertMeasuresTheControlBar(model)
        let badge = try XCTUnwrap(view.captionObstacles.first { $0.size == CGSize(width: 37, height: 19) })
        XCTAssertTrue(view.bounds.contains(badge))
        XCTAssertTrue(view.captionObstacles.contains { abs($0.height - model.controlBarHeight) < 1 })
        model.send(.hideControls)
        settle(controller.view)
        XCTAssertEqual(view.captionObstacles.count, 1)
        let remaining = try XCTUnwrap(view.captionObstacles.first)
        XCTAssertEqual(remaining.size, badge.size)
        XCTAssertEqual(remaining.minX, badge.minX, accuracy: 0.001)
        XCTAssertEqual(remaining.minY, badge.minY, accuracy: 0.001)
    }

    @MainActor
    func testResizingForMultitaskingKeepsTheVideoViewAndFillsThePlayer() throws {
        let (player, _, stage) = try makeStage()
        let controller = LuxPlayerStageController(rootView: stage)
        let window = UIWindow(frame: CGRect(x: 0, y: 0, width: 1194, height: 834))
        window.rootViewController = controller
        window.isHidden = false
        defer { window.isHidden = true }
        settle(controller.view)
        let first = try video(in: controller.view)
        for size in [CGSize(width: 320, height: 834), CGSize(width: 597, height: 834), CGSize(width: 1194, height: 834)] {
            window.frame = CGRect(origin: .zero, size: size)
            controller.view.frame = window.bounds
            settle(controller.view)
            let current = try video(in: controller.view)
            XCTAssertIdentical(current, first)
            XCTAssertEqual(current.convert(current.bounds, to: window), window.bounds, "\(size)")
        }
        withExtendedLifetime(player) {}
    }

    @MainActor
    func testMovingToAndFromTheFullscreenControllerKeepsTheSameViews() throws {
        let (player, model, stage) = try makeStage()
        let controller = LuxPlayerStageController(rootView: stage)
        let window = UIWindow(frame: CGRect(x: 0, y: 0, width: 390, height: 844))
        window.rootViewController = controller
        window.isHidden = false
        defer { window.isHidden = true }
        settle(controller.view)
        let inline = try video(in: controller.view)
        let ad = try XCTUnwrap(
            descendants(of: controller.view).first { $0.accessibilityIdentifier == AdProbe.identifier })
        assertMeasuresTheControlBar(model)
        let fullscreen = LuxFullscreenController()
        let landscape = UIWindow(frame: CGRect(x: 0, y: 0, width: 844, height: 390))
        landscape.rootViewController = fullscreen
        landscape.isHidden = false
        defer { landscape.isHidden = true }
        controller.adoptStage(into: fullscreen)
        settle(fullscreen.view)
        assertMeasuresTheControlBar(model)
        XCTAssertIdentical(try video(in: fullscreen.view), inline)
        XCTAssertTrue(ad.isDescendant(of: fullscreen.view))
        XCTAssertFalse(inline.isDescendant(of: controller.view))
        XCTAssertIdentical(controller.stage.parent, fullscreen)
        controller.adoptStage(into: controller)
        settle(controller.view)
        XCTAssertIdentical(try video(in: controller.view), inline)
        XCTAssertTrue(ad.isDescendant(of: controller.view))
        XCTAssertIdentical(controller.stage.parent, controller)
        assertMeasuresTheControlBar(model)
        withExtendedLifetime(player) {}
    }

    @MainActor
    func testAFullscreenRequestWithoutAWindowIsAnsweredAsInline() throws {
        let (player, model, stage) = try makeStage()
        let controller = LuxPlayerStageController(rootView: stage)
        controller.configure(model: model, orientation: .landscape)
        XCTAssertIdentical(model.presentationHost, controller)
        model.send(.toggleFullscreen)
        XCTAssertFalse(controller.isFullscreen)
        XCTAssertNil(controller.fullscreen)
        XCTAssertEqual(model.viewModel.modes.presentation, "inline")
        controller.tearDown()
        XCTAssertNil(model.presentationHost)
        withExtendedLifetime(player) {}
    }

    @MainActor
    private func pump(until condition: () -> Bool) {
        for _ in 0..<500 where !condition() {
            RunLoop.main.run(until: Date(timeIntervalSinceNow: 0.01))
        }
    }

    @MainActor
    func testARefusedPresentationKeepsTheStageInline() throws {
        let (player, model, stage) = try makeStage()
        let controller = LuxPlayerStageController(rootView: stage)
        controller.presentFullscreen = { _, _, _ in false }
        controller.configure(model: model, orientation: .unchanged)
        let window = UIWindow(frame: CGRect(x: 0, y: 0, width: 390, height: 844))
        window.rootViewController = controller
        window.isHidden = false
        defer { window.isHidden = true }
        settle(controller.view)
        model.send(.toggleFullscreen)
        XCTAssertFalse(controller.isFullscreen)
        XCTAssertNil(controller.fullscreen)
        XCTAssertIdentical(controller.stage.parent, controller)
        XCTAssertEqual(model.viewModel.modes.presentation, "inline")
        withExtendedLifetime(player) {}
    }

    @MainActor
    func testAModelSwappedInDuringFullscreenLearnsThePresentation() throws {
        let (player, model, stage) = try makeStage()
        let controller = LuxPlayerStageController(rootView: stage)
        let fullscreenWindow = UIWindow(frame: CGRect(x: 0, y: 0, width: 390, height: 844))
        defer { fullscreenWindow.isHidden = true }
        controller.presentFullscreen = { _, presented, completion in
            fullscreenWindow.rootViewController = presented
            fullscreenWindow.isHidden = false
            completion()
            return true
        }
        controller.configure(model: model, orientation: .unchanged)
        let window = UIWindow(frame: CGRect(x: 0, y: 0, width: 390, height: 844))
        window.rootViewController = controller
        window.isHidden = false
        defer { window.isHidden = true }
        settle(controller.view)
        assertMeasuresTheControlBar(model)
        model.send(.toggleFullscreen)
        pump { model.viewModel.modes.presentation == "fullscreen" }
        XCTAssertEqual(model.viewModel.modes.presentation, "fullscreen")
        let presented = try XCTUnwrap(controller.fullscreen)
        let (otherPlayer, other, otherStage) = try makeStage()
        controller.stage.rootView = otherStage
        controller.configure(model: other, orientation: .unchanged)
        XCTAssertNil(model.presentationHost)
        XCTAssertIdentical(other.presentationHost, controller)
        pump {
            other.viewModel.modes.presentation == "fullscreen" && model.viewModel.modes.presentation == "inline"
        }
        XCTAssertEqual(other.viewModel.modes.presentation, "fullscreen")
        XCTAssertEqual(model.viewModel.modes.presentation, "inline")
        XCTAssertIdentical(controller.fullscreen, presented)
        settle(presented.view)
        assertMeasuresTheControlBar(other)
        other.send(.toggleFullscreen)
        pump { controller.fullscreen == nil && other.viewModel.modes.presentation == "inline" }
        XCTAssertNil(controller.fullscreen)
        XCTAssertEqual(other.viewModel.modes.presentation, "inline")
        XCTAssertIdentical(controller.stage.parent, controller)
        controller.tearDown()
        withExtendedLifetime(player) {}
        withExtendedLifetime(otherPlayer) {}
    }

    #if os(iOS)
    @MainActor
    func testOnlyAPhoneIsRotatedAndOnlyToAnOrientationTheAppAllows() {
        let all = UIInterfaceOrientationMask.allButUpsideDown
        func mask(
            _ orientation: LuxFullscreenOrientation, _ idiom: UIUserInterfaceIdiom, _ app: UIInterfaceOrientationMask
        ) -> UIInterfaceOrientationMask {
            LuxFullscreenController.orientationMask(for: orientation, idiom: idiom, appMask: app)
        }
        XCTAssertEqual(mask(.landscape, .phone, all), .landscape)
        XCTAssertEqual(mask(.portrait, .phone, all), .portrait)
        XCTAssertEqual(mask(.unchanged, .phone, all), all)
        XCTAssertEqual(mask(.landscape, .phone, .portrait), .portrait)
        XCTAssertEqual(mask(.landscape, .phone, [.portrait, .landscapeLeft]), .landscapeLeft)
        XCTAssertEqual(mask(.landscape, .pad, .all), .all)
    }
    #endif
}
