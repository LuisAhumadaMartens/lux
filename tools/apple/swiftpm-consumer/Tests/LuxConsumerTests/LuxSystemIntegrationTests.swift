import AVFoundation
import LuxConsumer
@testable import LuxPlayerUI
import MediaPlayer
import XCTest

@MainActor
private final class FakeTransport: LuxSystemTransport {
    var state: LuxPlaybackSnapshot?
    private(set) var calls: [String] = []

    init(_ state: LuxPlaybackSnapshot? = nil) {
        self.state = state
    }

    func snapshot() -> LuxPlaybackSnapshot? { state }
    func play() { calls.append("play") }
    func pause() { calls.append("pause") }
    func seek(to position: Double) { calls.append("seek \(position)") }
}

@MainActor
private final class SpyCenter: LuxNowPlayingCenter {
    private(set) var published: [LuxNowPlayingInfo] = []
    private(set) var cleared = 0
    private(set) var availability = LuxSystemCommandAvailability()
    private(set) var handler: (@MainActor @Sendable (LuxSystemCommand) -> LuxSystemCommandStatus)?

    func attach(_ handler: @escaping @MainActor @Sendable (LuxSystemCommand) -> LuxSystemCommandStatus) {
        self.handler = handler
    }

    func detach() { handler = nil }
    func setAvailability(_ availability: LuxSystemCommandAvailability) { self.availability = availability }
    func publish(_ info: LuxNowPlayingInfo) { published.append(info) }
    func clear() { cleared += 1 }

    func send(_ command: LuxSystemCommand) -> LuxSystemCommandStatus {
        handler?(command) ?? .noActionableItem
    }
}

@MainActor
private final class FakeWindow: LuxPictureInPictureWindow {
    var isPossible = true {
        didSet { owner.windowPossibilityDidChange() }
    }
    var isActive = false
    var startsAutomatically = false
    private(set) var starts = 0
    private(set) var stops = 0
    private(set) var invalidations = 0
    private(set) var discarded = false
    let content: CALayer
    let owner: any LuxPictureInPictureWindowOwner

    init(content: CALayer, owner: any LuxPictureInPictureWindowOwner) {
        self.content = content
        self.owner = owner
    }

    func start() { starts += 1 }
    func stop() { stops += 1 }
    func invalidatePlaybackState() { invalidations += 1 }
    func discard() { discarded = true }
}

@MainActor
private final class FullscreenHost: LuxPresentationHost {
    var isFullscreen = false
    private(set) var requests: [LuxUIPresentation] = []

    func present(_ presentation: LuxUIPresentation) {
        requests.append(presentation)
    }
}

@MainActor
private final class Harness {
    let transport: FakeTransport
    let center = SpyCenter()
    let layer = CALayer()
    var time = 100.0
    var nowPlayingOptions = LuxNowPlayingOptions()
    var pictureOptions = LuxPictureInPictureOptions()
    private(set) var windows: [FakeWindow] = []

    init(_ state: LuxPlaybackSnapshot? = nil) {
        transport = FakeTransport(state)
    }

    func nowPlaying(title: String = "Title") -> LuxNowPlaying {
        LuxNowPlaying(
            transport: transport,
            center: center,
            metadata: LuxNowPlayingMetadata(title: title),
            options: { self.nowPlayingOptions },
            clock: { self.time })
    }

    func pictureInPicture() -> LuxPictureInPicture {
        LuxPictureInPicture(
            transport: transport,
            layer: layer,
            options: { self.pictureOptions },
            makeWindow: { content, owner in
                let window = FakeWindow(content: content, owner: owner)
                self.windows.append(window)
                return window
            })
    }
}

private func onDemand(
    at position: Double = 30,
    playing: Bool = true,
    inAdBreak: Bool = false
) -> LuxPlaybackSnapshot {
    LuxPlaybackSnapshot(
        currentTime: position, duration: 120, playing: playing, advancing: playing,
        seekable: 0...120, inAdBreak: inAdBreak)
}

private func live(window: ClosedRange<Double>?) -> LuxPlaybackSnapshot {
    LuxPlaybackSnapshot(
        currentTime: 500, duration: .infinity, playing: true, advancing: true, seekable: window)
}

