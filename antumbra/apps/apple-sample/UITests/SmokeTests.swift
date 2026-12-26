import XCTest

private struct Report: Decodable {
    let state: String
    let position: Double
    let seeking: Bool
    let scrubPreview: Bool
    let duration: Double
    let audio: String
    let captions: String
    let error: String
}

@MainActor
final class SmokeTests: XCTestCase {
    override func setUp() async throws {
        continueAfterFailure = false
    }

    private func startServer() async throws -> String {
        let resources = try XCTUnwrap(Bundle(for: SmokeTests.self).resourceURL)
        let server = try LoopbackServer(root: resources.appendingPathComponent("Fixtures"))
        addTeardownBlock { server.stop() }
        return try await server.start() + "/master.m3u8"
    }

    private func launch(_ arguments: [String]) -> XCUIApplication {
        let app = XCUIApplication()
        app.launchArguments = ["-lux-report"] + arguments
        app.launch()
        return app
    }

    private func report(in app: XCUIApplication) -> Report? {
        let label = app.staticTexts["sample.report"]
        guard label.exists else { return nil }
        return try? JSONDecoder().decode(Report.self, from: Data(label.label.utf8))
    }

    private func waitForPlayback(
        _ app: XCUIApplication, _ description: String, timeout: TimeInterval = 30,
        file: StaticString = #filePath, line: UInt = #line, until condition: (Report) -> Bool
    ) {
        let deadline = Date(timeIntervalSinceNow: timeout)
        var last: Report?
        repeat {
            if let report = report(in: app) {
                last = report
                if condition(report) {
                    return
                }
            }
            _ = XCTWaiter.wait(for: [XCTestExpectation(description: description)], timeout: 0.2)
        } while Date() < deadline
        XCTFail("Timed out waiting for \(description): \(String(describing: last))", file: file, line: line)
    }

    #if os(iOS)
    private func element(_ app: XCUIApplication, _ identifier: String) -> XCUIElement {
        app.descendants(matching: .any)[identifier].firstMatch
    }

    private func tap(_ app: XCUIApplication, _ identifier: String, file: StaticString = #filePath, line: UInt = #line) {
        let target = element(app, identifier)
        XCTAssertTrue(target.waitForExistence(timeout: 10), identifier, file: file, line: line)
        target.tap()
    }

    private func choose(_ app: XCUIApplication, submenu: String, itemPrefix: String, label: String) {
        if !element(app, "lux.menu").exists {
            tap(app, "lux.control.settings")
        }
        tap(app, "lux.menu.item.\(submenu)")
        let item = app.buttons.matching(
            NSPredicate(format: "identifier BEGINSWITH %@ AND label CONTAINS %@", "lux.menu.item.\(itemPrefix)", label)
        ).firstMatch
        XCTAssertTrue(item.waitForExistence(timeout: 10), label)
        item.tap()
    }

    private func closeMenu(_ app: XCUIApplication) {
        for _ in 0..<3 where element(app, "lux.menu").exists {
            tap(app, "lux.control.settings")
        }
        XCTAssertFalse(element(app, "lux.menu").exists)
    }

    private func enterPictureInPicture(_ app: XCUIApplication) throws {
        let button = element(app, "lux.control.pip")
        guard button.waitForExistence(timeout: 5) else {
            XCTAssertNotEqual(UIDevice.current.userInterfaceIdiom, .pad, "iPad offers Picture in Picture")
            return
        }
        element(app, "lux.control.seek_bar").coordinate(withNormalizedOffset: CGVector(dx: 0.05, dy: 0.5)).tap()
        waitForPlayback(app, "rewind") { $0.position < 10 }
        if report(in: app)?.state != "playing" {
            tap(app, "lux.control.play_pause")
        }
        waitForPlayback(app, "playback before Picture in Picture") { $0.state == "playing" && $0.position < 15 }
        let before = try XCTUnwrap(report(in: app)?.position)
        let controls = element(app, "lux.control.play_pause")
        XCTAssertTrue(controls.exists)
        button.tap()
        XCTAssertTrue(controls.waitForNonExistence(timeout: 15), "Lux's controls are suspended")
        waitForPlayback(app, "playback in Picture in Picture") { $0.state == "playing" && $0.position > before + 1 }
    }

