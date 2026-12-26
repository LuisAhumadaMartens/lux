# Apple platforms with SwiftPM

**Package and product names may change before 1.0.0.** No package is published before then, and the Swift SDK is not
released; see [ADR-0041](../adr/0041-releases-and-package-publication.md). Until then you build the XCFramework from a
checkout and link it into a Swift package through a local-path binary target.

This guide takes you from a checkout to a Swift package that plays a stream, shows its picture, and observes its
events. It is honest about the state of the platform: the package ships the Apple playback port, and a simulator test
plays an H.264 MP4 clip over HTTP to its end. Playback on physical devices has not been verified. The SwiftUI control
overlay exists; see [SwiftUI renderer](../architecture/swiftui-renderer.md).
[Apple binary packaging](../architecture/apple-packaging.md) tracks what ships.

## Prerequisites

- macOS with Xcode 26.6 or newer. The deployment floor is iOS 17.0 and tvOS 17.0 ([ADR-0039](../adr/0039-compatibility-matrix-and-support-tiers.md)).
- A bootstrapped vcpkg checkout, as the [contributing guide](https://github.com/LuisAhumadaMartens/Lux/blob/main/CONTRIBUTING.md) describes.

## Build the XCFramework

```sh
cmake --workflow --preset apple-xcframework
```

The result is `build/apple/Lux.xcframework` with four slices: `ios-arm64`, `ios-simulator-arm64`, `tvos-arm64` and
`tvos-simulator-arm64`. Each slice carries the static Lux archive, the public C ABI header, a Clang module map and
`PrivacyInfo.xcprivacy`. Set `LUX_APPLE_SLICES` to a semicolon-separated subset to build fewer slices.

The same build writes `build/apple/ui/<slice>/LuxIcons.bundle`. An app with playback controls copies the bundle for
its target into its resources.

## Add it to a package

The package in [`tools/apple/swiftpm-consumer`](https://github.com/LuisAhumadaMartens/Lux/tree/main/tools/apple/swiftpm-consumer)
is the template. Copy the archive into its `Frameworks` directory and declare a binary target beside your own target:

```swift title="tools/apple/swiftpm-consumer/Package.swift"
// swift-tools-version: 6.0
import PackageDescription

let package = Package(
    name: "LuxConsumer",
    platforms: [
        .iOS(.v17),
        .tvOS(.v17)
    ],
    products: [
        .library(name: "LuxConsumer", targets: ["LuxConsumer"]),
        .library(name: "LuxPlayerUI", targets: ["LuxPlayerUI"])
    ],
    dependencies: [],
    targets: [
        .binaryTarget(name: "Lux", path: "Frameworks/Lux.xcframework"),
        .binaryTarget(name: "LuxConformance", path: "Frameworks/LuxConformance.xcframework"),
        .target(name: "LuxConsumer", dependencies: ["Lux"]),
        .target(name: "LuxPlayerUI", dependencies: ["LuxConsumer", "Lux"]),
        .testTarget(
            name: "LuxConsumerTests",
            dependencies: ["LuxConsumer", "LuxPlayerUI", "Lux", "LuxConformance"],
            resources: [.process("Resources")]
        )
    ]
)
```

`LuxConformance` is the test-only driver behind the repository's
[API conformance tests](../architecture/apple-packaging.md#api-conformance-on-the-simulators). It is never released,
so your package leaves that binary target and its test dependency out.

The XCFramework build stages this package in `build/apple/swiftpm-consumer` with the generated test resources.
The package builds in Swift 6 language mode. Release automation will generate the URL-and-checksum manifest in the
distribution repository when a package is published, as [ADR-0012](../adr/0012-repository-topology-and-packaging.md)
requires.

## Create a player and observe events

`LuxPlayer` is a `@MainActor` class over the [C ABI](../adr/0038-sdk-bindings-through-a-public-c-abi.md). It mirrors the
`HTMLMediaElement` contract: `setSource`, `load`, `play`, `pause`, `currentTime`, `duration`, `buffered`, `seekable`,
`volume`, `playbackRate` and the live accessors `isAtLiveEdge`, `liveLatency` and `seekToLive`. Events arrive as an
`AsyncStream<LuxEvent>`, one case per `HTMLMediaElement` event name.

## Change settings

`setting(for:)` reads a setting, `setSetting(_:for:)` writes the user layer, `setAppSetting(_:for:)` writes the app
layer and `resetUserSetting(for:)` clears the user value. `LuxSettings` has a typed `LuxSettingKey` for every setting
of the [settings reference](../reference/settings/README.md) that applies to iOS, iPadOS or tvOS, generated from the
same schema. The compiler then checks the type of each value, and enumerated settings have their own Swift enum:

```swift
try player.setSetting(150, for: LuxSettings.textFontSizePercent)
try player.setSetting(.ambient, for: LuxSettings.audioSessionCategory)
let languages: [String] = try player.setting(for: LuxSettings.tracksAudioPreferredLanguages)
```

The engine validates every value. A typed setter throws `LuxSettingError`, which names the setting and describes the
values it accepts, and the previous value stays in force. Durations are whole milliseconds and byte sizes are bytes, as
the key names and the reference say. The same methods also take the key as a string with a string value.

The following function sets a setting, subscribes before it requests playback so that no event is missed, and returns
the observation task. Cancel the task when you stop observing, and keep the player alive until then. `load()`
requests the load and does not wait for readiness. `load(_:)` sets the source, then returns once its metadata is
loaded or throws a `LuxMediaError`; a load that another call replaces throws one with code 1, and with
`setPreload(.none)` it returns as soon as the fetch is suspended. `play()` is asynchronous, like the promise of
`HTMLMediaElement.play()`: it returns once playback has started and throws `LuxPlayError`, with a reason and the media
error when there is one, when the player rejects the request. Cancelling the task that awaits `load(_:)` or `play()`
stops the wait and leaves the request in place.

```swift title="tools/apple/swiftpm-consumer/Tests/LuxConsumerTests/PlaybackExample.swift"
import LuxConsumer

@MainActor
func startPlayback(_ player: LuxPlayer, source: String) async throws -> Task<Void, Never> {
    try player.setSetting(true, for: LuxSettings.textEnabled)
    try player.setSource(source)
    let events = player.events
    let observer = Task { @MainActor in
        for await event in events {
            if case let .timeUpdate(_, currentTime, duration) = event {
                print(currentTime, duration)
            }
        }
    }

    do {
        try player.load()
        try await player.play()
        return observer
    } catch {
        observer.cancel()
        throw error
    }
}
```

A call that the engine rejects throws a `LuxError`. Playback failures arrive as an `error` event; read them with
`mediaError()`, which returns a `LuxMediaError` with the `MediaError` code (1 to 4) and the engine's message, which
names the catalogue code, such as `LUX-1006`. Look that code up in the [error catalogue](../reference/error-catalogue.md).

## Observe state in SwiftUI

`player.state` is a `LuxPlayerState`, an `@Observable` object with one property for each value of the media element,
such as `isPaused`, `currentTime`, `duration`, `volume` and the track lists. A SwiftUI view updates when a property it
reads changes, so a view that reads only `isMuted` is left alone while `currentTime` advances. Pass the state to the
views that show it and keep the player with whatever owns playback:

```swift title="tools/apple/swiftpm-consumer/Tests/LuxConsumerTests/StateExample.swift"
import LuxConsumer
import SwiftUI

struct PlaybackStatus: View {
    let state: LuxPlayerState

    var body: some View {
        HStack {
            Image(systemName: state.isPaused ? "pause.fill" : "play.fill")
            if state.duration.isFinite {
                ProgressView(value: min(state.currentTime, state.duration), total: state.duration)
            }
        }
    }
}
```

The state is read-only. Change the player through its methods and the state follows: a call that changes a value
updates it before returning, and changes that come from the engine arrive with its events. `currentTime` therefore moves
once per `timeupdate` event; read `player.currentTime` to sample the position at any moment. `close()` returns the state
to that of an empty media element.

## Read tracks and statistics

`audioTracks`, `videoTracks`, `textTracks` and `statistics` return `Sendable` value snapshots, so they can be passed to
other tasks. A snapshot does not change after you read it. Read the track lists again after an `audioTracksChange`,
`videoTracksChange` or `textTracksChange` event. `selectAudioTrack(_:)` and `selectVideoTrack(_:)` take a track's `id`
and return `false` when the player refuses; `clearVideoTrackSelection()` returns video selection to the player. A text
track can have an empty `id`, so `setTextTrackMode(_:at:)` takes its position in `textTracks`. Cues are not part of the
snapshot.

A statistic that the player has not measured is `nil`, not zero. The values under `statistics.unstableDebug` can
change meaning in any release.

## Show the picture

`LuxVideoView`, in the `LuxPlayerUI` product, is the SwiftUI view that shows a player's picture. Put it under the
controls:

```swift
ZStack {
    LuxVideoView(player: player, captionBottomInset: controls.controlBarHeight)
    LuxPlayerControls(model: controls)
}
```

The view gives its layer to the player, which adds the video layer under it and keeps it the size of the view. The video
keeps its aspect ratio inside those bounds. A player has one video output, so the view that attached last shows the
picture, and dismantling an older view leaves it there. UIKit apps use `LuxVideoUIView` and set its `player` to `nil`
when they are done with it, because the player holds the view's layer until then. Apps that manage layers themselves
call `setVideoOutput(_:)` with any `CALayer`. Remote `http` and `https` sources need no extra set-up beyond your app's
App Transport Security rules.

The player runs its engine from a task on the main actor, which starts when you set a source and stops when you close
the player.

### Captions

The view draws the caption and subtitle tracks whose mode is `showing`, so selecting a track in the controls menu or
with `setTextTrackMode(_:at:)` is all an app does. `captionBottomInset` is the height the control bar covers at the
bottom of the view; captions that would go under it move up. `captionOverrides` replaces the caption size, text colour
and background tokens. What the viewer chooses under Subtitles and Captioning in the system settings replaces the
author's styling field by field. The overlay is a view of the app, so it does not appear in the Picture in Picture
window. See [Captions](../architecture/swiftui-renderer.md#captions) for what is drawn.

### Fullscreen

`LuxPlayerView` is the picture, the controls and an ad slot in one view, and it performs fullscreen itself. Add
`.ignoresSafeArea()` to fill the screen with it; the controls stay inside the safe area.

```swift
LuxPlayerView(player: player, model: controls, fullscreenOrientation: .landscape)
```

Playback, captions and the selected tracks carry over, because the same views move into and out of fullscreen. The
model's `effectHandler` no longer receives the fullscreen and inline requests, but it still receives the others. iPhone
turns to `fullscreenOrientation`, so the app has to support that orientation in its `Info.plist`. A view passed as
the ad slot does not see the SwiftUI environment around `LuxPlayerView`, so apply the environment values and objects it
reads inside the view builder. The
[renderer page](../architecture/swiftui-renderer.md#player-view-and-fullscreen) describes the layers, Back and Picture
in Picture.

## Lock screen, Picture in Picture and AirPlay

Nothing appears in system playback until the app asks for it. Create the adapters next to the player and keep them:

```swift
let nowPlaying = LuxNowPlaying(player: player, metadata: LuxNowPlayingMetadata(title: "Episode 1"))
let pictureInPicture = LuxPictureInPicture(player: player, layer: videoView.layer)
pictureInPicture.start()
```

With `LuxPlayerView`, pass `allowsPictureInPicture: true` instead of creating the Picture in Picture adapter yourself.
The view then owns it:

```swift
LuxPlayerView(player: player, model: controls, allowsPictureInPicture: true)
```

The built-in controls show a Picture in Picture button while the view has a system window to open and `ui.pip.enabled`
is on, so an app needs no button of its own. Lux's controls are suspended while the window is open, and the viewer
returns with the window's own button. To enter from elsewhere in your app, send the request with
`controls.send(.togglePictureInPicture)`. The window closes when the view goes away. To keep it open after your player screen has gone, host `LuxVideoUIView`
yourself and create the adapter for its layer, as in the first example.

`LuxNowPlaying` fills the lock screen and Control Centre and answers headphones and the Siri Remote.
`LuxPictureInPicture` takes the layer you gave to `setVideoOutput(_:)`, which for `LuxVideoUIView` is the view's own
layer. `LuxRoutePickerView` from `LuxPlayerUI` is the AirPlay button. Add `audio` to `UIBackgroundModes`, or playback
stops in the background and Picture in Picture does not open.

## Load over your own network stack

`LuxPlayer(httpTransport:)` takes a `LuxHTTPTransport` that carries every HTTP and HTTPS request of the player:
manifests, media, licences and text tracks. Use it for an application's own client, cache, pinning or signing. The
transport sees every request header, including credentials, and it owns certificate checks, cookies, proxies and
redirects. Such a player never uses `AVPlayer`, so setting `playback.path` to `avplayer` fails the load and AirPlay
through that path is unavailable.

`start(_:exchange:)` must return without blocking and must not call the player. Answer through the exchange from any
thread, and report `isBuffered` when the whole body arrives before you hand it over, as this `URLSession` example
does. The [C ABI reference](../api/cpp/lux/c_api.md) states the full contract.

```swift title="tools/apple/swiftpm-consumer/Tests/LuxConsumerTests/HTTPTransportExample.swift"
import Foundation
import LuxConsumer

final class SessionTransport: LuxHTTPTransport {
    private let session: URLSession

    init(configuration: URLSessionConfiguration = .ephemeral) {
        session = URLSession(configuration: configuration)
    }

    func start(_ request: LuxHTTPRequest, exchange: LuxHTTPExchange) -> any LuxHTTPTask {
        guard let url = URL(string: request.url) else {
            try? exchange.fail(.invalidRequest)
            return SessionTask(task: nil)
        }
        var native = URLRequest(url: url)
        native.httpMethod = request.method == .post ? "POST" : request.method == .head ? "HEAD" : "GET"
        native.httpBody = request.body.isEmpty ? nil : request.body
        for header in request.headers {
            native.setValue(header.value, forHTTPHeaderField: header.name)
        }
        if let range = request.range {
            let end = range.length.map { String(range.offset + $0 - 1) } ?? ""
            native.setValue("bytes=\(range.offset)-\(end)", forHTTPHeaderField: "Range")
        }
        let task = session.dataTask(with: native) { data, response, error in
            guard error == nil, let response = response as? HTTPURLResponse else {
                try? exchange.fail((error as? URLError)?.code == .timedOut ? .timeout : .connection)
                return
            }
            let headers = response.allHeaderFields.map { name, value in
                LuxHTTPHeader(name: "\(name)", value: "\(value)")
            }
            do {
                try exchange.respond(LuxHTTPResponse(
                    status: response.statusCode,
                    headers: headers,
                    finalURL: response.url?.absoluteString,
                    isBuffered: true
                ))
                try exchange.receive(data ?? Data())
                try exchange.finish()
            } catch {
                try? exchange.fail(.connection)
            }
        }
        task.resume()
        return SessionTask(task: task)
    }
}

final class SessionTask: LuxHTTPTask {
    private let task: URLSessionDataTask?

    init(task: URLSessionDataTask?) {
        self.task = task
    }

    func cancel() {
        task?.cancel()
    }

    func pause() {
        task?.suspend()
    }

    func resume() {
        task?.resume()
    }
}
```

A build that links no platform port throws `LuxError.unsupported` from this initialiser.

## Run the tests on a simulator

The package's `LuxConsumer-Package` XCTest scheme runs on the iPhone, iPad and Apple TV simulators that
`tools/apple/simulator-matrix.json` lists. The path-filtered Apple workflow builds the XCFramework once, shares it
between the simulator jobs and uploads each `.xcresult` bundle. Simulators cannot validate hardware decode, Picture
in Picture, AirPlay or FairPlay; those need devices.

The Apple workflow also runs the `LuxRemote` UI test scheme on simulators without sanitisers. On iPhone and
iPad it audits the SwiftUI control overlay with XCTest. On Apple TV it exercises Siri Remote navigation.
From the staged Swift package, run the UI tests with the identifier of a booted iOS simulator:

```sh
xcodebuild test -project RemoteTesting/LuxRemote.xcodeproj -scheme LuxRemote \
  -destination "platform=iOS Simulator,id=$SIMULATOR_ID" -parallel-testing-enabled NO ARCHS=arm64
```

## What is not here yet

- Playback verified on physical devices, and local `file` sources.
- Typed settings structs generated from the schema; the wrapper takes string values today.
- A Homebrew-style one-line install. Packages arrive with 1.0.0.

[Apple system integration](../architecture/apple-system-integration.md) describes how the Swift SDK joins Now Playing,
Picture in Picture and AirPlay.