@MainActor
final class LuxNowPlayingTests: XCTestCase {
    func testPublishesTheItemWithItsPositionAndRate() throws {
        let harness = Harness(onDemand())
        let nowPlaying = harness.nowPlaying()

        let info = try XCTUnwrap(harness.center.published.last)
        XCTAssertEqual(info.metadata.title, "Title")
        XCTAssertEqual(info.elapsed, 30)
        XCTAssertEqual(info.duration, 120)
        XCTAssertEqual(info.rate, 1)
        XCTAssertFalse(info.live)
        nowPlaying.invalidate()
    }

    func testPublishesAgainOnlyWhenTheSystemCannotPredictThePosition() {
        let harness = Harness(onDemand())
        let nowPlaying = harness.nowPlaying()

        harness.time += 5
        harness.transport.state = onDemand(at: 35.2)
        nowPlaying.refresh()
        XCTAssertEqual(harness.center.published.count, 1)

        harness.transport.state = onDemand(at: 35.3)
        nowPlaying.refresh()
        XCTAssertEqual(harness.center.published.count, 2)
        XCTAssertEqual(harness.center.published.last?.elapsed, 35.3)

        harness.transport.state = onDemand(at: 35.3, playing: false)
        nowPlaying.refresh()
        XCTAssertEqual(harness.center.published.last?.rate, 0)

        nowPlaying.metadata.title = "Next"
        XCTAssertEqual(harness.center.published.last?.metadata.title, "Next")
        XCTAssertEqual(harness.center.published.count, 4)
        nowPlaying.invalidate()
    }

    func testOffersTheCommandsTheItemSupports() {
        let harness = Harness()
        let nowPlaying = harness.nowPlaying()
        XCTAssertEqual(harness.center.availability, LuxSystemCommandAvailability())
        XCTAssertTrue(harness.center.published.isEmpty)

        let cases: [(LuxPlaybackSnapshot, Bool, Bool)] = [
            (onDemand(), true, true),
            (live(window: 100...500), true, false),
            (live(window: nil), false, false),
            (onDemand(inAdBreak: true), false, false),
        ]
        for (state, skip, changePosition) in cases {
            harness.transport.state = state
            nowPlaying.refresh()
            XCTAssertEqual(
                harness.center.availability,
                LuxSystemCommandAvailability(
                    transport: true, skip: skip, changePosition: changePosition, skipInterval: 10))
        }
        nowPlaying.invalidate()
    }

    func testRemoteCommandsDriveTheTransport() {
        let harness = Harness(onDemand())
        let nowPlaying = harness.nowPlaying()

        XCTAssertEqual(harness.center.send(.play), .success)
        XCTAssertEqual(harness.center.send(.pause), .success)
        XCTAssertEqual(harness.center.send(.togglePlayPause), .success)
        XCTAssertEqual(harness.center.send(.skip(10)), .success)
        XCTAssertEqual(harness.center.send(.skip(-100)), .success)
        XCTAssertEqual(harness.center.send(.changePosition(500)), .success)
        XCTAssertEqual(harness.center.send(.changePosition(.nan)), .commandFailed)
        XCTAssertEqual(harness.center.send(.skip(.infinity)), .commandFailed)

        XCTAssertEqual(
            harness.transport.calls,
            ["play", "pause", "pause", "seek 40.0", "seek 0.0", "seek 120.0"])
        nowPlaying.invalidate()
    }

    func testRefusesSeekingDuringAnAdBreakAndOutsideAWindow() {
        let harness = Harness(onDemand(inAdBreak: true))
        let nowPlaying = harness.nowPlaying()

        XCTAssertEqual(harness.center.send(.skip(10)), .commandFailed)
        XCTAssertEqual(harness.center.send(.changePosition(5)), .commandFailed)

        harness.transport.state = live(window: 100...510)
        XCTAssertEqual(harness.center.send(.changePosition(200)), .commandFailed)
        XCTAssertEqual(harness.center.send(.skip(60)), .success)
        XCTAssertEqual(harness.transport.calls, ["seek 510.0"])

        harness.transport.state = nil
        XCTAssertEqual(harness.center.send(.play), .noActionableItem)
        nowPlaying.invalidate()
    }

