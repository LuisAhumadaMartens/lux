# Android Kotlin SDK

The Kotlin SDK is the `:core` module (`cat.lux:lux-core`). `cat.lux.core.LuxPlayer` follows the shape of
`HTMLMediaElement` and sits on the [JNI bindings](android-jni.md). It draws nothing and holds no advertising code.
`cat.lux.core.LuxUi` gives a renderer the state of the controls, described under [UI projection](#ui-projection).

## Threads

A player belongs to the looper it was created on, the main looper by default. Create it, use it and close it on
that thread. State and events are published from the same thread. The suspending functions may be called from any
dispatcher, because they move to the player's looper themselves.

## State and events

| Member | Type | Content |
|--------|------|---------|
| `playbackState` | `StateFlow<LuxPlaybackState>` | Source, paused, ended, seeking, ready and network state, autoplay, loop, muted, volume, rate and error |
| `timeline` | `StateFlow<LuxTimeline>` | Current time, duration, buffered and seekable ranges |
| `tracks` | `StateFlow<LuxTrackList>` | The audio, video and text tracks |
| `events` | `SharedFlow<LuxQueueEntry.Event>` | Media events in order, each with its detail text |

`playbackState` and `timeline` are refreshed after a change made through the player and before each event is
published. `tracks` is read again after a new source, `load()`, a track selection, a change of a text track's mode
or a track added through the player, and before a track event, `emptied` or `loadedmetadata` is published. The
state flows hold the latest state, so a collector of `events` that runs late can read a later one. Position follows
the `timeupdate` cadence. `events` has no replay and drops nothing for a slow collector, whose entries wait in
memory. As in HTML, a new source or `load()` discards the events that Lux has not yet delivered. After `close()`
the state flows keep their last values.

Java callers, and Kotlin callers that do not use coroutines, set `LuxPlayer.listener` instead.

Errors have the shape that [the JNI bindings](android-jni.md) describe.

## Suspending calls

- `prepare(source)` sets the source, loads it and returns at `loadedmetadata`. A load error throws
  `LuxPlaybackException`. A new source, `load()`, a second `prepare` or `close()` cancels the call.
- `awaitPlay()` is `play()` as a promise: it returns when playback is allowed and throws `LuxPlayException` with the
  `play()` result otherwise. `close()` cancels it. The request identifiers from 2^62 up belong to this call, and
  `play(requestId)` rejects them.

## Tracks and cues

Collect `tracks` to follow the track lists. `audioTracks`, `videoTracks` and `textTracks` return snapshots, so
read them again after the matching track event.
`selectAudioTrack`, `selectVideoTrack` and `clearVideoTrackSelection` return whether the request was accepted.

A text track is addressed by its position in `textTracks`, which `addTextTrack` and `addTextTrackFromUrl` return.
The positions change when a new source replaces the tracks. `setTextTrackMode`, `activeCues`, `cues`, `addCue`,
`addBitmapCue` and `removeCue` take that position. A `LuxTextCue` or `LuxBitmapCue` without an `id` receives one,
and `addCue` and `addBitmapCue` return `null` when the track rejects the cue. `cues` lists styled cues only.
`addTextTrackFromUrl` throws with `LuxStatus.Unsupported` while the port has no HTTP transport.

## Ad breaks, timed metadata and captions

The `set…AdBreaks` calls, `reportClientSideAdBreak`, `endClientSideAdBreak`, `adBreaks`, `currentAdBreak`,
`canSkipAdBreak` and `skipAdBreak` mirror the C API. `currentAdBreakTime` is `NaN` outside a break.

`setAdTimeMapping` installs a `LuxAdTimeMapping` for a provider, such as server-side insertion, that alone knows how
stream time relates to content time. `null` removes it. Lux calls the mapping on the thread of the player, during its
own calls, and often: each method must answer at once and must not call back into the player. An exception from a
method is logged and cleared. A time that could not be converted is `NaN`, so `contentTime` is `NaN` and
`seekToContentTime` returns `false`. The identifier of a break may hold at most 256 bytes of UTF-8, and a longer one
counts as no break.

`adRestrictions` and `timedMetadata` are cold flows. Lux records these items only while at least one collector is
active, and both flows complete when the player closes.

`takeCaptionFrame()` returns the caption frame as JSON when it changed since the last call, and `null` otherwise.

## Lifecycle

`LuxLifecycleObserver` is optional. Add it to a `LifecycleOwner` to pause at `onStop`, subject to
`playback.lifecycle.pause_on_stop` (default true) and `playback.background.enabled` (default false), and to close
the player at `onDestroy`. A rotation destroys an
activity, so keep a player that must survive it in a `ViewModel` and leave the observer out. `LuxPlayer` is also
`AutoCloseable`.

## System media integration

The media session, audio focus and picture-in-picture are in the optional `:session` module; see
[Android system media integration](android-media-session.md).

## Settings

`cat.lux.settings.LuxSettings` is generated from [the settings schema](../reference/settings/README.md) and holds a
typed `LuxSettingKey` for every Android and Google TV key. Enumerated settings have their own Kotlin enumeration.
`getSetting`, `setSetting`, `setAppSetting` and `resetUserSetting` accept either a typed key or the key name.

## UI projection

`LuxUi(player, layout, rightToLeft)` attaches the [headless UI state machine](ui.md) to a player through the C ABI
of the [UI projection](ui-projection.md). It is the Android counterpart of the web `LuxUi` class: a renderer, such as
[the Compose one](android-compose.md), draws what it publishes and sends intents back. It decides no behaviour.

| Member | Content |
|--------|---------|
| `controls`, `menu`, `seekBar`, `focus`, `announcements`, `modes` | One `StateFlow` for each section of the view model |
| `send(intent, argument, value)`, `dispatchKey(name)` | Input, with the generated `LuxUiIntent` kinds and the shared keyboard map |
| `effects`, `listener` | Host effects, such as a fullscreen request or a custom control activation, in order |
| `notifyPresentation(mode)` | The presentation mode that the platform reached |
| `reportPresentationAvailable(mode, available)` | Whether the host can enter fullscreen or picture-in-picture. The `pip` control is shown only after the application reports it available, and the SDK does not report it itself |
| `registerControl`, `updateControl` | Application controls |
| `reportContexts`, `reportGamut` | The colour scheme, contrast, density, motion, dynamic range and gamut of the host, for the theme |
| `reportAdEvent` | What a provider that the host runs observed, so that the machine enters and leaves ad mode |
| `nowUs()` and `LuxUiSeekBar.positionUsAt(nowUs)` | The playhead between frames, on the machine's clock |

A `LuxUi` follows the thread rule of its player. It takes a new frame after each of its own calls and each time the
player drains its queue, and only a section that changed is read and published again. A renderer that collects
`seekBar` apart from `controls` therefore does not redraw the controls when the position moves. A player has at most
one `LuxUi`. `close()` detaches it and the player keeps playing; closing the player releases it.

A `SharedFlow` does not replay, so set `listener` or collect `effects` before the first intent that can raise one.

`reportAdEvent` takes the vocabulary of
[ADR-0077](../adr/0077-report-provider-ad-events-to-the-ui-over-the-c-abi.md). `podPosition` starts at zero, and a
time that is negative or `NaN` is unknown. The skip, pause and resume requests come back as effects.

The theme sections of the view model are not decoded yet.

[`LuxUiGoldenTest`](../../antumbra/android/core/src/test/kotlin/cat/lux/core/LuxUiGoldenTest.kt) decodes every
[shared state-machine vector](../../test/umbra/ui/golden) and writes it back, so a member that the decoder drops or
changes fails the test. [`LuxUiTest`](../../antumbra/android/core/src/test/kotlin/cat/lux/core/LuxUiTest.kt) covers
refresh, effects and lifetime against fake bindings, and
[`LuxUiBindingsTest`](../../antumbra/android/core/src/androidTest/kotlin/cat/lux/core/LuxUiBindingsTest.kt) runs
against the native library on an emulator.

## Themes

A UI draws the theme that `ui.theme.id` and `ui.theme.options` select, and follows them while it lives.
`LuxPlayer.registerTheme` adds a `.lux` bundle to the themes of a player and `LuxPlayer.themeReport` says why a
registration or a selection was refused ([UI projection](ui-projection.md#switching-and-registering-themes)). The
Compose renderer does not draw theme values yet.

## API compatibility

The module compiles in Kotlin's explicit API mode. Its public API is recorded in
`antumbra/android/core/api/lux-core.api`, and the Android workflow fails when the compiled classes differ from it.
After an intended change, update the file and commit it with the change:

```sh
cd antumbra/android
./gradlew :core:apiDump
```

Without an Android toolchain, take the file from the `kotlin-api-dump` artefact of the failed run.

The dump is built with the task classes of JetBrains' binary compatibility validator, registered by hand because
its plugin creates no tasks with the Kotlin support built into Android Gradle Plugin 9. The generated
`cat.lux.settings` package is left out: the schema's alias and removal rules already govern settings keys, and each
new setting would otherwise change the dump.

## API coverage

[Kotlin binding coverage](../api/kotlin/bindings-coverage.md) records how each public player declaration, event,
type and C ABI function is reached from Kotlin, or why it is not. `tools/android/kotlin_coverage.py` generates it
and checks it against the C++ headers, the JNI sources and the recorded public API. The `kotlin_bindings_coverage_test`
CTest and the Android tooling tests fail when something new is neither bound nor excluded, when a named Kotlin member
is missing, or when the report is out of date. After adding the binding or the exclusion, regenerate the report:

```sh
python3 tools/android/kotlin_coverage.py --output
```

## API reference

[ADR-0022](../adr/0022-documentation-site-and-api-reference.md) keeps the descriptions out of the sources.
[`docs/api/kotlin/sdk.md`](../api/kotlin/sdk.md) holds one entry for each public declaration that is written by hand.
The declarations in `antumbra/generated` take their text from the settings schema, the error catalogue, the ABI
schema and the [C API reference sidecar](../api/cpp/lux/c_api.md). `tools/android/kotlin_reference.py` adds the text
as KDoc to a copy of the sources under `core/build`, which Dokka reads with undocumented declarations and warnings
treated as failures. The `cat.lux.port` package is the platform port and is left out.

The `kotlin_reference_test` CTest fails, without an Android toolchain, when a public declaration has no description,
when an entry names no declaration or appears twice, and when an entry repeats a generated description. After adding
a public declaration, add its entry:

```sh
python3 tools/android/kotlin_reference.py --check
```

With an Android toolchain, build the pages into `core/build/dokka/html`:

```sh
cd antumbra/android
./gradlew :core:dokkaGeneratePublicationHtml
```

The Android workflow builds them and uploads the `kotlin-api-reference` artefact. They are not on the site yet.

## Tests

The JVM tests in `core/src/test` drive the player through fake bindings and a fake looper, including a Java caller.
The instrumented tests in `core/src/androidTest` run the same surface against the native library on an emulator.