    func testCatalogueToPlaybackAndBack() async throws {
        let stream = try await startServer()
        let app = launch(["-lux-setting", "ui.controls.auto_hide_ms=60000"])

        let address = app.textFields["sample.address"]
        XCTAssertTrue(address.waitForExistence(timeout: 30))
        address.tap()
        address.typeText(stream)
        tap(app, "sample.open")
        waitForPlayback(app, "metadata") { $0.state == "paused" && $0.duration > 29 }

        tap(app, "lux.control.play_pause")
        waitForPlayback(app, "playback") { $0.state == "playing" && $0.position > 1 }

        tap(app, "lux.control.play_pause")
        waitForPlayback(app, "pause") { $0.state == "paused" }

        element(app, "lux.control.seek_bar").coordinate(withNormalizedOffset: CGVector(dx: 0.6, dy: 0.5)).tap()
        waitForPlayback(app, "seek") { $0.state == "paused" && $0.position > 15 }
        let seeked = try XCTUnwrap(report(in: app)?.position)

        waitForPlayback(app, "default audio") { $0.audio == "en" }
        choose(app, submenu: "audio", itemPrefix: "audio:", label: "Espanol")
        waitForPlayback(app, "audio change") { $0.audio == "es" }
        closeMenu(app)

        choose(app, submenu: "captions", itemPrefix: "captions:track:", label: "English")
        closeMenu(app)

        tap(app, "lux.control.play_pause")
        waitForPlayback(app, "captions") { $0.captions == "en" && $0.position > seeked + 1 }

        XCTAssertTrue(element(app, "sample.airplay").exists)

        tap(app, "sample.statistics")
        XCTAssertTrue(element(app, "sample.statistics.overlay").waitForExistence(timeout: 10))
        XCTAssertEqual(report(in: app)?.error, "")
        tap(app, "sample.statistics")
        XCTAssertTrue(element(app, "sample.statistics.overlay").waitForNonExistence(timeout: 10))

        try enterPictureInPicture(app)
        XCTAssertEqual(report(in: app)?.error, "")

        app.navigationBars.buttons.element(boundBy: 0).tap()
        XCTAssertTrue(address.waitForExistence(timeout: 10))

        tap(app, "sample.log")
        XCTAssertTrue(element(app, "sample.log.export").waitForExistence(timeout: 10))
    }

    func testFullscreenAndRotationKeepPlaybackCaptionsAndTracks() async throws {
        let device = XCUIDevice.shared
        device.orientation = .portrait
        addTeardownBlock { @MainActor in device.orientation = .portrait }
        let stream = try await startServer()
        let app = launch(["-lux-url", stream, "-lux-setting", "ui.controls.auto_hide_ms=60000"])
        waitForPlayback(app, "metadata") { $0.state == "paused" && $0.duration > 29 }
        choose(app, submenu: "audio", itemPrefix: "audio:", label: "Espanol")
        closeMenu(app)
        choose(app, submenu: "captions", itemPrefix: "captions:track:", label: "English")
        closeMenu(app)
        tap(app, "lux.control.play_pause")
        waitForPlayback(app, "playback") { $0.state == "playing" && $0.captions == "en" && $0.audio == "es" }

        let window = try XCTUnwrap(app.windows.allElementsBoundByIndex.first { !$0.frame.isEmpty })
        let phone = UIDevice.current.userInterfaceIdiom == .phone
        let fullscreen = element(app, "lux.fullscreen")
        XCTAssertFalse(fullscreen.exists)
        XCTAssertLessThan(window.frame.width, window.frame.height)

        tap(app, "lux.control.fullscreen")
        XCTAssertTrue(fullscreen.waitForExistence(timeout: 10))
        if phone {
            waitForWindow(window, "landscape") { $0.width > $0.height }
        }
        waitForAdvance(app, "playback in fullscreen")

        device.orientation = .landscapeRight
        waitForAdvance(app, "playback after rotating")

        tap(app, "lux.control.fullscreen")
        XCTAssertTrue(fullscreen.waitForNonExistence(timeout: 10))
        if phone {
            waitForWindow(window, "portrait") { $0.width < $0.height }
        }
        let left = try XCTUnwrap(report(in: app))
        XCTAssertEqual(left.captions, "en")
        XCTAssertEqual(left.audio, "es")
        XCTAssertEqual(left.error, "")
        waitForPlayback(app, "playback after leaving fullscreen") {
            $0.state == "playing" && $0.position > left.position + 1
        }
    }