    func testClearsWhenTheItemGoesAndWhenSwitchedOff() {
        let harness = Harness(onDemand())
        let nowPlaying = harness.nowPlaying()

        harness.transport.state = nil
        nowPlaying.refresh()
        XCTAssertEqual(harness.center.cleared, 1)
        XCTAssertEqual(harness.center.availability, LuxSystemCommandAvailability())

        harness.transport.state = onDemand()
        nowPlaying.refresh()
        harness.nowPlayingOptions.enabled = false
        nowPlaying.refresh()
        XCTAssertNil(harness.center.handler)
        XCTAssertEqual(harness.center.cleared, 2)

        harness.nowPlayingOptions.enabled = true
        nowPlaying.refresh()
        XCTAssertNotNil(harness.center.handler)
        nowPlaying.invalidate()
        XCTAssertNil(harness.center.handler)
        XCTAssertEqual(harness.center.cleared, 3)
        nowPlaying.refresh()
        XCTAssertNil(harness.center.handler)
    }

    func testADisabledIntegrationNeverTouchesTheSystem() {
        let harness = Harness(onDemand())
        harness.nowPlayingOptions.enabled = false
        let nowPlaying = harness.nowPlaying()

        nowPlaying.refresh()
        nowPlaying.invalidate()

        XCTAssertNil(harness.center.handler)
        XCTAssertTrue(harness.center.published.isEmpty)
        XCTAssertEqual(harness.center.cleared, 0)
    }

    func testTheSystemCentreReceivesAndForgetsTheItem() throws {
        let center = LuxSystemNowPlayingCenter()
        defer { center.clear() }
        center.publish(
            LuxNowPlayingInfo(
                metadata: LuxNowPlayingMetadata(title: "Title", artist: "Artist", albumTitle: "Album"),
                elapsed: 12, duration: 34, rate: 1, live: false))

        let values = try XCTUnwrap(MPNowPlayingInfoCenter.default().nowPlayingInfo)
        XCTAssertEqual(values[MPMediaItemPropertyTitle] as? String, "Title")
        XCTAssertEqual(values[MPMediaItemPropertyArtist] as? String, "Artist")
        XCTAssertEqual(values[MPMediaItemPropertyAlbumTitle] as? String, "Album")
        XCTAssertEqual(values[MPNowPlayingInfoPropertyElapsedPlaybackTime] as? Double, 12)
        XCTAssertEqual(values[MPMediaItemPropertyPlaybackDuration] as? Double, 34)

        center.clear()
        XCTAssertNil(MPNowPlayingInfoCenter.default().nowPlayingInfo)
    }

    func testAReplacedCentreLeavesTheNewItemAlone() throws {
        let older = LuxSystemNowPlayingCenter()
        let newer = LuxSystemNowPlayingCenter()
        defer {
            newer.detach()
            newer.clear()
        }
        let info = LuxNowPlayingInfo(
            metadata: LuxNowPlayingMetadata(title: "Newer"), elapsed: 1, duration: 2, rate: 1, live: false)
        let commands = MPRemoteCommandCenter.shared()
        older.attach { _ in .success }
        newer.attach { _ in .success }
        newer.setAvailability(LuxSystemCommandAvailability(transport: true))
        newer.publish(info)

        older.detach()
        older.setAvailability(LuxSystemCommandAvailability())
        older.clear()

        XCTAssertTrue(commands.playCommand.isEnabled)
        XCTAssertEqual(
            MPNowPlayingInfoCenter.default().nowPlayingInfo?[MPMediaItemPropertyTitle] as? String, "Newer")
        newer.setAvailability(LuxSystemCommandAvailability())
        XCTAssertFalse(commands.playCommand.isEnabled)
    }

