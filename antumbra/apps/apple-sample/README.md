# Lux sample for iPhone, iPad and Apple TV

A reference embedder for the Swift SDK. One target builds a universal iPhone and iPad app and an Apple TV app. It
depends only on the public `LuxConsumer` and `LuxPlayerUI` products and holds no playback, streaming or ad logic,
as [ADR-0012](../../../docs/adr/0012-repository-topology-and-packaging.md) requires. It is not a product and is not
published to the App Store.

**Package and product names may change before 1.0.0.**

## What it does

- Lists the unprotected streams of the [conformance manifest](../../../test/conformance/manifest.yaml) and plays a
  typed or pasted address.
- Plays with `LuxPlayerView`, so seeking, audio and caption selection, fullscreen and the settings menu come from the
  SDK.
- Generates its settings screen from the [settings schema](../../../settings/schema) with the same descriptors as the
  web settings panel. A value applies to the next stream opened. The app stores the values, and never stores the SRT
  stream ID.
- Offers Picture in Picture and the AirPlay route button, and publishes the stream to Now Playing. The settings screen
  switches Picture in Picture (`ui.pip.enabled`, `ui.pip.auto_enter`) and Now Playing (`ui.now_playing.enabled`).
- Shows playback statistics over the video and keeps a playback log, which iPhone and iPad can share.

## Build and run

Build the Apple slices and the Swift package first, as described in
[Apple binary packaging](../../../docs/architecture/apple-packaging.md). The simulator slices are enough:

```sh
cmake --preset apple-xcframework -DLUX_APPLE_SLICES="ios-simulator-arm64;tvos-simulator-arm64"
cmake --build --preset apple-xcframework
```

Then generate the catalogue, the settings descriptors, the icons and the test stream. Python 3.11 or newer is
needed. The output goes to `Generated/`, which is not committed, so run this again after a change to any of its
sources.

```sh
python3 tools/apple/sample_app.py prepare
```

Open `LuxSample.xcodeproj`, choose the `LuxSample` scheme and a simulator, and run. A device build also needs your
own signing team and the device slices.

## Play a local stream

Type or paste the address on the first screen. The app allows plain HTTP on the local network. The simulator shares
the Mac's network, so a server on the Mac is reachable at `127.0.0.1`. The server must answer HTTP range requests for
a stream that addresses byte ranges, such as [the test stream](../../../test/fixtures/apple_sample).
`python3 -m http.server` does not.

## Drive it from a test

The app reads these launch arguments. The conformance runs use them to open a stream and collect the result.

| Argument | Effect |
|---|---|
| `-lux-stream <id>` | Open the manifest entry with this ID. |
| `-lux-url <address>` | Open this address. It takes precedence over `-lux-stream`. |
| `-lux-autoplay` | Start playback once the stream has loaded. |
| `-lux-setting <key>=<value>` | Set a setting for this launch. May be repeated. |
| `-lux-report` | Show the playback report on screen. |

The app writes the report to `Documents/lux-result.json` each time it changes, with or without `-lux-report`. It
holds `stream`, `state` (`loading`, `paused`, `playing`, `ended` or `failed`), `position` and `duration` in seconds,
the `audio` and `captions` languages, whether a `video` track is selected and `error`. The `seeking` field is true
while a seek is in progress. A launch with `-lux-setting` or `-lux-report` neither reads nor changes the stored
settings.

```sh
xcrun simctl launch booted cat.lux.sample -lux-autoplay -lux-stream apple-bipbop-advanced-hls
cat "$(xcrun simctl get_app_container booted cat.lux.sample data)/Documents/lux-result.json"
```

## Tests

```sh
python3 tools/apple/sample_app.py check
python3 -m unittest discover -s tools/apple -p 'test_sample_app.py'
xcodebuild test -project antumbra/apps/apple-sample/LuxSample.xcodeproj -scheme LuxSample \
  -destination "platform=iOS Simulator,name=<simulator>" ARCHS=arm64
```

`check` fails when the app imports anything beyond the public products and the system UI frameworks, names a media,
network or advertising type, calls the C ABI, links a binary, or depends on another package.

The UI tests serve [the test stream](../../../test/fixtures/apple_sample) from the test runner. On iPhone and iPad
they go from the catalogue to playback, seek, change the audio language, enable captions, show the statistics, leave
the player and open the log. On iPad the same flow enters and leaves Picture in Picture; the iPhone simulator has none.
They also enter fullscreen, rotate and leave it, and check that playback, the captions and the audio language carry
over. On Apple TV they play a stream and return with the remote.

The conformance tests in the same target play the remote streams of the manifest and need the network. Add
`-skip-testing:LuxSampleUITests/ConformanceTests` to leave them out, or see
[Stream conformance on the simulators](../../../docs/architecture/apple-packaging.md#stream-conformance-on-the-simulators).

## Not there yet

These need work in the SDK, not in the app.

- The SDK's controls have no Picture in Picture button
  ([#2246](https://github.com/LuisAhumadaMartens/Lux/issues/2246)), so the app puts its own in the navigation bar.
- Now Playing, automatic Picture in Picture and AirPlay have not been checked on a device.
- There is no IMA product ([#214](https://github.com/LuisAhumadaMartens/Lux/issues/214)), so the app has no
  advertising tags.
- There is no release pipeline ([#273](https://github.com/LuisAhumadaMartens/Lux/issues/273)). Apple CI keeps the
  simulator builds as workflow artefacts.
