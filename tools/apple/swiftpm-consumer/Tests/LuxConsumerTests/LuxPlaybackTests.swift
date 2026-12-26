import AVFoundation
import Foundation
import LuxConsumer
import LuxPlayerUI
import UIKit
import XCTest

@MainActor
final class LuxPlaybackTests: XCTestCase {
    private func startServer() async throws -> (ClipServer, String) {
        let fixture = try XCTUnwrap(Bundle.module.url(forResource: "h264_high_bframes", withExtension: "mp4"))
        let server = try ClipServer(clip: Data(contentsOf: fixture))
        return (server, try await server.start())
    }

    private func wait(for condition: () throws -> Bool) async throws {
        let deadline = ContinuousClock.now + .seconds(30)
        while try !condition() {
            if ContinuousClock.now > deadline {
                XCTFail("The player did not reach the expected state")
                return
            }
            try await Task.sleep(for: .milliseconds(20))
        }
    }

    func testAClipPlaysToTheEndIntoTheHostLayer() async throws {
        let (server, address) = try await startServer()
        defer { server.stop() }
        let player = try LuxPlayer()
        defer { try? player.close() }
        let host = CALayer()
        host.bounds = CGRect(x: 0, y: 0, width: 320, height: 180)
        try player.setVideoOutput(host)
        let events = player.events
        let ended = Task {
            for await event in events {
                if case .ended = event {
                    return true
                }
            }
            return false
        }
        defer { ended.cancel() }

        try await player.load(address)

        XCTAssertGreaterThan(try player.duration, 0)
        let picture = try XCTUnwrap(host.sublayers?.first as? AVSampleBufferDisplayLayer)
        XCTAssertEqual(host.sublayers?.count, 1)
        XCTAssertEqual(picture.frame, host.bounds)

        try await player.play()
        try await wait { try player.currentTime >= player.duration - 0.05 }
        let reachedEnd = await ended.value
        XCTAssertTrue(reachedEnd)

        try player.setVideoOutput(nil)
        XCTAssertNil(picture.superlayer)
    }

    func testSystemIntegrationFollowsARealPlayer() async throws {
        let (server, address) = try await startServer()
        defer { server.stop() }
        let player = try LuxPlayer()
        defer { try? player.close() }
        let host = CALayer()
        host.bounds = CGRect(x: 0, y: 0, width: 320, height: 180)
        try player.setVideoOutput(host)
        let transport = LuxPlayerTransport(player: player)
        XCTAssertNil(transport.snapshot())

        try await player.load(address)

        let loaded = try XCTUnwrap(transport.snapshot())
        XCTAssertEqual(loaded.duration, try player.duration)
        XCTAssertFalse(loaded.playing)
        XCTAssertFalse(loaded.inAdBreak)
        XCTAssertEqual(loaded.seekable?.upperBound, try player.duration)

        transport.play()
        try await wait { try player.currentTime > 0 }
        XCTAssertEqual(transport.snapshot()?.playing, true)
        transport.pause()
        XCTAssertEqual(transport.snapshot()?.playing, false)
        transport.seek(to: 0)
        try await wait { try !player.isSeeking && player.currentTime == 0 }
    }

    func testTheVideoViewShowsThePictureAndFollowsItsSize() async throws {
        let (server, address) = try await startServer()
        defer { server.stop() }
        let player = try LuxPlayer()
        defer { try? player.close() }
        let view = LuxVideoUIView(player: player)
        view.frame = CGRect(x: 0, y: 0, width: 320, height: 180)
        XCTAssertNil(view.failure)

        try await player.load(address)

        let picture = try XCTUnwrap(view.layer.sublayers?.first as? AVSampleBufferDisplayLayer)
        XCTAssertEqual(picture.frame, view.bounds)
        view.frame = CGRect(x: 0, y: 0, width: 640, height: 360)
        XCTAssertEqual(picture.frame, view.bounds)

        view.player = nil
        XCTAssertNil(picture.superlayer)
    }

    func testAViewThatLetsGoKeepsAnotherViewsPicture() async throws {
        let (server, address) = try await startServer()
        defer { server.stop() }
        let player = try LuxPlayer()
        defer { try? player.close() }
        let first = LuxVideoUIView(player: player)
        first.frame = CGRect(x: 0, y: 0, width: 320, height: 180)
        let second = LuxVideoUIView(player: player)
        second.frame = CGRect(x: 0, y: 0, width: 160, height: 90)
        try await player.load(address)

        first.player = nil

        XCTAssertEqual(second.layer.sublayers?.count, 1)
        XCTAssertEqual(first.layer.sublayers?.count ?? 0, 0)
    }
}