    func testReadsItsOptionsFromThePlayerSettings() async throws {
        let player = try LuxPlayer()
        defer { try? player.close() }
        try player.setSetting(false, for: LuxSettings.uiNowPlayingEnabled)
        MPNowPlayingInfoCenter.default().nowPlayingInfo = nil

        let nowPlaying = LuxNowPlaying(player: player, metadata: LuxNowPlayingMetadata(title: "Title"))

        XCTAssertNil(MPNowPlayingInfoCenter.default().nowPlayingInfo)
        nowPlaying.invalidate()
    }
}

@MainActor
final class LuxPictureInPictureTests: XCTestCase {
    private func harness(_ state: LuxPlaybackSnapshot? = onDemand()) -> Harness {
        let harness = Harness(state)
        harness.layer.addSublayer(AVSampleBufferDisplayLayer())
        return harness
    }

    func testComputesTheTimeRange() {
        let cases: [(LuxPlaybackSnapshot?, Double, Double)] = [
            (nil, 0, .infinity),
            (onDemand(), 0, 120),
            (live(window: 100...500), 100, 400),
            (live(window: nil), 0, .infinity),
            (LuxPlaybackSnapshot(), 0, .infinity),
        ]
        for (state, start, duration) in cases {
            let range = LuxPictureInPictureTimeRange(state)
            XCTAssertEqual(range.start, start)
            XCTAssertEqual(range.duration, duration)
        }
    }

    func testFollowsTheVideoLayerThePlayerShows() {
        let harness = Harness(onDemand())
        let pictureInPicture = harness.pictureInPicture()
        XCTAssertTrue(harness.windows.isEmpty)
        XCTAssertFalse(pictureInPicture.start())

        let first = AVSampleBufferDisplayLayer()
        harness.layer.insertSublayer(first, at: 0)
        pictureInPicture.refresh()
        XCTAssertTrue(harness.windows.last?.content === first)

        var changes: [Bool] = []
        pictureInPicture.activeDidChange = { changes.append($0) }
        harness.windows[0].owner.windowDidChange(active: true)
        first.removeFromSuperlayer()
        let second = AVPlayerLayer()
        harness.layer.insertSublayer(second, at: 0)
        pictureInPicture.refresh()

        XCTAssertEqual(harness.windows.count, 2)
        XCTAssertTrue(harness.windows[0].discarded)
        XCTAssertTrue(harness.windows[1].content === second)
        XCTAssertFalse(pictureInPicture.isActive)
        XCTAssertEqual(changes, [true, false])
        pictureInPicture.invalidate()
        XCTAssertTrue(harness.windows[1].discarded)
    }

    func testStartsOnlyWhenAllowed() {
        let harness = harness()
        let pictureInPicture = harness.pictureInPicture()

        XCTAssertTrue(pictureInPicture.start())
        harness.transport.state = onDemand(inAdBreak: true)
        XCTAssertFalse(pictureInPicture.start())
        XCTAssertFalse(pictureInPicture.isPossible)
        harness.transport.state = onDemand()
        harness.windows[0].isPossible = false
        XCTAssertFalse(pictureInPicture.start())
        XCTAssertEqual(harness.windows[0].starts, 1)

        harness.pictureOptions.enabled = false
        XCTAssertFalse(pictureInPicture.start())
        XCTAssertTrue(harness.windows[0].discarded)
        pictureInPicture.invalidate()
    }

    func testEntersAutomaticallyOnlyWhilePlayingOutsideAnAdBreak() {
        let harness = harness()
        let pictureInPicture = harness.pictureInPicture()
        XCTAssertFalse(harness.windows[0].startsAutomatically)

        harness.pictureOptions.automatic = true
        let cases: [(LuxPlaybackSnapshot, Bool)] = [
            (onDemand(), true),
            (onDemand(playing: false), false),
            (onDemand(inAdBreak: true), false),
        ]
        for (state, expected) in cases {
            harness.transport.state = state
            pictureInPicture.refresh()
            XCTAssertEqual(harness.windows[0].startsAutomatically, expected)
        }
        pictureInPicture.invalidate()
    }

