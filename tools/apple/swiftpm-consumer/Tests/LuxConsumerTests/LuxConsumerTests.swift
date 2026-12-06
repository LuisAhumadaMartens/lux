import Lux
import LuxConsumer
import XCTest

final class LuxConsumerTests: XCTestCase {
    @MainActor
    func testLifecycleLoop() throws {
        for _ in 0..<1000 {
            let player = try LuxPlayer()
            try player.load()
        }
    }

    @MainActor
    func testCallbacksAreDeliveredOnMainActor() async throws {
        let player = try LuxPlayer()
        let events = player.events
        let received = expectation(description: "volume change delivered")
        let task = Task { @MainActor in
            var iterator = events.makeAsyncIterator()
            let event = await iterator.next()
            guard case .volumeChange = event else {
                XCTFail("Expected a volume change, got \(String(describing: event))")
                received.fulfill()
                return
            }
            XCTAssertTrue(Thread.isMainThread)
            received.fulfill()
        }
        defer { task.cancel() }
        try player.setVolume(0.5)
        let result = await XCTWaiter.fulfillment(of: [received], timeout: 5)
        withExtendedLifetime(player) {}
        XCTAssertEqual(result, .completed)
    }

    @MainActor
    func testCancellingEventSubscriberKeepsNewerSubscriberActive() async throws {
        let player = try LuxPlayer()
        let cancelledStream = player.events
        let cancelledTask = Task { @MainActor in
            var iterator = cancelledStream.makeAsyncIterator()
            _ = await iterator.next()
        }
        await Task.yield()

        let activeStream = player.events
        let eventExpectation = expectation(description: "active subscriber receives an event")
        let activeTask = Task { @MainActor in
            var activeIterator = activeStream.makeAsyncIterator()
            let event = await activeIterator.next()
            guard case .volumeChange = event else {
                XCTFail("Expected a volume change, got \(String(describing: event))")
                eventExpectation.fulfill()
                return
            }
            eventExpectation.fulfill()
        }
        defer { activeTask.cancel() }
        cancelledTask.cancel()
        await cancelledTask.value
        await Task.yield()

        try player.setVolume(0.5)
        let result = await XCTWaiter.fulfillment(of: [eventExpectation], timeout: 5)
        withExtendedLifetime(player) {}
        XCTAssertEqual(result, .completed)
    }

    @MainActor
    func testEventsAreDeliveredToEachSubscriber() async throws {
        let player = try LuxPlayer()
        let first = player.events
        let second = player.events
        let received = expectation(description: "both subscribers receive the event")
        received.expectedFulfillmentCount = 2
        let tasks = [first, second].map { stream in
            Task { @MainActor in
                var iterator = stream.makeAsyncIterator()
                let event = await iterator.next()
                guard case .volumeChange = event else {
                    XCTFail("Expected a volume change, got \(String(describing: event))")
                    received.fulfill()
                    return
                }
                received.fulfill()
            }
        }
        defer { tasks.forEach { $0.cancel() } }
        try player.setVolume(0.5)
        let result = await XCTWaiter.fulfillment(of: [received], timeout: 5)
        withExtendedLifetime(player) {}
        XCTAssertEqual(result, .completed)
    }

    @MainActor
    func testMediaStateControlsAndTimeline() throws {
        let player = try LuxPlayer()

        XCTAssertTrue(try player.isPaused)
        XCTAssertFalse(try player.hasEnded)
        XCTAssertFalse(try player.autoplay)
        XCTAssertFalse(try player.loop)

        try player.setAutoplay(true)
        try player.setLoop(true)
        try player.setPreload(.none)
        try player.setDefaultPlaybackRate(1.25)
        try player.setPreservesPitch(false)

        XCTAssertTrue(try player.autoplay)
        XCTAssertTrue(try player.loop)
        XCTAssertEqual(try player.preload, .none)
        XCTAssertEqual(try player.defaultPlaybackRate, 1.25)
        XCTAssertFalse(try player.preservesPitch)
        let duration = try player.duration
        XCTAssertTrue(duration.isNaN || duration >= 0)
        XCTAssertTrue(try player.buffered.isEmpty)
        XCTAssertTrue(try player.seekable.isEmpty)
        XCTAssertNil(try player.startDate)
        XCTAssertNil(try player.date(at: 0))
        XCTAssertNil(try player.date(at: .nan))
        XCTAssertEqual(try player.canPlayType("text/plain"), .none)

        XCTAssertThrowsError(try player.fastSeek(to: .nan)) {
            XCTAssertEqual($0 as? LuxError, .invalidArgument)
        }
        XCTAssertThrowsError(try player.setPreload(.unknown(3))) {
            XCTAssertEqual($0 as? LuxError, .invalidArgument)
        }
    }

    @MainActor
    func testCloseDestroysPlayerAndIsIdempotent() throws {
        let player = try LuxPlayer()
        try player.close()
        try player.close()

        XCTAssertThrowsError(try player.currentTime) {
            XCTAssertEqual($0 as? LuxError, .invalidHandle)
        }
    }

    @MainActor
    func testEventsFinishOnCloseAndAfterDestruction() async throws {
        var player: LuxPlayer? = try LuxPlayer()
        let stream = try XCTUnwrap(player).events
        player = nil
        var iterator = stream.makeAsyncIterator()
        let event = await iterator.next()
        XCTAssertNil(event)

        let closedPlayer = try LuxPlayer()
        let openStream = closedPlayer.events
        try closedPlayer.close()
        var openIterator = openStream.makeAsyncIterator()
        let finalEvent = await openIterator.next()
        XCTAssertNil(finalEvent)
        var closedIterator = closedPlayer.events.makeAsyncIterator()
        let closedEvent = await closedIterator.next()
        XCTAssertNil(closedEvent)
    }
}
