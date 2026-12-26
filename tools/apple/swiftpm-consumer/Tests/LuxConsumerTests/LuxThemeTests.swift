import LuxConsumer
import LuxPlayerUI
import XCTest

final class LuxThemeTests: XCTestCase {
    @MainActor
    func testALiveSelectionSwitchesTheThemeAndReportsWhy() throws {
        let player = try LuxPlayer()
        XCTAssertNil(try player.themeReport)

        let ui = try LuxUI(player: player)
        let created = try XCTUnwrap(try player.themeReport)
        XCTAssertEqual(created.operation, .selection)
        XCTAssertTrue(created.applied)
        XCTAssertNil(created.registered)

        try player.setSetting("cat.lux.theme.edge", for: LuxSettings.uiThemeId)
        let switched = try XCTUnwrap(try player.themeReport)
        XCTAssertTrue(switched.applied, String(describing: switched))
        XCTAssertEqual(switched.id, "cat.lux.theme.edge")

        try player.setSetting("cat.example.theme.nowhere", for: LuxSettings.uiThemeId)
        let refused = try XCTUnwrap(try player.themeReport)
        XCTAssertFalse(refused.applied)
        XCTAssertEqual(refused.id, "cat.example.theme.nowhere")
        XCTAssertTrue(refused.diagnostics.contains { $0.rule == "theme.library.unknown" && $0.severity == .error }, String(describing: refused))
        withExtendedLifetime(ui) {}
    }

    @MainActor
    func testTheReleasedBuildSaysWhyItRegistersNoTheme() throws {
        let player = try LuxPlayer()

        let report = try player.registerTheme(Data([1, 2, 3]), allowDowngrade: true, allowPublisherChange: true)

        XCTAssertEqual(report.operation, .registration)
        XCTAssertEqual(report.registered, false)
        XCTAssertFalse(report.applied)
        XCTAssertTrue(report.diagnostics.contains { $0.rule == "theme.registry.unavailable" })
        XCTAssertEqual(try player.themeReport, report)
        XCTAssertThrowsError(try player.registerTheme(Data())) { error in
            XCTAssertEqual(error as? LuxError, .invalidArgument)
        }
    }

    @MainActor
    func testTheDesignGuideSampleStopsAtARefusedRegistration() throws {
        let player = try LuxPlayer()

        let report = try XCTUnwrap(try useTheme(Data([1, 2, 3]), on: player))

        XCTAssertEqual(report.registered, false)
        XCTAssertTrue(report.diagnostics.contains { $0.rule == "theme.registry.unavailable" })
    }

    @MainActor
    func testAnEmptyDigestIsRefusedBeforeTheBundleIsExamined() throws {
        let player = try LuxPlayer()

        XCTAssertThrowsError(try player.registerTheme(Data([1, 2, 3]), digest: "")) { error in
            XCTAssertEqual(error as? LuxError, .invalidArgument)
        }
        XCTAssertNil(try player.themeReport)

        let report = try player.registerTheme(Data([1, 2, 3]), digest: String(repeating: "a", count: 64))
        XCTAssertEqual(report.registered, false)
    }

    @MainActor
    func testAClosedPlayerRegistersNothing() throws {
        let player = try LuxPlayer()
        try player.close()

        XCTAssertThrowsError(try player.registerTheme(Data([1]))) { error in
            XCTAssertEqual(error as? LuxError, .invalidHandle)
        }
        XCTAssertThrowsError(try player.themeReport)
    }
}