    func testInvalidatesThePlaybackStateOnlyWhenItChanges() {
        let harness = harness()
        let pictureInPicture = harness.pictureInPicture()
        XCTAssertEqual(harness.windows[0].invalidations, 1)

        harness.transport.state = onDemand(at: 40)
        pictureInPicture.refresh()
        XCTAssertEqual(harness.windows[0].invalidations, 1)

        harness.transport.state = onDemand(at: 40, playing: false)
        pictureInPicture.refresh()
        XCTAssertEqual(harness.windows[0].invalidations, 2)
        pictureInPicture.invalidate()
    }

    func testTheWindowControlsDriveTheTransport() {
        let harness = harness()
        let pictureInPicture = harness.pictureInPicture()
        let owner = harness.windows[0].owner

        owner.setPlaying(true)
        owner.setPlaying(false)
        owner.skip(by: 15)
        owner.skip(by: -100)
        owner.skip(by: .nan)
        XCTAssertFalse(owner.isPlaybackPaused)
        XCTAssertEqual(owner.timeRange.duration, 120)

        harness.transport.state = onDemand(inAdBreak: true)
        owner.skip(by: 15)
        harness.transport.state = live(window: nil)
        owner.skip(by: 15)

        XCTAssertEqual(harness.transport.calls, ["play", "pause", "seek 45.0", "seek 0.0"])
        pictureInPicture.invalidate()
    }

    func testAsksTheAppToRestoreItsInterface() {
        let harness = harness()
        let pictureInPicture = harness.pictureInPicture()
        var restored: [Bool] = []

        harness.windows[0].owner.restoreInterface { restored.append($0) }
        pictureInPicture.restoreUserInterface = { $0(false) }
        harness.windows[0].owner.restoreInterface { restored.append($0) }

        XCTAssertEqual(restored, [true, false])
        pictureInPicture.invalidate()
    }

    func testPerformsTheUserInterfaceEffectsAndConfirmsThem() throws {
        let player = try LuxPlayer()
        defer { try? player.close() }
        let ui = try LuxUI(player: player)
        let model = LuxUIModel(ui: ui)
        let harness = harness()
        let pictureInPicture = harness.pictureInPicture()
        model.connect(pictureInPicture)

        XCTAssertFalse(model.perform(.backToApp, with: pictureInPicture))
        XCTAssertFalse(model.perform(.requestPresentation(.inline), with: pictureInPicture))
        XCTAssertTrue(model.perform(.requestPresentation(.pictureInPicture), with: pictureInPicture))
        XCTAssertEqual(harness.windows[0].starts, 1)

        harness.windows[0].owner.windowDidChange(active: true)
        player.drainEvents()
        XCTAssertEqual(model.viewModel.modes.presentation, "picture_in_picture")

        XCTAssertTrue(model.perform(.requestPresentation(.inline), with: pictureInPicture))
        XCTAssertFalse(model.perform(.requestPresentation(.fullscreen), with: pictureInPicture))
        XCTAssertEqual(harness.windows[0].stops, 2)

        harness.windows[0].owner.windowDidChange(active: false)
        player.drainEvents()
        XCTAssertEqual(model.viewModel.modes.presentation, "inline")
        pictureInPicture.invalidate()
    }

    func testOffersThePictureInPictureControlOnlyWhileStartingIsPossible() throws {
        let player = try LuxPlayer()
        defer { try? player.close() }
        let ui = try LuxUI(player: player)
        let model = LuxUIModel(ui: ui)
        let harness = harness()
        let pictureInPicture = harness.pictureInPicture()
        let window = try XCTUnwrap(harness.windows.first)
        let offered = { model.viewModel.controls.items.first { $0.name == "pip" }?.visible }

        player.drainEvents()
        XCTAssertEqual(offered(), false)

        window.isPossible = false
        model.connect(pictureInPicture)
        player.drainEvents()
        XCTAssertEqual(offered(), false)

        window.isPossible = true
        player.drainEvents()
        XCTAssertEqual(offered(), true)

        window.isPossible = false
        player.drainEvents()
        XCTAssertEqual(offered(), false)

        window.isPossible = true
        player.drainEvents()
        XCTAssertEqual(offered(), true)

        pictureInPicture.invalidate()
        player.drainEvents()
        XCTAssertEqual(offered(), false)
    }