    private func waitForWindow(
        _ window: XCUIElement, _ description: String,
        file: StaticString = #filePath, line: UInt = #line, until condition: (CGRect) -> Bool
    ) {
        let deadline = Date(timeIntervalSinceNow: 10)
        repeat {
            if condition(window.frame) {
                return
            }
            _ = XCTWaiter.wait(for: [XCTestExpectation(description: description)], timeout: 0.2)
        } while Date() < deadline
        XCTFail("Timed out waiting for a \(description) window: \(window.frame)", file: file, line: line)
    }

    private func waitForAdvance(
        _ app: XCUIApplication, _ description: String, file: StaticString = #filePath, line: UInt = #line
    ) {
        let bar = element(app, "lux.control.seek_bar")
        XCTAssertTrue(bar.waitForExistence(timeout: 10), description, file: file, line: line)
        let start = bar.value as? String
        let moved = XCTNSPredicateExpectation(
            predicate: NSPredicate(format: "value != %@", start ?? ""), object: bar)
        XCTAssertEqual(
            XCTWaiter.wait(for: [moved], timeout: 10), .completed, "\(description): \(start ?? "no value")",
            file: file, line: line)
    }

    func testATapBringsHiddenControlsBack() async throws {
        let stream = try await startServer()
        let app = launch(["-lux-url", stream, "-lux-autoplay", "-lux-setting", "ui.controls.auto_hide_ms=5000"])
        waitForPlayback(app, "playback") { $0.state == "playing" }
        let controls = element(app, "lux.controls")
        XCTAssertTrue(controls.waitForNonExistence(timeout: 20))

        app.coordinate(withNormalizedOffset: CGVector(dx: 0.5, dy: 0.4)).tap()

        XCTAssertTrue(controls.waitForExistence(timeout: 10))
    }

    func testSettingsComeFromTheSchemaAndRefuseBadValues() {
        let app = launch([])
        tap(app, "sample.settings")
        let search = app.searchFields.firstMatch
        XCTAssertTrue(search.waitForExistence(timeout: 10))
        search.tap()
        search.typeText("ui.controls.auto_hide_ms")
        tap(app, "sample.setting.ui.controls.auto_hide_ms")
        let field = app.textFields["sample.setting.field"]
        XCTAssertTrue(field.waitForExistence(timeout: 10))
        field.tap()
        field.typeText("x\n")
        XCTAssertTrue(element(app, "sample.setting.error").waitForExistence(timeout: 10))
    }
    #endif

    #if os(tvOS)
    func testRemoteChangesAudioAndCaptionsOnLoadedMedia() async throws {
        let stream = try await startServer()
        let app = launch(["-lux-url", stream, "-lux-setting", "ui.controls.auto_hide_ms=60000"])
        waitForPlayback(app, "default tracks") {
            $0.state == "paused" && $0.duration > 29 && $0.audio == "en" && $0.captions.isEmpty
        }

        let remote = XCUIRemote.shared
        chooseWithRemote(app, remote: remote, submenu: "audio", itemPrefix: "audio:", label: "Espanol")
        waitForPlayback(app, "Spanish audio") { $0.audio == "es" }

        chooseWithRemote(app, remote: remote, submenu: "captions", itemPrefix: "captions:track:", label: "English")
        waitForPlayback(app, "English captions") { $0.audio == "es" && $0.captions == "en" }

        remote.press(.playPause)
        waitForPlayback(app, "playback with selected tracks") {
            $0.state == "playing" && $0.position > 1 && $0.audio == "es" && $0.captions == "en"
        }
    }

