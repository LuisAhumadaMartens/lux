# URL player

[ADR-0045](../adr/0045-render-apple-playback-from-sample-buffers-with-an-avplayer-capability-in-m7.md) renders Apple
playback from sample buffers and keeps `AVPlayer` as a capability for what only it provides: AirPlay video and,
later, HLS interstitials. This page describes how that capability fits the engine: the shape of the
[port contract](port-contract.md#url-player), how Umbra chooses a path, how the HTMLMediaElement-shaped API behaves
on it and which errors a caller sees. Nothing here is specific to Apple: the contract names a *URL player*, and
`AVPlayer` is the first platform player behind it.

## Two paths, one player

On the **pipeline path** Umbra fetches, demultiplexes and adapts, and pushes samples to the port's `Player`. On the
**URL-player path** the port's `UrlPlayer` is given the stream URL and the platform does all of that itself. The
API above them is the same `umbra::player::Player`, and both paths drive the same playback state machine, so events
arrive in HTML order on either.

The contract makes that possible by sharing everything that does not concern input:

| Concern | Shared through |
|---------|----------------|
| Control (seek, rate, pitch, volume, display settings, stop) | `penumbra::PlaybackControl`, the base of `Player` and `UrlPlayer` |
| Clock | `PlaybackControl::GetSnapshot`, read the same way on both paths |
| Events | `PlayerCallbacks` and `PlayerEvent`, with the same tickets and the same `CallbackDispatcher` |
| Presentation states | `StateChanged` with `kReady`, `kPresenting`, `kStarved` and `kEndOfStream`, with the same meaning |
| Errors | `PortError`, mapped by Umbra to the same [error catalogue](../reference/error-catalogue.md) |

What differs is where the description of the media comes from. On the pipeline path Umbra's own demuxer and
manifest parser know the duration, the tracks and what is buffered. On the URL-player path the port reports them in
a `UrlMediaDescription` and signals each change with a `MediaChanged` event.

Two alternatives were set aside. A URL player with its own callbacks and its own states would have needed a second
state machine in Umbra, and the two would have drifted. A URL input mode on the existing `Player` would have left
every sample call of that interface meaningless for one mode and given the description nowhere to live.

## Choosing a path

`umbra::pipeline::SelectPlaybackPath` decides once per load, from four inputs: the `playback.path` setting, the type
of the source, the port's `UrlPlayerCapabilities` and what the session needs.

| `playback.path` | Condition | Path | Reason |
|-----------------|-----------|------|--------|
| `pipeline` | always | pipeline | `requested` |
| `avplayer` | the port has a URL player and the source is HLS | URL player | `requested` |
| `avplayer` | the port has no URL player | load fails with `PlaybackPathUnavailable` | `no_url_player` |
| `avplayer` | the source is not HLS | load fails with `PlaybackPathUnavailable` | `unsupported_source` |
| `auto` | the session needs nothing from the URL player | pipeline | `default` |
| `auto` | a need is served by a declared feature and the source is HLS | URL player | `external_playback` or `interstitials` |
| `auto` | no need is served by a declared feature | pipeline | `no_url_player` |
| `auto` | a need is served, but the source is not HLS | pipeline | `unsupported_source` |

A session *needs* external playback when video is to be handed to an external receiver, and interstitials when the
stream's interstitials are to be presented natively. External playback is the reason when both are served. The
setting value keeps the name `avplayer` that ADR-0045 gave it; the code calls the path `url_player`.

`auto` never fails a load: when the URL player cannot serve the session it keeps the pipeline and says why. A
requested URL player that cannot play the source fails the load visibly instead of falling back, because the caller
asked for that path. The decision carries its reason, and the player reports both.

### Reporting the decision

`Player::Load` reports every decision as a `PlaybackPathDecided` metrics event and writes an info log record, "playback
path selected", with the fields `path` (`pipeline` or `url_player`) and `reason`. The statistics model keeps the
event, so `Player::Statistics(true)` returns `playback_path` and `playback_path_reason` in its unstable debug
extension, and `lux_player_get_statistics` returns them as `playback_path` and `playback_path_reason` with presence
bits 15 and 16. A metrics sink installed with `SetMetricsSink` receives the same event, so QoE pipelines can split their
numbers by path.

A load that has no decision clears both values: a player without a source, an empty source and a load that failed with
`PlaybackPathUnavailable`. Each later load replaces the previous decision, so the values always describe the load in
force.

## What the API does on the URL-player path

[URL-player emulation](../reference/url-player-emulation.md) lists every implemented member of the API with its
support on this path. It is generated from `umbra/player/url_player_emulation.toml`, and the generator fails when an
implemented row of the [conformance table](../reference/html-media-element-conformance.md) has no row there.

The states map as follows:

| URL player | HTMLMediaElement |
|------------|------------------|
| created, no description yet | `HAVE_NOTHING`, `loadstart` fired |
| first `MediaChanged` | `HAVE_METADATA`: `durationchange`, `resize`, `loadedmetadata` |
| `kReady` | `HAVE_ENOUGH_DATA`: `loadeddata` once, then `canplay` and `canplaythrough`; `seeked` after a seek |
| `kPresenting` | `playing` |
| `kStarved` | `HAVE_CURRENT_DATA`: `waiting` |
| `kEndOfStream` | `ended`, or a seek to the start when `loop` is set |
| later `MediaChanged` | `durationchange`, `resize`, `progress` and track events, for whichever part changed |
| `PortError` with `kFatal` | `error`, with the catalogue error of the [mapping](port-contract.md#url-player) |

The Apple port reports `kPresenting` once `AVPlayer`'s time has moved from where it was held, not as soon as
`timeControlStatus` says that it is playing: the status can change well before the clock does, and `kPresenting`
promises an [advancing clock](port-contract.md#presentation-states).

## Text tracks

`Player::text_tracks` lists the in-stream text tracks of the `UrlMediaDescription` beside the tracks the application
adds. The platform renders them, so they hold no cues and fire no `cuechange`. A descriptive track has the kind
`descriptions` and every other one `subtitles`.

The mode of a listed track drives the platform's selection:

- `showing` selects the track and sets the other in-stream tracks that were showing to `disabled`, because the platform
  renders at most one;
- `hidden` or `disabled` on the selected track turns in-stream text off;
- the same change on a track that is not selected asks the platform for nothing.

Until the application or the player's UI makes a choice, the modes follow the platform's own selection, which can come
from the viewer's system preferences. After a choice they no longer follow it, so a late report cannot undo the choice,
and a recreated URL player receives it again. On a port without `text_selection`, a change that needs the platform is an
[API gap](#api-gaps): the track returns to its previous mode, and `change` fires for both steps.

A new load removes the listed tracks and forgets the choice.

## API gaps

A member the path cannot honour fails visibly. The call returns its failure value, and a `warning` event carries
`UrlPlayerApiGap`, whose context names the `member` and the `gap`. Playback continues. There are three kinds:

- **Always.** Manual rendition selection (`SelectVideoTrack`): the platform player owns adaptation.
- **Without a feature.** Selecting an audio track, changing the mode of an in-stream text track and turning pitch
  preservation off are gaps only on a port whose capabilities do not declare the feature.
- **By value.** A playback rate outside the declared range, and a setting that steers Umbra's own pipeline (`abr.*`,
  `buffer.*`, `network.*` and the others the emulation page lists) when it is explicitly set.

A setting gap is reported when a source loads. A setting that applies live and is set during a session is reported at
once; one that applies on the next load waits for that load, which may take the pipeline path. Each setting is reported
once per load.

The platform player never fires `keystatuschange` or `drmsessionupdate`. A listener does not show that an app expects
them, because the C ABI listens to every event. The warnings therefore follow the configuration that would produce the
events on the pipeline path: a ClearKey licence server with no local keys. Both arrive after `loadstart`.

`umbra::pipeline::CheckUrlPlayerGap`, `CheckUrlPlayerRate` and `CheckUrlPlayerSetting` answer from the generated table
and the declared capabilities, so a gap is never decided by the platform's name.

## Limits of the path

- Umbra's transport is not used. The TLS policy, CMCD, retry and proxy settings have no effect, which is why
  `network.*` is listed as not honoured.
- The video is presented in a platform layer. There is no texture output and no current frame.
- Statistics are those of the snapshot. Bandwidth estimates and rendition history are absent.
- DRM on this path is not designed here. FairPlay arrives with M9 ([ADR-0005](../adr/0005-drm-scope.md)).
- Umbra does not read the manifest, so it does not see ad markers in the stream.
  [ADR-0086](../adr/0086-commit-one-ad-model-per-load-from-explicit-offers.md) decides what follows from that: the
  markers are not an ad signal on this path, and the platform is to present a stream's interstitials only for a
  load that offers the server-guided model. Neither half is built yet, so `AVPlayer` can play a stream's
  interstitials by itself today, outside Lux's clock and ad events
  ([#2302](https://github.com/LuisAhumadaMartens/Lux/issues/2302)).

## Build order

The contract, the fake URL player, the conformance suite, path selection, the gap policy, the emulation table, and the
binding are in place. The binding is `PlaybackStateMachine::LoadUrl`: the machine creates the port's `UrlPlayer`,
drives it through `PlaybackControl` and maps its states as in the preceding table, so seeking, rate, pitch, volume, the
clock, end of stream and error recovery take the same code as on the pipeline path. `kReady` is the only readiness
signal, so the machine reports `HAVE_ENOUGH_DATA` there and never `HAVE_FUTURE_DATA`. A recoverable port error creates
a new URL player that starts at the playhead. The machine raises the gaps of `SelectVideoTrack`, `SelectAudioTrack`,
`SelectTextTrack`, `preservesPitch` and `playbackRate`; a rate outside the declared range that arrives through the
default rate is clamped to the range with the same warning. `Player` raises the setting and DRM event gaps through
`PlaybackStateMachine::ReportUrlGap`.

`umbra::player::Player` makes the choice when a source loads. It reads the port's `UrlPlayerCapabilities` and the
`playback.path` setting and classifies the source from the `source.type_hint` setting, falling back to the URL
extension (`.m3u8` and `.m3u` are HLS, `.mpd` is DASH). Umbra does not fetch the stream to decide, so an HLS URL
without a telling extension needs `source.type_hint` set to `hls` before `avplayer` accepts it; with `auto` it keeps the
pipeline. `SelectPlaybackPath` then yields one of three outcomes:

- the pipeline, which loads exactly as before;
- the URL player, loaded through `PlaybackStateMachine::LoadUrl`;
- a failed load, raised through `PlaybackStateMachine::FailLoad` as `loadstart` followed by `error` with
  `PlaybackPathUnavailable` and the reason.

Every setting an integrator, user or source has set that the URL player does not honour (`CheckUrlPlayerSetting`)
becomes a `warning` with `UrlPlayerApiGap` right after `loadstart`. Defaults set by the port are not warnings.
`PlaybackStateMachine::SetBounds` keeps the punch-out bounds of the video layer and applies them to every URL player
the machine creates, including a recreated one. The loaded range maps to `suspend` and `stalled` as the emulation
page lists: `suspend` fires, and the network state becomes idle, when the loaded range covers the whole media or has
not grown across two checks three seconds apart while the playhead is buffered, and loading resumes when the range grows again.

## Implementation over AVPlayer

`penumbra/apple` implements the contract with `AvPlayerUrlPlayerProvider` and `AvPlayerUrlPlayer`, a `UrlPlayer`
over `AVPlayer` and `AVPlayerItem`. It declares HLS and these features: audio and text selection, a video ceiling
(`preferredMaximumResolution` and `preferredPeakBitRate`), pitch control (`audioTimePitchAlgorithm`), fast seek
(infinite seek tolerance) and the wall-clock anchor (`currentDate`). It does not declare external playback or
interstitials, so `allowsExternalPlayback` stays off until [#365](https://github.com/LuisAhumadaMartens/Lux/issues/365),
and it allows two players, one more than a hand-off needs. The rate range is 0.5 to 2.

The player reads `AVPlayer` by polling every 50 ms on a private serial queue instead of observing it. Every state change
is then decided in one place, on one queue, whichever thread AVFoundation would notify, and the contract's ordering
rules hold by construction. The host has to service the main run loop, because AVFoundation loads HLS through it and an item
never becomes ready in a process that does not.

| Contract rule | How the implementation meets it |
|---------------|---------------------------------|
| The first `MediaChanged` precedes `kReady` | The description is built once the item is ready to play and the audio and legible selection groups have loaded; only then does the player report it, and then `kReady` |
| `kReady` means the platform can present | The item is likely to keep up or its buffer is full, and no seek is pending |
| A positive rate takes effect at `kReady` | The player stays paused until `kReady` is reported, then sets the requested rate |
| `kStarved` and recovery | The time control status waits and the item cannot keep up; recovery reports `kReady`, and `kPresenting` when the player plays again |
| `kEndOfStream` once per generation | Playing at a positive rate, paused within 20 ms of the duration; a seek starts a new generation |
| `Seek` resets the clock at once | The snapshot reports the seek target until the platform completes the seek |
| A system pause is not a rate change | The player reports `kReady` and does not resume by itself |

Failures map through `MapAvPlayerError`, which walks the error and its underlying errors from the innermost and uses
the first it knows:

| Error | Category | Canonical code |
|-------|----------|----------------|
| `NSURLErrorDomain` -1001 | `kNetwork` | `kDeadlineExceeded` |
| `NSURLErrorDomain` -1008, -1100, -1101, and `CoreMediaErrorDomain` -12938 (HTTP 404) | `kNetwork` | `kNotFound` |
| `NSURLErrorDomain` -1013 | `kNetwork` | `kUnauthenticated` |
| `NSURLErrorDomain` -1014, -1102, `CoreMediaErrorDomain` -12660 (HTTP 403), `AVFoundationErrorDomain` -11835, -11836 | `kNetwork` | `kPermissionDenied` |
| other `NSURLErrorDomain` codes | `kNetwork` | `kUnavailable` |
| `AVFoundationErrorDomain` -11828, -11822 | `kSource` | `kUnimplemented` |
| `AVFoundationErrorDomain` -11821, -11829 | `kSource` | `kDataLoss` |
| any other error | `kSource` | an invalid argument, or unknown when no domain is known |

A failure before the player first reported `kReady` is `kFatal`. A network failure after that asks for `kRecreate`,
so Umbra starts a new URL player at the playhead.

`AvPlayerUrlPlayer::VideoLayer` returns the `AVPlayerLayer` that `SetBounds` positions and hides. Attaching it to a
view or layer tree belongs to the port that owns the surface.

### Provider conformance

The `penumbra_apple_url_player_test` target serves the `hls_controls` fixture over loopback HTTP.
`UrlPlayerConformance` exercises the AVPlayer provider. An integration test injects the provider into Lux's C++
player and checks the HTML event order from load through playback completion.

Run the suite in a macOS debug build configured with `LUX_PORT=apple`, or use the iOS Simulator preset. From the
repository root, set `SIMULATOR_UDID` to the identifier of a booted iPhone or iPad from `xcrun simctl list devices booted`.

```sh
cmake --preset apple-ios-simulator-arm64 -DLUX_PORT=apple -DLUX_BUILD_TESTS=ON \
  -DCMAKE_GTEST_DISCOVER_TESTS_DISCOVERY_MODE=PRE_TEST
cmake --build --preset apple-ios-simulator-arm64 --target penumbra_apple_url_player_test
test_bundle="$PWD/build/apple/apple-ios-simulator-arm64/penumbra/apple/penumbra_apple_url_player_test.app"
xcrun simctl spawn "$SIMULATOR_UDID" "$test_bundle/penumbra_apple_url_player_test"
```

`PRE_TEST` defers GoogleTest discovery so the build can link the simulator executable without running it on
macOS. The spawned process reads the fixture from the source tree.

## What remains

Two parts remain on [#364](https://github.com/LuisAhumadaMartens/Lux/issues/364):

1. **Video bounds.** No public call carries bounds to `SetBounds`; that call is a public API decision.
2. **Apple port.** The Apple port creates this provider, but hosting its video layer and verifying the integrated port
   on simulators and reference devices remain.

AirPlay video hand-off ([#365](https://github.com/LuisAhumadaMartens/Lux/issues/365)) then supplies the
external-playback need and moves a session between the paths with `UrlPlayerConfig::start_position`.
