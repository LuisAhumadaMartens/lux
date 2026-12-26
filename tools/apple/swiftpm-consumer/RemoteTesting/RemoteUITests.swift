import XCTest

@MainActor
final class RemoteUITests: XCTestCase {
    #if os(iOS)
    func testPlayerControlsPassAccessibilityAudit() throws {
        continueAfterFailure = false
        let app = XCUIApplication()
        app.launch()

        let mute = app.buttons["lux.control.mute"]
        XCTAssertTrue(mute.waitForExistence(timeout: 5))
        XCTAssertTrue(mute.isEnabled)
        XCTAssertTrue(app.descendants(matching: .any)["lux.control.seek_bar"].exists)
        try app.performAccessibilityAudit()
    }
    #endif

    #if os(tvOS)
    func testRemoteFocusSkipsUnavailableControls() {
        continueAfterFailure = false
        let app = XCUIApplication()
        app.launch()

        let remote = XCUIRemote.shared
        let controls = app.descendants(matching: .any)
            .matching(NSPredicate(format: "identifier BEGINSWITH %@", "lux.control."))
        let play = controls["lux.control.play_pause"]
        let live = controls["lux.control.live"]

        assertFocused("settings", in: controls)
        XCTAssertTrue(play.exists)
        XCTAssertFalse(play.isEnabled)
        XCTAssertFalse(live.exists)

        remote.press(.left)
        assertFocused("settings", in: controls)

        remote.press(.up)
        assertFocused("settings", in: controls)

        for name in ["mute", "volume", "fullscreen"] {
            remote.press(.right)
            assertFocused(name, in: controls)
        }

        remote.press(.right)
        assertFocused("fullscreen", in: controls)

        remote.press(.down)
        assertFocused("fullscreen", in: controls)

        for name in ["volume", "mute", "settings"] {
            remote.press(.left)
            assertFocused(name, in: controls)
        }

        for _ in 0..<2 {
            for (button, name): (XCUIRemote.Button, String) in [
                (.right, "mute"), (.right, "volume"), (.left, "mute"), (.left, "settings"),
            ] {
                remote.press(button)
                assertFocused(name, in: controls)
            }
        }
    }

    func testRemoteReachesEveryControlInGraphOrder() async throws {
        continueAfterFailure = false
        let fixture = try XCTUnwrap(
            Bundle(for: Self.self).url(forResource: "h264_high_bframes", withExtension: "mp4"))
        let server = try ClipServer(clip: Data(contentsOf: fixture))
        defer { server.stop() }
        let app = XCUIApplication()
        app.launchEnvironment["LUX_REMOTE_CLIP"] = try await server.start()
        app.launch()

        let remote = XCUIRemote.shared
        let controls = app.descendants(matching: .any)
            .matching(NSPredicate(format: "identifier BEGINSWITH %@", "lux.control."))
        let play = controls["lux.control.play_pause"]
        XCTAssertTrue(play.wait(for: \.isEnabled, toEqual: true, timeout: 30))
        assertFocused("settings", in: controls)

        remote.press(.left)
        assertFocused("play_pause", in: controls)
        attachScreenshot(of: app, named: "tv-theme-two_row_tv-focused")

        let row = ["settings", "mute", "volume", "fullscreen"]
        for name in row {
            remote.press(.right)
            assertFocused(name, in: controls)
        }
        for name in row.dropLast().reversed() + ["play_pause"] {
            remote.press(.left)
            assertFocused(name, in: controls)
        }

        remote.press(.up)
        assertFocused("seek_bar", in: controls)
        attachScreenshot(of: app, named: "tv-theme-two_row_tv-seek-focused")

        remote.press(.down)
        let below = try XCTUnwrap(controls.allElementsBoundByIndex.first(where: \.hasFocus))
        XCTAssertNotEqual(below.identifier, "lux.control.seek_bar")
    }

    func testRemoteClosesSettingsThenControlsThenPlayer() throws {
        continueAfterFailure = false
        let app = XCUIApplication()
        app.launch()

        let remote = XCUIRemote.shared
        let play = app.buttons["lux.control.play_pause"]
        let settings = app.buttons["lux.control.settings"]
        let menu = app.descendants(matching: .any)["lux.menu"]
        let closed = app.staticTexts["host.closed"]
        XCTAssertTrue(settings.wait(for: \.hasFocus, toEqual: true, timeout: 5))
        XCTAssertTrue(play.exists)
        XCTAssertFalse(play.isEnabled)

        remote.press(.select)
        XCTAssertTrue(menu.waitForExistence(timeout: 5))

        remote.press(.menu)
        XCTAssertTrue(menu.waitForNonExistence(timeout: 5))
        XCTAssertTrue(play.exists)
        XCTAssertFalse(closed.exists)

        remote.press(.menu)
        XCTAssertTrue(play.waitForNonExistence(timeout: 5))
        XCTAssertFalse(closed.exists)

        remote.press(.menu)
        XCTAssertTrue(closed.waitForExistence(timeout: 5))
    }

    private func attachScreenshot(of app: XCUIApplication, named name: String) {
        let attachment = XCTAttachment(screenshot: app.screenshot())
        attachment.name = name
        attachment.lifetime = .keepAlways
        add(attachment)
    }

    private func assertFocused(
        _ name: String, in controls: XCUIElementQuery, file: StaticString = #filePath, line: UInt = #line
    ) {
        let control = controls["lux.control.\(name)"]
        guard control.waitForExistence(timeout: 5) else {
            XCTFail("Missing control \(name)", file: file, line: line)
            return
        }
        XCTAssertTrue(control.wait(for: \.hasFocus, toEqual: true, timeout: 5), name, file: file, line: line)
        XCTAssertTrue(control.isEnabled, name, file: file, line: line)
        XCTAssertFalse(control.frame.isEmpty, name, file: file, line: line)
    }
    #endif
}