    func testADetachedModelStopsOfferingThePictureInPictureControl() async throws {
        let player = try LuxPlayer()
        defer { try? player.close() }
        let otherPlayer = try LuxPlayer()
        defer { try? otherPlayer.close() }
        let first = LuxUIModel(ui: try LuxUI(player: player))
        let second = LuxUIModel(ui: try LuxUI(player: otherPlayer))
        let harness = harness()
        let pictureInPicture = harness.pictureInPicture()
        let offered = { (model: LuxUIModel) in
            player.drainEvents()
            otherPlayer.drainEvents()
            return model.viewModel.controls.items.first { $0.name == "pip" }?.visible
        }

        first.attach(pictureInPicture)
        for _ in 0..<100 where offered(first) != true {
            try await Task.sleep(for: .milliseconds(10))
        }
        XCTAssertEqual(offered(first), true)

        first.detach(pictureInPicture)
        second.attach(pictureInPicture)
        for _ in 0..<100 where offered(first) != false || offered(second) != true {
            try await Task.sleep(for: .milliseconds(10))
        }
        XCTAssertEqual(offered(first), false)
        XCTAssertEqual(offered(second), true)

        pictureInPicture.invalidate()
        XCTAssertEqual(offered(first), false)
        XCTAssertEqual(offered(second), false)
    }

    func testReportsWhetherFullscreenIsAvailable() throws {
        let player = try LuxPlayer()
        defer { try? player.close() }
        let ui = try LuxUI(player: player)
        let model = LuxUIModel(ui: ui)
        let offered = { model.viewModel.controls.items.first { $0.name == "fullscreen" }?.visible }

        player.drainEvents()
        XCTAssertEqual(offered(), true)
        model.reportPresentationAvailable(.fullscreen, false)
        player.drainEvents()
        XCTAssertEqual(offered(), false)
        model.reportPresentationAvailable(.fullscreen, true)
        player.drainEvents()
        XCTAssertEqual(offered(), true)
        XCTAssertThrowsError(try ui.reportPresentationAvailable(.inline, true))
    }

    func testAnAttachedWindowPerformsItsEffectsWithoutTheApp() throws {
        let player = try LuxPlayer()
        defer { try? player.close() }
        let ui = try LuxUI(player: player)
        let model = LuxUIModel(ui: ui)
        let harness = harness()
        let pictureInPicture = harness.pictureInPicture()
        var received: [LuxUIEffect] = []
        model.effectHandler = { received.append($0) }
        model.attach(pictureInPicture)

        model.deliver(.requestPresentation(.pictureInPicture))
        XCTAssertEqual(harness.windows[0].starts, 1)
        harness.windows[0].owner.windowDidChange(active: true)
        XCTAssertEqual(model.viewModel.modes.presentation, "picture_in_picture")
        received.removeAll()

        model.deliver(.requestPresentation(.inline))
        XCTAssertEqual(harness.windows[0].stops, 1)
        XCTAssertEqual(received, [])

        pictureInPicture.invalidate()
        XCTAssertEqual(model.viewModel.modes.presentation, "inline")

        model.detach(pictureInPicture)
        received.removeAll()
        model.deliver(.requestPresentation(.pictureInPicture))
        XCTAssertEqual(received, [.requestPresentation(.pictureInPicture)])
        XCTAssertEqual(harness.windows[0].starts, 1)
    }

    func testLeavingForFullscreenStaysWithTheViewThatOwnsTheWindow() throws {
        let player = try LuxPlayer()
        defer { try? player.close() }
        let ui = try LuxUI(player: player)
        let model = LuxUIModel(ui: ui)
        let harness = harness()
        let pictureInPicture = harness.pictureInPicture()
        let host = FullscreenHost()
        var received: [LuxUIEffect] = []
        model.effectHandler = { received.append($0) }
        model.presentationHost = host
        model.attach(pictureInPicture)
        harness.windows[0].owner.windowDidChange(active: true)
        XCTAssertEqual(model.viewModel.modes.presentation, "picture_in_picture")
        received.removeAll()

        model.deliver(.requestPresentation(.fullscreen))
        XCTAssertEqual(harness.windows[0].stops, 1)
        XCTAssertEqual(host.requests, [.fullscreen])
        XCTAssertEqual(received, [])
        pictureInPicture.invalidate()
    }