    func testRemoteSeeksForwardAndBackwardOnLoadedMedia() async throws {
        let stream = try await startServer()
        let app = launch(["-lux-url", stream, "-lux-setting", "ui.controls.auto_hide_ms=60000",
                          "-lux-setting", "ui.tv.seek_step_ms=5000"])
        waitForPlayback(app, "metadata") { $0.state == "paused" && $0.duration > 29 }
        let start = try XCTUnwrap(report(in: app)?.position)

        let remote = XCUIRemote.shared
        let seek = app.descendants(matching: .any)["lux.control.seek_bar"].firstMatch
        XCTAssertTrue(seek.waitForExistence(timeout: 10))
        XCTAssertTrue(seek.isEnabled)
        if !seek.hasFocus {
            focusSettings(app, remote: remote)
            remote.press(.up)
        }
        XCTAssertTrue(seek.wait(for: \.hasFocus, toEqual: true, timeout: 5))

        for (button, offset): (XCUIRemote.Button, Double) in [(.right, 5), (.right, 10), (.left, 5)] {
            remote.press(button)
            waitForPlayback(app, "seek to \(start + offset) seconds") {
                $0.state == "paused" && !$0.seeking && !$0.scrubPreview && abs($0.position - start - offset) < 0.25
            }
            XCTAssertTrue(seek.hasFocus)
        }
    }

    private func chooseWithRemote(
        _ app: XCUIApplication, remote: XCUIRemote, submenu: String, itemPrefix: String, label: String
    ) {
        focusSettings(app, remote: remote)
        remote.press(.select)

        let menu = app.descendants(matching: .any)["lux.menu"]
        XCTAssertTrue(menu.waitForExistence(timeout: 5))
        selectMenuButton(menu.buttons["lux.menu.item.\(submenu)"], in: menu, remote: remote)
        let item = menu.buttons.matching(
            NSPredicate(format: "identifier BEGINSWITH %@ AND label CONTAINS %@", "lux.menu.item.\(itemPrefix)", label)
        ).firstMatch
        selectMenuButton(item, in: menu, remote: remote)
        XCTAssertTrue(menu.waitForNonExistence(timeout: 5))
    }

    private func focusSettings(_ app: XCUIApplication, remote: XCUIRemote) {
        let settings = app.buttons["lux.control.settings"]
        XCTAssertTrue(settings.waitForExistence(timeout: 10))
        let controls = app.descendants(matching: .any).matching(
            NSPredicate(format: "identifier BEGINSWITH %@", "lux.control.")
        )
        for _ in 0..<controls.count where !settings.hasFocus {
            if let focused = controls.allElementsBoundByIndex.first(where: \.hasFocus) {
                XCTAssertTrue(focused.isEnabled, focused.identifier)
                XCTAssertFalse(focused.frame.isEmpty, focused.identifier)
                if focused.identifier == "lux.control.seek_bar" {
                    remote.press(.down)
                } else {
                    remote.press(focused.frame.midX < settings.frame.midX ? .right : .left)
                }
            } else {
                remote.press(.down)
            }
        }
        XCTAssertTrue(settings.hasFocus)
    }

    private func selectMenuButton(_ button: XCUIElement, in menu: XCUIElement, remote: XCUIRemote) {
        XCTAssertTrue(button.waitForExistence(timeout: 5))
        for _ in 0...menu.buttons.count where !button.hasFocus {
            let focused = menu.buttons.allElementsBoundByIndex.first(where: \.hasFocus)
            remote.press(focused.map { $0.frame.midY < button.frame.midY ? .down : .up } ?? .up)
        }
        XCTAssertTrue(button.hasFocus, button.identifier)
        XCTAssertTrue(button.isEnabled)
        remote.press(.select)
    }

    func testAStreamPlaysAndTheRemoteReturnsToTheCatalogue() async throws {
        let stream = try await startServer()
        let app = launch(["-lux-url", stream, "-lux-autoplay"])
        waitForPlayback(app, "playback") { $0.state == "playing" && $0.position > 1 }

        let player = app.staticTexts["sample.report"]
        for _ in 0..<3 where player.exists {
            XCUIRemote.shared.press(.menu)
            _ = player.waitForNonExistence(timeout: 3)
        }

        XCTAssertFalse(player.exists)
        XCTAssertTrue(app.descendants(matching: .any)["sample.address"].firstMatch.waitForExistence(timeout: 10))
    }
    #endif
}
