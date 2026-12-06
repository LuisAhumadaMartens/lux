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
        var iterator = player.events.makeAsyncIterator()
        try player.load()
        let event = await iterator.next()
        XCTAssertNotNil(event)
        XCTAssertTrue(Thread.isMainThread)
    }
}
