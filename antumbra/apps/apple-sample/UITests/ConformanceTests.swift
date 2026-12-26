import XCTest

private struct Sample: Decodable {
    let state: String
    let position: Double
    let video: Bool
    let error: String
}

extension Sample {
    var summary: String {
        "state \(state), position \(position), video \(video), error \(error.isEmpty ? "none" : error)"
    }
}

private enum Kind {
    case video, audioOnly
}

@MainActor
final class ConformanceTests: XCTestCase {
    private static let startTimeout: TimeInterval = 45
    private static let playTimeout: TimeInterval = 30
    private static let playedSeconds = 5.0

    override func setUp() async throws {
        continueAfterFailure = false
    }

    private func play(
        _ stream: String, _ kind: Kind = .video, file: StaticString = #filePath, line: UInt = #line
    ) {
        let app = XCUIApplication()
        app.launchArguments = ["-lux-report", "-lux-autoplay", "-lux-stream", stream]
        app.launch()

        let started = wait(app, timeout: Self.startTimeout) {
            $0.state == "playing" && (kind == .audioOnly || $0.video)
        }
        guard let start = started.met else {
            return fail(app, "\(stream) did not start: \(started.last)", file: file, line: line)
        }
        let finished = wait(app, timeout: Self.playTimeout) {
            $0.position >= start.position + Self.playedSeconds
        }
        guard finished.met != nil else {
            return fail(app, "\(stream) did not keep playing: \(finished.last)", file: file, line: line)
        }
    }

    private func wait(
        _ app: XCUIApplication, timeout: TimeInterval, until condition: (Sample) -> Bool
    ) -> (met: Sample?, last: String) {
        let deadline = Date(timeIntervalSinceNow: timeout)
        var last = "no report"
        repeat {
            let label = app.staticTexts["sample.report"]
            if label.exists {
                if let sample = try? JSONDecoder().decode(Sample.self, from: Data(label.label.utf8)) {
                    last = sample.summary
                    if !sample.error.isEmpty {
                        return (nil, last)
                    }
                    if condition(sample) {
                        return (sample, last)
                    }
                }
            }
            _ = XCTWaiter.wait(for: [XCTestExpectation(description: "report")], timeout: 0.2)
        } while Date() < deadline
        return (nil, last)
    }

    private func fail(_ app: XCUIApplication, _ message: String, file: StaticString, line: UInt) {
        let screenshot = XCTAttachment(screenshot: app.screenshot())
        screenshot.lifetime = .keepAlways
        add(screenshot)
        XCTFail(message, file: file, line: line)
    }

    func testStream_tears_of_steel_720p_h264_mp3_mov() {
        play("tears-of-steel-720p-h264-mp3-mov")
    }

    func testStream_apple_bipbop_advanced_hls() {
        play("apple-bipbop-advanced-hls")
    }

    func testStream_apple_bipbop_basic_4x3_hls() {
        play("apple-bipbop-basic-4x3-hls")
    }

    func testStream_apple_bipbop_basic_16x9_hls() {
        play("apple-bipbop-basic-16x9-hls")
    }

    func testStream_apple_bipbop_advanced_ts_hls() {
        play("apple-bipbop-advanced-ts-hls")
    }

    func testStream_apple_bipbop_advanced_fmp4_hls() {
        play("apple-bipbop-advanced-fmp4-hls")
    }

    func testStream_dashif_livesim2_testpic_2s_vod() {
        play("dashif-livesim2-testpic-2s-vod")
    }

    func testStream_dashif_livesim2_testpic_2s_live() {
        play("dashif-livesim2-testpic-2s-live")
    }

    func testStream_dashif_livesim2_segtimeline_1_testpic_2s_live() {
        play("dashif-livesim2-segtimeline-1-testpic-2s-live")
    }

    func testStream_dashif_livesim2_testpic_2s_multi_period_live() {
        play("dashif-livesim2-testpic-2s-multi-period-live")
    }

    func testStream_dashif_livesim2_testpic_2s_segmenttimeline_live() {
        play("dashif-livesim2-testpic-2s-segmenttimeline-live")
    }

    func testStream_dashif_testvector_segmentbase() {
        play("dashif-testvector-segmentbase", .audioOnly)
    }

    func testStream_dashif_testvector_segmenttemplate_number() {
        play("dashif-testvector-segmenttemplate-number")
    }

    func testStream_dashif_testvector_segmenttimeline() {
        play("dashif-testvector-segmenttimeline")
    }

    func testStream_dashif_testvector_multi_period() {
        play("dashif-testvector-multi-period")
    }

    func testStream_akamai_bbb_30fps_dash() {
        play("akamai-bbb-30fps-dash")
    }
}