    func testAModelSwapDuringPictureInPictureMovesThePresentation() async throws {
        let player = try LuxPlayer()
        defer { try? player.close() }
        let otherPlayer = try LuxPlayer()
        defer { try? otherPlayer.close() }
        let first = LuxUIModel(ui: try LuxUI(player: player))
        let second = LuxUIModel(ui: try LuxUI(player: otherPlayer))
        let harness = harness()
        let pictureInPicture = harness.pictureInPicture()
        first.attach(pictureInPicture)
        harness.windows[0].owner.windowDidChange(active: true)
        XCTAssertEqual(first.viewModel.modes.presentation, "picture_in_picture")

        second.detach(pictureInPicture)
        XCTAssertEqual(first.viewModel.modes.presentation, "picture_in_picture")

        first.detach(pictureInPicture)
        second.attach(pictureInPicture)
        XCTAssertEqual(first.viewModel.modes.presentation, "picture_in_picture")
        XCTAssertEqual(second.viewModel.modes.presentation, "inline")
        for _ in 0..<100 where first.viewModel.modes.presentation != "inline"
            || second.viewModel.modes.presentation != "picture_in_picture" {
            try await Task.sleep(for: .milliseconds(10))
        }
        XCTAssertEqual(first.viewModel.modes.presentation, "inline")
        XCTAssertEqual(second.viewModel.modes.presentation, "picture_in_picture")

        var received: [LuxUIEffect] = []
        first.effectHandler = { received.append($0) }
        first.deliver(.requestPresentation(.pictureInPicture))
        XCTAssertEqual(received, [.requestPresentation(.pictureInPicture)])
        XCTAssertEqual(harness.windows[0].starts, 0)

        harness.windows[0].owner.windowDidChange(active: false)
        XCTAssertEqual(second.viewModel.modes.presentation, "inline")
        XCTAssertEqual(first.viewModel.modes.presentation, "inline")
        pictureInPicture.invalidate()
    }

    func testAVideoViewHandsItsWindowAdapterToTheModelItIsGiven() throws {
        let player = try LuxPlayer()
        defer { try? player.close() }
        let otherPlayer = try LuxPlayer()
        defer { try? otherPlayer.close() }
        let first = LuxUIModel(ui: try LuxUI(player: player))
        let second = LuxUIModel(ui: try LuxUI(player: otherPlayer))
        var received: [LuxUIEffect] = []
        first.effectHandler = { received.append($0) }
        second.effectHandler = { received.append($0) }
        let request = LuxUIEffect.requestPresentation(.pictureInPicture)
        let view = LuxVideoUIView(player: player)
        view.presentationModel = first
        view.allowsPictureInPicture = true
        first.deliver(request)
        XCTAssertEqual(received, [])

        view.presentationModel = second
        first.deliver(request)
        XCTAssertEqual(received, [request])
        second.deliver(request)
        XCTAssertEqual(received, [request])

        view.allowsPictureInPicture = false
        second.deliver(request)
        XCTAssertEqual(received, [request, request])
    }

    func testAVideoViewKeepsAWindowAdapterOnlyWhileItIsAllowedAndHasAPlayer() throws {
        let player = try LuxPlayer()
        defer { try? player.close() }
        let view = LuxVideoUIView(player: player)
        XCTAssertNil(view.pictureInPicture)

        view.allowsPictureInPicture = true
        let first = try XCTUnwrap(view.pictureInPicture)
        view.allowsPictureInPicture = true
        XCTAssertTrue(view.pictureInPicture === first)

        view.player = nil
        XCTAssertNil(view.pictureInPicture)

        view.player = player
        XCTAssertNotNil(view.pictureInPicture)
        XCTAssertFalse(view.pictureInPicture === first)

        view.allowsPictureInPicture = false
        XCTAssertNil(view.pictureInPicture)
    }
}
