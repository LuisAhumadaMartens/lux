# Penumbra interface

[ADR-0016](../adr/0016-penumbra-port-contract.md) chooses a push-model **player**: Umbra owns networking,
demuxing and ABR; the port owns decode, pacing, presentation, synchronisation and statistics. A shared reference
player will implement that contract from decoders and sinks. These headers define both paths, not the reference
player implementation. The conformance kit (#71) is described in the [porting guide](porting-guide.md).

## Placement and versioning

`penumbra::interface` remains header-only. `include/penumbra/interface/` contains installed C++20-only media and
contract value types (`port_types.h` and `interface.h`). The abstract port interfaces and callback dispatcher
live in **non-installed** `internal_include/penumbra/interface/`: they use `absl::Status`, `absl::StatusOr` and
`absl::AnyInvocable` under ADR-0018/ADR-0013. In-tree ports and Umbra see both directories through the same
target. No Penumbra header includes Umbra or platform headers.

This is the existing [public-header boundary](overview.md#public-headers), not an exception for Abseil in an
installed header. The layering allowlist now checks the installed and internal directories separately; the
internal directory permits only standard headers, Abseil and Penumbra interface headers. Abseil links and
internal include paths are build-only, never exported to installed consumers.

`penumbra::kApiVersion` is **41**. Version 1 was the player, component and platform-hook contract. Version 2
(#84, #73, ADR-0026 and ADR-0027) replaced `ComponentFactory::CreateVideoDecoder` and `CreateAudioDecoder` with
`GetDecoderCandidates` and `CreateDecoder`, added `PlayerConfig.decoder`, and added the HTTP transport and
stream-provider interfaces below, whose new pure virtual methods on `Port` are source-incompatible.
`PlayerConfig.api_version` and
`PortLimits.api_version` must match it. Version 3 added a port byte-budget query and a normal memory-pressure signal. Version 4 (#322, ADR-0025) added the optional fallback-demuxer slot, `FallbackDemuxerProvider`, which `Port` implements. Version 5 added VP8, Vorbis and Theora codec identifiers. Version 6 added sample framing to `StreamInfo`: H.264 and HEVC declare Annex B or length-prefixed NAL units and their length-field size, while AAC declares raw access units or ADTS headers. Version 7 adds `Port::GetCryptoProvider`, an optional AES-128-CBC capability that returns null when unsupported. Version 8 adds H.273 colour, HDR static metadata and Dolby Vision configuration to `VideoInfo`, plus HDR dynamic metadata on encoded samples. Version 9 adds `PlayerConfig.allow_preroll` and `Port::SetControlTaskRunner` for control-sequence binding and preroll before playback. Version 10 adds pitch-preservation control to `Player` and the initial playback rate and audible playback-rate bounds to `PlayerConfig`. Version 11 adds caption preference queries and a change observer. Version 12 adds optional sibling-file enumeration to byte-stream providers for local subtitle discovery. Version 13 adds `HttpTransport::SetTlsPostQuantumMode` and optional TLS version and key-exchange-group values to HTTP completion metrics. Version 14 adds a per-instance CA bundle argument to `CreateDefaultPort`. Version 15 adds `AudioPreferenceProvider::GetAudioPreferences`, which `Port` implements with a default that expresses no preference. Version 16 adds `PlayerState::kStarved` and makes the meaning of `kReady` and `kPresenting` normative ([presentation states](#presentation-states)). Version 17 (ADR-0053) adds `Player::TruncateTrack` and `PortLimits::truncation_guard`, with which a port that holds a deep platform buffer gives one track's media back ([track switching](track-switching.md)); the call has a default that returns `kUnimplemented` and the guard is unset by default, so a port that cannot truncate needs no code. Version 18 (ADR-0055) adds `penumbra::Timeline`, `PlayerConfig::timeline` and `Player::SetTimeline` ([timeline](#timeline)); the call has a default that returns OK, so a port that decodes itself needs no code. `PlayerConfig.sync` (`SyncSettings`, with the audio offset and the frame-drop lateness threshold) is an additive value field whose defaults preserve old behaviour, so it keeps the version. `PlayerConfig.evidence`, an optional recorder for [playback evidence](#playback-evidence) that is null by default, keeps it for the same reason. `PlaybackSnapshot.output` (`OutputConditions`, ADR-0054) is an additive value field whose default means an unknown display and no overload, so it keeps the version as well. Version 19 adds `HttpMetrics::network_interval`, an optional measurement of when a body crossed the network, which changes what Umbra measures the link over; it is unset by default, so a port whose chunk times are network arrival times needs no code. Version 20 (#379) adds `penumbra::DisplaySettings`, `PlayerConfig::display`, `Player::SetDisplaySettings`, `VideoSink::SetVideoInfo` and `VideoSink::SetDisplaySettings` ([display settings](#display-settings)), with which Umbra, not the port's own options, decides the display policy; the three calls have defaults that do nothing, so a port with no display to match needs no code. Version 21 (#237) adds `CryptoProvider::CreateAes128Cipher`, an optional raw AES-128 cipher with CTR and unpadded CBC decryption for CENC `cenc` and `cbcs` samples; it returns null by default, so a port without it needs no code, and Umbra then has no way to decrypt CENC samples on that port. Version 22 adds `Port::GetDeviceMemorySignals`, which reports a low-RAM flag, total physical memory or a browser memory estimate for [memory profile](memory-profiles.md) selection; its default reports no signal, so a port that knows nothing about the device needs no code. Version 23 (ADR-0061) adds `OutputModes`, `DecodingCapability::output_modes` and `PlayerConfig::output_mode`: a capability answer lists every output mode that can present a stream, and Umbra commits one mode for a load, which the port honours. Version 24 (#364, ADR-0045) adds the optional [URL player](#url-player): `UrlPlayerProvider`, which `Port` implements, `UrlPlayer`, the `PlaybackControl` base that `Player` and `UrlPlayer` share, the `MediaChanged` alternative of `PlayerEvent::detail` and the `kNetwork` and `kSource` error categories; the provider has defaults that declare no URL player, so a port without one needs no code beyond following the wider event variant where it spells that type. Version 25 (#149, ADR-0064) adds `PortLimits::may_refuse_start` and gives a `PortError` with `kPermissionDenied`, `kPlatform` and `kTransient` the meaning of a [refused start](#refused-starts); the field defaults to false, so a port whose platform never refuses needs no code. Version 26 (#1506, ADR-0066) adds `CryptoProvider::ComputeHash` and `HashAlgorithm`, an optional one-shot MD5 or SHA-256 digest that RTSP Digest authentication calls instead of hashing in Penumbra; it reports failure by default, so a port that serves no RTSP needs no code, and RTSP Digest authentication then fails with an unauthorised error on that port.
Version 27 adds `AudioSink::OutputLatencyIncludesQueue` for sinks that measure the delay to the first frame of the latest read. Version 28 (#1769, ADR-0069) adds `HashAlgorithm::kSha384`, `CryptoProvider::VerifySignature`, `SignatureAlgorithm` and `SignatureVerdict`, an optional strict verification of ECDSA P-256, ECDSA P-384 and Ed25519 signatures that theme-bundle signature checking calls; it reports `kUnsupported` by default, so a port that checks no signatures needs no code, and a signed bundle then loads as unverified there.
Version 29 (#205, ADR-0074) adds `PlaybackRequested`, the `PlayerEvent::detail` alternative with which a port asks Umbra to pause or resume playback, `AudioSessionSettings`, `PlayerConfig::audio_session` and `PlaybackControl::SetAudioSessionSettings` ([platform playback requests](#platform-playback-requests)); the call has a default that returns OK and a port that never asks needs no code beyond following the wider event variant where it spells that type. Version 30 (#134, maintainer decision 10) adds `SubtitleCharsetConverter` and `Port::GetSubtitleCharsetConverter`, an optional [subtitle character conversion](#subtitle-character-conversion) for Shift_JIS and GB18030; the call returns null by default, so a port without a converter needs no code, and Umbra then decodes SubRip tracks with its own encodings only.
Version 31 (#185, ADR-0076) adds `Port::SetVideoOutput` and `VideoFrameSource::TakeDueFrameAhead` ([video output](#video-output)); the first returns `kUnimplemented` by default, so a port that draws into its own layer or window needs no code, and a sink that draws the frame due now has no use for the second.

Version 32 (#1742, ADR-0070) adds `VideoFit` and `DisplaySettings::fit`, the value of `ui.video.fit` that a presenter applies to the picture ([display settings](#display-settings)); the field defaults to `kContain`, which is the earlier behaviour, so a port that never fits a picture differently needs no code beyond following the wider structure.
Version 34 (#209, ADR-0078) adds
`PortServices`, a last argument of `CreateDefaultPort` that carries services supplied by the application
([application services](#application-services)).

Version 35 (#219, ADR-0046) adds `PlaybackRateSupport` and `PortLimits::playback_rates`, with which a port declares the lowest and highest playback rate that it honours and the granularity of the rates between them. The default is continuous from 0.25 to 4, so a port that honours that range needs no code. Umbra narrows the live catch-up band to the declaration ([live latency](live-latency.md#wiring)). A port without rate control sets both bounds to 1.

Version 36 (#140) adds `SystemFontProvider` and `Port::GetSystemFontProvider`, an optional lookup of [system fallback fonts](#system-fallback-fonts); the call returns null by default, so a port without one needs no code, and the desktop renderer then draws only the scripts its own fonts cover.

Version 37 (#1743, ADR-0070) adds `VideoFill`, `VideoColour` and `DisplaySettings::fill`, which a presenter draws where the picture does not ([display settings](#display-settings)), and the port capability `FrameSampling` with `VideoSink::GetFrameSampling` and `PlaybackSnapshot::frame_sampling` ([frame sampling](#frame-sampling)); the fill defaults to opaque black and the capability to `kNone`, so a port that draws no fill and offers no sampling needs no code beyond following the wider structures.

Version 38 (#1744, ADR-0070) adds `VideoFilterKind`, `VideoFilterOperation`, `VideoFilterStack` and `VideoFill::filter`, the filter stack an ambient fill applies to its copy of the picture ([filter stacks](#filter-stacks)); the stack is empty by default, so a presenter without the ambient pass needs no code.

Version 39 (#1747, ADR-0083) adds `VideoFilterEffect`, `VideoFilterEffectParameter` and `VideoFilterStack::effect`, the registered effect that a stack names beside its built-in fallback ([filter stacks](#filter-stacks)); the name is empty by default and the built-in members are unchanged, so a presenter that draws no effects needs no code beyond following the wider structure.

Reject a mismatch with `kInvalidArgument`; never guess a compatible layout. A source-incompatible change (including a new pure virtual method, changed ownership/thread semantics or changed enum meaning) increments the integer. Additive optional value fields may keep the version only when their defaults preserve old behaviour. Enum values cannot be reused or silently reinterpreted. There is no
stable binary ABI: core and ports rebuild together with one toolchain. An out-of-tree installed port contract
requires a separately reviewed packaging/ABI decision.

Version 40 (#204, ADR-0067) adds `PlayerConfig::enqueue_ahead`, the value of `playback.enqueue_ahead_ms`: the media
time a port that hands compressed samples to a platform renderer queues ahead of the render clock. The field is unset
by default, which leaves the port's own default. A port that uses it accepts every value from 100 ms to 5 s, the range
of the key, and refuses a value it cannot honour with `kInvalidArgument`, so a value the settings store accepts never
fails a load. A port that schedules decoded frames itself ignores the field. The conformance kit creates a player at
both ends of the range.

Version 41 (#2237) adds `VideoRotation` and `VideoInfo::rotation`, the quarter turn that a container asks for when it stores the picture on its side ([video rotation](#video-rotation)); the field defaults to no rotation, so a stream without one is drawn as before, and a sink that draws its own picture reads the rotation from `VideoSink::SetVideoInfo`.

## Common call contract

Unless a table overrides it:

- **Sequence:** all factory, capability, player, decoder, sink and observer-registration calls run on the
  player's control sequence (a port instance has one owning control sequence). Never block that sequence.
  Port implementations use their platform workers for blocking operations. Capability queries are synchronous,
  bounded probes, not a request to open a decoder or perform I/O. Umbra caches results; speed measurement belongs
  to #71, not this change.
- **Reentrancy:** no port method may be called inside any port callback, including after a callback has been
  marshalled. Post a new control task instead. `CallbackScope` marks delivery, and `PortCallScope` asserts against
  reentrancy in debug builds. Ports must apply those scopes at their callback and method boundaries. This is
  distinct from ADR-0015's reentrant *public SDK event handlers*, whose calls only post work.
- **Borrowing:** references, spans and string views last only until the call returns. Copy value descriptors to
  retain them; retain `SharedBytes` to share immutable sample/fragment bytes without copying. Factories consume
  configuration values and return exclusive instance ownership. Callback/source/observer shared pointers retain
  the recipient through shutdown; never create an ownership cycle back to the port.
- **Errors:** no exceptions. Fallible calls return canonical `absl::Status`/`StatusOr`; non-OK results never
  masquerade as success. `kInvalidArgument` means invalid input, `kFailedPrecondition` means lifecycle/flow misuse,
  `kResourceExhausted` means a platform instance/quota limit, `kUnavailable` means a transient platform failure,
  and `kUnimplemented` means an optional unsupported path. A successful unsupported capability query returns
  `supported=false` (or `false` for `CanChangeType`), rather than an error. Runtime errors use `PortError` with
  a non-OK Status, category and transient/recreate/fatal hint. Existing Status payloads must survive the boundary.
  This does not define another catalogue or `ErrorDetail`; [the shared error model](errors.md) from #49
  supplies those helpers/codes. The Penumbra headers remain independent of Umbra.
- **Stop:** terminal, idempotent and nonblocking. Success is the barrier after which no new callback/source
  invocation can begin and every in-progress invocation has completed. A port whose platform needs asynchronous
  quiescence returns `kUnavailable` until it is quiescent; it must not wait on the control sequence. Retry Stop
  on later control tasks. On failed Stop retain the instance and its recipients. Destroy only after successful
  Stop. The platform implementation must cancel work and synchronise the barrier without holding locks while
  invoking recipients.

## HTTP transport TLS policy

`HttpTransport::SetTlsPostQuantumMode` applies to new connections; requests
already in progress keep their captured mode. `prefer` offers
`X25519MLKEM768` before X25519, P-256 and P-384 when the desktop libcurl
backend supports explicit OpenSSL groups. `off` offers only the classical
groups. `require` uses TLS 1.3 and only `X25519MLKEM768`, rejects non-HTTPS
requests and HTTPS-to-HTTP redirects, and reports a catalogued
`NetworkTlsPostQuantumRequired` error when the policy cannot be met. A
transport that does not control TLS groups uses the default no-op method, so
Apple URLSession and web `fetch` behaviour is unchanged. The optional
`HttpMetrics.tls_version` and `HttpMetrics.tls_key_exchange_group` fields are
empty when a transport cannot observe them.

## Caption preferences

`CaptionPreferenceProvider::GetCaptionPreferences` returns the current platform accessibility preferences. Each field is optional; an unset field leaves author styling available to Umbra. `SetCaptionPreferencesObserver` replaces the observer, and a null observer unregisters it. Notifications carry a complete snapshot and may arrive on a platform thread. A callback must not call a port method; Umbra marshals the snapshot to the player's control sequence. Desktop and web ports may return an empty snapshot.

## Audio preferences

`AudioPreferenceProvider::GetAudioPreferences` returns the platform's audio track preferences: the language tags of the user's locale settings in priority order, and whether the platform accessibility settings request audio description. Umbra reads it when a source loads, so there is no observer; a change takes effect on the next load, matching `apply = next_load` for the `tracks.audio.*` settings. The default implementation returns an empty `AudioPreferences`, which expresses no preference, and a port that cannot answer may return an error, which Umbra treats the same way.

Umbra uses `tracks.audio.preferred_languages` when it is not empty. Otherwise it falls back to `AudioPreferences::preferred_languages`. `tracks.audio.prefer_descriptions` and `AudioPreferences::prefers_audio_descriptions` combine with a logical OR, so either source can request description tracks. A description track is an HLS rendition whose `CHARACTERISTICS` include `public.accessibility.describes-video` or `public.accessibility.describes-music-and-sound`, or a DASH audio adaptation set with the `urn:mpeg:dash:role:2011` value `description` in a `Role` or `Accessibility` descriptor, or with an `Accessibility` descriptor of scheme `urn:tva:metadata:cs:AudioPurposeCS:2007` and value `1`. Tags use BCP 47 syntax with hyphens and are matched with the RFC 4647 filtering and truncation rules.

The desktop port reads `NSLocale.preferredLanguages` and the `MAAudibleMediaCopyPreferredCharacteristics` accessibility characteristics on macOS. On other desktop platforms it reads the POSIX locale variables `LANGUAGE`, `LC_ALL`, `LC_MESSAGES` and `LANG`: `LANGUAGE` is honoured only when the locale is not `C` or `POSIX`, and it never reports an audio description preference. It drops malformed entries and removes duplicates.

## Tickets, flow control and callback delivery

`SeekTicket` is an unsigned 64-bit generation, **nonzero initially**. Every Seek/Flush must carry a strictly
larger value. The caller and port never wrap it: at exhaustion stop and recreate the instance. Writes,
fragments, EOS and events carry the current ticket. Discard older tickets with OK, without consuming a grant,
retaining data or publishing an event. Reject future tickets with `kInvalidArgument`. Failed Seek/Flush leaves
the port generation unchanged. Flush clears pending data, decoded queues, grants and EOS state but preserves
the media position; Seek also resets the clock to the requested finite position. Counters reset with a generation.

After a Seek the port presents the frame whose interval `[pts, pts + duration)` contains the position, so it discards
only decoded frames that end at or before it (a frame with no duration is discarded when it starts before the
position). Audio starts at the position to within one sample: the frame that straddles the position is trimmed to it
and a first frame that starts after it can be preceded by silence. The reference player discards every audio buffer
that ends at or before the seek position, regardless of how far back decoding begins. The 10 ms jitter tolerance
resumes once a buffer contributes audio.

The first due-frame poll after a seek gives priority to the frame that covers the seek position, even if the media
clock has passed its interval. During sink silence, the reference player exempts that frame from late-frame expiry
for two seconds after it enters the queue. A slow fetch or decode therefore leaves the sink the same time to take
the frame.

`NeedsData{track_id,max_samples}` grants **one** write or EOS for that stream and ticket. The maximum is positive;
there may be only one outstanding grant per stream. An accepted write of 1..max samples consumes the whole grant,
even if smaller than the maximum. Invalid writes do not consume it. Reject unsolicited writes with
`kFailedPrecondition`. Stop and successful Seek/Flush invalidate every grant. EOS consumes a grant, is per stream,
and forbids subsequent requests/writes for that stream until the next generation. `StateChanged(kEndOfStream,
track_id)` reports that stream's output drained, not just that input EOS was accepted; a player-wide EOS event
has no track and occurs only after all configured streams drain.

Callbacks can originate on **any platform thread**, never under an internal lock, and cannot re-enter the port.
`PlayerCallbacks::OnEvent` returns an observable delivery Status. A receiver on a platform thread must only
enqueue it on Umbra's control sequence, not perform engine work there.

`CallbackDispatcher` is the in-tree player receiver. It posts an owned event through `ControlTaskRunner` and
checks its shared atomic generation both on enqueue and on delivery; a callback posted before a seek but delivered
after it is discarded. It never captures the dispatcher's `this`, so queued tasks survive wrapper destruction
without dangling pointers. The recipient lives through those tasks.

Advance the dispatcher ticket **before** calling Seek/Flush, so synchronous callbacks for the new ticket are
not lost. Validate the requested ticket/position first. If the port fails the transition, stop/quiesce the
instance and dispatcher and recreate it; do not roll the dispatcher back to an old generation. On shutdown,
successfully Stop the port, Stop the dispatcher, then drain the control sequence and release resources. Queued
deliveries are then no-ops. Stop/AdvanceTicket and delivery serialise on the control sequence; arbitrary platform
threads may only call `OnEvent` or read `GetDeliveryStatus`. Do not shut down the runner before quiescing the port.

| Call | Sequence, lifetime/ownership and result |
|------|----------------------------------------|
| `PlayerCallbacks::OnEvent` | Any platform thread; transfers one event to the recipient, which must marshal it. Non-OK means enqueue/delivery failed; the caller must report or terminate, not ignore it. No callbacks after successful Stop. |
| `CallbackDispatcher` constructor | Control sequence; nonzero ticket and non-null runner/target are required and debug-asserted; retains both shared recipients. |
| `CallbackDispatcher::OnEvent` | Any thread; stale/stopped events are deliberately discarded with OK, future tickets give `kInvalidArgument`; returns the runner's enqueue failure unchanged. Never runs target inline. |
| `CallbackDispatcher::AdvanceTicket` | Control sequence; strictly increasing ticket, `kInvalidArgument` otherwise; stopped gives `kFailedPrecondition`. Invalidates already queued older events. |
| `CallbackDispatcher::Stop` | Control sequence; terminal/idempotent suppression of queued and future delivery, no callbacks; release only after port Stop succeeds. |
| `CallbackDispatcher::GetDeliveryStatus` | Any thread; returns the most recent non-OK target-delivery Status, including its payload. OK means no observed target failure, not that pending tasks have run. The owner must inspect it after drains; enqueue failures are returned directly by OnEvent. |
| `CallbackScope` construction/destruction | Callback thread; scoped thread-local marker, no ownership transfer; nestable and non-copyable. |
| `PortCallScope` construction | Port-call thread; debug assertion on callback reentrancy; no release-build enforcement or ownership. |

## Presentation states

[ADR-0049](../adr/0049-report-port-readiness-and-starvation-and-keep-the-forward-buffer-in-umbra.md) defines the
events a player reports about presentation, and [presentation flow](presentation-flow.md) holds the full model.
Every `StateChanged` event without a track describes the whole player and carries the current ticket.

- **Prerolling.** A new player and every accepted `Seek` or `Flush` start here, with the clock held. A port
  reports nothing on entry. With `PlayerConfig::allow_preroll` set, the port asks for data at a rate of zero.
- **`kReady`.** Every stream holds its preroll of decoded output at or after the clock position, or has drained,
  or cannot hold more. The clock is held. A port reports it when prerolling completes, and when the rate returns
  to zero while presenting. It never reports `kReady` for a player that has nothing to present.
- **`kPresenting`.** The clock advances. It only follows `kReady`. A positive rate set while prerolling takes
  effect when the preroll completes, reported as `kReady` then `kPresenting`.
- **`kStarved`.** While presenting, the clock master (audio while an audio stream is still playing, otherwise
  video) ran out of decoded output before its input ended. The port holds the clock, prerolls again and reports
  `kReady` when it has recovered, followed by `kPresenting` if the rate is still positive. A stream that is not
  the master never causes `kStarved`: late video is dropped and counted.
- **`kEndOfStream`.** For a track, its decoder drained and its last output reached its presentation time. Without
  a track, every stream has ended; nothing follows in that generation.

**Backpressure.** A port grants a stream only while that stream's decoded output is below the port's high
watermark, and never discards decoded output that has not reached its presentation time. A stream at its watermark
counts as prerolled. Umbra keeps the media that a port has not asked for in its sample store, so a port needs no
encoded queue beyond one grant.

**Rate.** `SetPlaybackRate` never reports an event by itself while prerolling. While ready, a positive rate gives
`kPresenting`; while presenting, a rate of zero gives `kReady`.

### Refused starts

Some platforms can refuse to start playback: a browser does when no user gesture asked for audible playback. A port
on such a platform sets `PortLimits::may_refuse_start`
([ADR-0064](../adr/0064-hold-play-promises-until-a-port-that-can-refuse-to-start-presents.md)) and follows these
rules:

- **A start** is a `SetPlaybackRate` that takes the rate from zero to a positive value. Each one is allowed or
  refused by itself, whatever happened to the one before.
- **A refusal** is reported as a `PortError` with `kPermissionDenied`, the `kPlatform` category and the `kTransient`
  hint, under the current ticket. No other condition uses that triple, on any port. `SetPlaybackRate` itself still
  returns OK.
- **After a refusal** the port holds the clock and does not report `kPresenting` for that start. It keeps its media
  and its position, and it tries again at the next start.
- **An allowed start** is reported as `kPresenting`, as on every port.

Umbra pauses when it receives a refusal and sets the rate back to zero. On a port that declares the property it also
holds the promises of `play()` until the start is confirmed by `kPresenting` or `kEndOfStream`
([playback state machine](playback-state-machine.md#errors-and-recovery)). A port that does not declare it must
not report the triple. A [URL player](#url-player) never refuses a start.

## Video output

[ADR-0076](../adr/0076-draw-android-video-into-the-application-window.md) lets an embedder that owns the
view give the port its native window. `Port::SetVideoOutput` takes an opaque pointer whose type the platform defines,
`ANativeWindow*` on Android and `CALayer*` on Apple platforms, and null detaches. The port applies the window to the players it has made and to those it
makes later, until the next call.

The port takes its own reference before it returns. When the call returns, whatever the status, the port no longer
draws into the previous window, so a status other than OK leaves none attached. A platform destroys a view's surface
as soon as its callback returns, which is why a port may not finish a detach later. Umbra detaches an attached window
before it destroys a player. A port that draws into its own layer or window keeps the default, `kUnimplemented`.

The Apple port keeps its own display layer and player layer, and adds the one in use to the host layer, under the
host's own sublayers, at the size of the host's bounds. It follows later changes of those bounds. It changes the layer
tree on the control sequence, so a host that belongs to a view needs a control sequence that runs on the main thread.

A sink that must hand a frame to the platform before the vsync that shows it calls
`VideoFrameSource::TakeDueFrameAhead` with the time until that vsync. The reference player then selects for its clock
at that time, without moving the clock. A source that does not override it returns the frame due now.

### Video rotation

A container can store the picture turned and ask the player to turn it back. A phone held upright records samples
1920 wide and 1080 high and writes a rotation of 90 degrees in the track header. `VideoInfo::rotation` carries that
request as a `VideoRotation`: none, or 90, 180 or 270 degrees clockwise.

- **Frames stay as decoded.** `coded_width`, `coded_height`, `display_width`, `display_height` and
  `sample_aspect_ratio` describe the picture as the decoder produces it, before the rotation. A decoder
  configuration, a capability query and a remuxed track header therefore read the same values whether or not the
  stream is rotated.
- **The sink turns the picture.** It places the upright shape, which has the display width and height exchanged for
  90 and 270 degrees, and draws the frame turned clockwise: the top edge of the frame lies on the right after 90
  degrees, at the bottom after 180 and on the left after 270. The rotation arrives with the rest of the `VideoInfo`
  ([display settings](#display-settings)), so a change of rotation takes effect at the sample that carries it.
- **Umbra reports the upright size.** `UprightWidth` and `UprightHeight` give it. The playback state machine uses
  them for the picture size that the user interface lays out and that `resize` announces, and for the height of a
  video track.
- **Only quarter turns are carried.** `VideoRotationFromDisplayMatrix` reads the rotation from the first two rows
  of an ISO BMFF or QuickTime display matrix, whatever its scale. A mirrored or sheared matrix, or one turned by
  another angle, gives no rotation, and the picture is then drawn as stored.

| Source | Where the rotation comes from |
|--------|-------------------------------|
| MP4 and QuickTime | The matrix of the track header (`tkhd`), in Umbra's demuxer and in the FFmpeg fallback demuxer. |
| Matroska and WebM | `ProjectionPoseRoll` of a rectangular `Projection` with no yaw and no pitch. The roll turns the picture anticlockwise, so a roll of -90 is a rotation of 90 degrees. |
| MPEG-TS, FLV and elementary streams | None: these carry no rotation. |

| Output | What it does with the rotation |
|--------|--------------------------------|
| Desktop presenters (SDL_GPU and Metal) | Draw the picture turned, with every fit and with the ambient fill ([desktop video](desktop-video.md#rotation)). |
| Web MSE | The fragment muxer writes the rotation into the track header matrix. Chromium turns the picture and reports the upright size. WebKit ignores the matrix under MSE and draws the picture as stored (#2306). Firefox has not been measured. |
| Web WebCodecs canvas (#2283), Android (#2284) and Apple sample-buffer (#2285) sinks | Do not turn the picture yet. They draw it as stored while Umbra reports the upright size. |

## Playback evidence

[ADR-0052](../adr/0052-record-what-a-player-presents-in-one-log-and-check-it-with-one-tool.md) lets a test ask a
player what it presented. `PlayerConfig::evidence` is an `EvidenceRecorder`, or null. Recording is optional for a
port, and a port takes one of two positions:

- **It does not record.** It ignores the field and never calls the recorder.
- **It records.** It writes `port_attached` while it creates the player and then follows every recording rule of
  [playback evidence](playback-evidence.md#recording-rules): a record for each frame that its sink takes or that
  it drops, for each span of audio that its device reads, for each change of its clock and for each state event,
  with the ticket that was current.

`EvidenceRecorder::Record` may be called from any thread, takes no lock and allocates nothing, so a port calls it
on its audio device thread and its render thread without a hop. `EvidenceRecorder::NowNs` reads the clock of the
log under the same guarantees, for a port that measured an instant on a clock of its own, such as the time a
frame reached the display. The recorder outlives the player: a port keeps the
shared pointer for as long as any of its threads can still write. The builders in
`penumbra/interface/evidence_records.h` fill the fields of each kind, and a port uses them so that every port
writes the same record for the same event.

The `EvidenceConformance` suite of the [port conformance kit](porting-guide.md#suites) holds a port that claims
`kEvidence` to rules R1 to R7, R10 and R11, so a new port finds out from a test, and not from a failing evidence
check, that it records wrongly. The modelled fake port and the desktop port pass it, and nine broken fake ports
each fail the case that names their rule. A case that drives the sink through a known take and a refusal keeps a port from passing by expiring every frame.

## Output conditions

[ADR-0054](../adr/0054-publish-output-conditions-in-the-port-snapshot-and-let-the-source-pull-its-adaptation-limits.md)
gives adaptation two facts that only the port has. `PlaybackSnapshot::output` is an `OutputConditions`:

| Field | A port reports |
|-------|----------------|
| `display_width`, `display_height` | A box in device pixels such that fitting the video inside it, keeping the aspect ratio, gives the size at which the port draws the video: the video area of a port that letterboxes, the drawn size of a port that crops. Both are zero while that is unknown: the port does not present the video itself, there is no video track, or the output is hidden or not laid out. |
| `overload_height` | Zero until the port's dropped-frame trigger (ADR-0029) fires. From then on, the smallest coded height of the video that the port was decoding at any firing. |

Rules:

- The display values are both zero or both positive, and never negative.
- `overload_height` belongs to the port player. It is not reset by Seek or Flush, never rises once it is positive
  and never returns to zero. A recreated player starts at zero again, and Umbra keeps the value for the presentation.
- A port keeps the display size current from its surface (a resize observer, a window event) and answers
  `GetSnapshot` from that cache.
- A port with nothing to report leaves the struct at its default. Umbra then applies no display cap and no
  overload cap, which is the behaviour of a port written before the field existed.

The values are levels. Umbra reads them whenever it reads a snapshot and once more when a source asks for its
[adaptation limits](adaptation-limits.md), so a port sends no event when they change.

## Timeline

[ADR-0055](../adr/0055-make-each-seek-generation-self-describing.md) gives a port the extent of the presentation.
`penumbra::Timeline` holds a `duration` (unknown when the presentation has none) and an optional `seekable`
range (`TimeRange`, a start and an end). `PlayerConfig::timeline` carries the value at creation, and
`Player::SetTimeline` carries every later change.

- A static presentation has a finite duration and no range. A live presentation has an unknown duration and the
  source's seekable range, if it states one.
- Umbra calls `SetTimeline` on the control sequence, at any time after creation and after the player's streams
  are configured, only when the duration or the range changed. It never changes the ticket and consumes no grant.
  A recreated player receives the current value in its configuration.
- A port that plays through a media element uses the timeline to make positions seekable before their media is
  buffered: the MSE port sets the media source duration, or the live seekable range. A port that decodes itself
  ignores it, because Umbra already clamps seek targets.
- The default implementation returns OK. A port that rejects the call reports a failure that Umbra treats as a
  transient port error: playback continues with the previous timeline.

## Display settings

`penumbra::DisplaySettings` is the display policy that Umbra resolves from its settings. It holds `rate_match`
(`DisplayRateMatch`: `kOff`, `kSeamless` or `kAlways`), the value of `playback.display.rate_match` from
[ADR-0030](../adr/0030-desktop-graphics-audio-and-ui-renderer.md). `PlayerConfig::display` carries the value at
creation, and `Player::SetDisplaySettings` carries every later change, because the key is `live`.

It also holds the HDR policy of #261: `hdr_output` (`HdrOutputMode`: `kAuto` or `kSdr`), the value of
`video.hdr.mode`, and `tone_mapping` (`ToneMappingAlgorithm`: `kBt2390` or `kClip`), the value of
`video.tone_mapping.algorithm`. Both keys are `next_load`, so Umbra resolves them when a source loads, and a later
`SetDisplaySettings` for a `rate_match` change repeats the HDR values in force. The fields were added with defaults
that keep the earlier behaviour, so the contract version stays the same.

`fit` (`VideoFit`: `kContain`, `kCover` or `kStretch`) is the value of `ui.video.fit`
([ADR-0070](../adr/0070-size-the-player-from-a-preferred-aspect-ratio-and-fill-the-frame-through-bounded-filter-stacks.md#fit)).
It is `live`, so Umbra resolves it at each load and sends every later change with `SetDisplaySettings`, repeating the
other values in force. `kContain` shows the whole picture inside the output box and leaves the rest of the box to the
fill, `kCover` scales the picture until it fills the box and crops what falls outside, and `kStretch` distorts the
picture to the box. The box is the `OutputBounds` of the sink, or the whole target when the host set none.
ADR-0070 raises the contract version for this field, which is version 32. A port that cannot honour a fit keeps
showing the picture contained.

`fill` (`VideoFill`) is the resolved value of `ui.video.fill.mode` and `ui.video.fill.color`, and it makes the
contract version 37. Umbra resolves the colour: a token reference such as `{player.video.backdrop}` is looked up in the
active theme and a literal colour is parsed, so a port only ever receives an 8-bit sRGB `VideoColour` with straight
alpha. With `kSolid`, the presenter draws that colour in the part of the output box that the picture does not
cover, behind the picture, in the same pass that draws it. `kAmbient` asks for a filtered copy of the picture there
instead, and the reference player sends `kSolid` for a protected load. A presenter without the ambient pass draws the solid colour, which is also what every presenter does where
[frame sampling](#frame-sampling) is `kNone`, so a port may ignore the mode and still be correct. The default
is opaque black, the colour that presenters drew before the field existed; Umbra overwrites it with the colour
of the theme when a theme is active. The fill is `live`: a change reaches the presenter with the next
`SetDisplaySettings`, and a sink that holds a frame redraws it with the new colour at once.

### Filter stacks

`VideoFill::filter` (`VideoFilterStack`) is the stack that `ui.video.fill.filter` names in the active theme, already
resolved: a tint colour is an 8-bit sRGB value, and a stack that names a registered effect carries the effect in
`VideoFilterStack::effect` and its built-in fallback in the other members. Umbra
sends it with `kAmbient` only. When the name is not a stack of the active theme, or the stack blurs by pixels, which
only a glass surface may do, Umbra sends `kSolid` with an empty stack instead. An empty name sends `kAmbient` with
an empty stack, which draws the unfiltered copy.

A presenter applies a stack in two stages. First, when `blur_percent` is above zero, a Gaussian blur whose standard
deviation is `blur_percent` hundredths of the shorter side of the box, the same measure as the length in the CSS
function `blur()`. A renderer may approximate it with a downsampled chain. Second, one pass over each pixel that
runs `operation_count` entries of `operations` in list order. Colours are non-linear sRGB from 0 to 1, alpha is
straight, and every result is clamped to that range before the next operation. A renderer does not merge adjacent
operations, because a merged matrix skips the clamp between them.

| Kind | Result for a colour `c`, alpha `a` and `amount` `k` |
|------|------------------------------------------------------|
| `kBrightness` | `c * k` |
| `kContrast` | `(c - 0.5) * k + 0.5` |
| `kSaturate` | `g + (c - g) * k`, where `g = 0.213 R + 0.715 G + 0.072 B` |
| `kTint` | the tint colour composited over the pixel with coverage `k` times the alpha of the tint |
| `kOpacity` | the alpha becomes `a * k`; the colour is unchanged |
| `kVignette` | black composited over the pixel with coverage `k * ramp` |
| `kNoise` | `c + k * (2 n - 1)` on the three channels, with one `n` for each pixel |

Compositing a colour `s` with coverage `t` over a pixel is the source-over operator: the alpha becomes
`t + a (1 - t)` and the colour `(s t + c a (1 - t))` divided by it. For the pixel `(x, y)` of a `W` by `H` working
image, let `u = 2 (x + 0.5) / W - 1` and `v = 2 (y + 0.5) / H - 1`; then `ramp` is `2 (r - 0.5)` clamped to 0 to 1,
where `r` is the square root of `(u² + v²) / 2`. That is the CSS gradient
`radial-gradient(farthest-corner, transparent 50%, black)`. The noise value `n` comes from a 64 by 64 tile that
repeats over the working image; `VideoFilterNoiseSample` generates it from integer arithmetic, so every renderer
uploads the same texels.

`penumbra/interface/video_filter.h`, an internal header, implements the second stage on the processor.
`test/fixtures/video_filter_vectors.json` holds input pixels and results with a tolerance of one 8-bit step, and each
shader that implements the pass is tested against them. `test/fixtures/video_filter_parity.json` holds the letterbox
pixels of each operation, with a tolerance for each, and the desktop presenters and the web element are both tested
against it.

`VideoFilterStack::effect` (`VideoFilterEffect`) is the registered effect of the stack
([ADR-0083](../adr/0083-register-native-video-effects-per-renderer-and-draw-them-as-the-final-pass.md)). Its `name` is
empty for a stack of built-in operations. Otherwise `parameters` holds the numbers the theme sets, in name order and at
most `kMaxVideoFilterEffectParameters` of them, and `blur_percent` and `operations` are the effect's validated fallback.
A presenter that has an effect of that name draws it in place of the second stage. It draws the fallback when it has no
such effect, when the theme sets a parameter the effect does not declare, or when the effect's code does not build.
A presenter that knows no effects ignores the member and draws the fallback, which is always correct. The desktop
presenters take their effects from the window
([registered effects](desktop-video.md#registered-effects)).

### Frame sampling

`FrameSampling` says whether Umbra can read the presented picture back for the current load, which an ambient fill
and a glass surface over the picture need ([ADR-0070](../adr/0070-size-the-player-from-a-preferred-aspect-ratio-and-fill-the-frame-through-bounded-filter-stacks.md#fill)).
`PlaybackSnapshot::frame_sampling` carries it, answered from cached values like the rest of the snapshot:

| Value | Meaning |
|-------|---------|
| `kEveryFrame` | Every presented frame can be read back. The desktop presenters and the web canvas output report it. |
| `kThrottled` | The picture can be read back at a low rate only. No port reports it until a device measurement allows it. |
| `kNone` | The picture cannot be read back. This is the default, so a port that composites nothing needs no code. |

- A load is protected when any of its streams declares an `encryption_scheme`. The reference player then reports
  `kNone` whatever its video sink says, from the first protected frame, so no port can make protected pictures
  sampleable by accident.
- The reference player takes the value from the first video sink, through `VideoSink::GetFrameSampling`. The
  desktop sink answers with `PresenterCapabilities::frame_sampling`, which every presenter sets to `kEveryFrame`
  unless it cannot read back the target. The web canvas sink answers `kEveryFrame`.
- A sample-buffer layer, an `AVPlayerLayer` and a `SurfaceView` can at best be read back at a low rate, and that
  needs a device measurement, so the Apple ports report `kNone` until one is recorded.

- Umbra calls `SetDisplaySettings` on the control sequence, at any time after creation, only when the value
  changed. It never changes the ticket, the media clock or a grant. A recreated player receives the current value
  in its configuration.
- The settings are a request. A port that cannot honour one keeps playing and reports the outcome where it reports
  its display state; the desktop presenter does so in `PresenterCapabilities::rate_match` and
  `rate_match_effective`. The default implementation returns OK, and Umbra ignores a failure.
- A port's own options do not carry the policy. `DesktopPortOptions` had a rate-match field before version 20;
  nothing set it, and it is gone.

The reference player passes both the policy and the stream to the video sink, which owns the display:

- `VideoSink::SetDisplaySettings` receives `PlayerConfig::display` before `Start`, and every later value at once.
- `VideoSink::SetVideoInfo` receives the `VideoInfo` of the stream before `Start`. After a configuration change
  it receives the new `VideoInfo` when the media clock reaches the presentation time of the sample that carried
  the change, so frames still queued in the old configuration keep its frame rate, sample aspect ratio and rotation. A seek
  or a flush discards a change that playback never reached; the sink then receives the configuration in force
  with the first samples of the new generation.
- The frame rate may be unknown (not positive). The desktop presenter then makes no rate-match request and says
  why.

The desktop sink gives the frame rate and the policy to its presenter, which plans the request
([desktop presenters](desktop-presenters.md#the-display-link-in-a-window)). tvOS display criteria and Android
`Surface.setFrameRate` read the same value when those ports arrive.

## Platform playback requests

A platform can stop or restart audio without the page asking: a phone call interrupts it, unplugging headphones
removes its output. The element must still say so, because `paused` and the `pause` event are what a page and its
controls read. The port therefore cannot just silence the renderer. It sends `PlaybackRequested` in
`PlayerEvent::detail` with the current ticket, and Umbra decides.

- `PlaybackRequest::kPause` runs the pause algorithm of the element: the `timeupdate` and `pause` events fire,
  pending `play()` promises reject with `AbortError`, and Umbra sets the rate to zero. A request while the element is
  already paused changes nothing and arms no resume.
- `PlaybackRequest::kResume` runs the play algorithm, with the `play` and `playing` events, but only when the
  element is still in the pause that a `kPause` request caused. A call of `play()` or `pause()`, a new load, a
  playback that has ended, an error or a refusal of the autoplay policy ends that pause for good, so the page's
  last word stands and a late `kResume` does nothing.
- The port decides when to ask: the Apple port asks on an `AVAudioSession` interruption and on the loss of the old
  output device ([Apple audio](apple-audio.md#audio-session)). The port reads its own `IsPlaying` from the last
  non-zero rate Umbra set, and from the request it sent after that.
- The events follow the ordinary ticket and delivery rules. A request with a stale ticket is dropped, like any
  other event.

`AudioSessionSettings` is the policy that Umbra resolves from the `audio.session.*`, `audio.resume_after_interruption`
and `audio.pause_on_route_loss` settings, with the values and defaults of
[Settings: audio](../reference/settings/audio.md). `PlayerConfig::audio_session` carries them at creation, and
`PlaybackControl::SetAudioSessionSettings` carries every later change, because the last two keys are `live`; the
first four are `next_load`, and a port ignores a change to them after creation. The URL player takes no session
settings: AVPlayer manages its own interruptions. Ports without an audio session ignore the whole structure, and the
default of `SetAudioSessionSettings` returns OK.

## Player and capabilities

`StreamConfig` carries #51's `StreamInfo`, an optional `cenc`/`cbcs` scheme and video output mode. Encryption
metadata stays in `EncodedSample`, including key ID, IV, subsamples and pattern. `PlayerConfig.video_ceiling`
passes ABR maxima before allocation (width/height, frame rate and bitrate; zero means unspecified). This is a
request-specific description, not a new runtime setting. Query capabilities before choosing output/input modes.

A capability answer lists every output mode that can present the stream in `output_modes`, and names in
`preferred_output_mode` the one the port would choose for the stream on its own. A supported answer includes its
preferred mode, and Umbra reads an answer that names no mode as the preferred mode alone. A source that can change
rendition commits one mode for the load from those answers
([ADR-0061](../adr/0061-commit-one-output-mode-per-load-and-filter-every-rendition-against-it.md)) and passes it in
`PlayerConfig::output_mode`, and in `StreamConfig::output_mode` of the video stream. The port presents every audio and
video stream of that player through the committed mode. When the mode is unset, the port chooses.

Sample writes share codec configuration, HDR metadata and compressed bytes through #51's ownership types.
`config_change` is an in-band stream reconfiguration, retaining the same track ID. `CanChangeType` decides whether
that change can happen without recreating the player. Unsupported changes fail with `kUnimplemented` and do
not consume a grant.

Fragment pass-through is selected for the **whole player**, only when every stream supports it and no transform
is needed. `MediaFragment` retains original fMP4/CMAF bytes, participating track IDs, parsed timing, duration and
an initialisation-fragment flag. Initialisation fragments may have unknown timing. A multiplexed fragment uses
one selected participating track's grant, counts as one item, and must not also be sent under the other tracks'
grants. The port must pace grants to prevent duplicate multiplexed appends; Umbra still parses for timing/ABR.

| Call | Sequence, lifetime/ownership and result |
|------|----------------------------------------|
| `PlayerFactory::GetLimits` | Control; returns a snapshot, at least one max player and current API version. `truncation_guard` is unset unless every player of the port accepts `TruncateTrack`; when set it is finite and not negative. `playback_rates` has a finite minimum from 0 to 1, a finite maximum of at least 1 and a finite step that is not negative, where 0 means continuous; `SetPlaybackRate` accepts both bounds. A platform failure is non-OK, not a zero limit. |
| `PlayerFactory::CreatePlayer` | Control; consumes valid distinct stream configs and retains non-null callbacks; returns exclusive player. No callbacks before return. Negotiated modes/version/ticket must be valid; unsupported codec/path, or a committed `output_mode` that cannot present every stream, gives `kUnimplemented`, instance exhaustion gives `kResourceExhausted`. Failed creation retains no callbacks. |
| `CapabilityProvider::QueryDecoding` | Control; borrows MIME (including codec parameters), stream profile/level via RFC 6381 codec string, geometry/frame rate, bitrate, HDR format, key system and encryption scheme. Returns supported/smooth/power-efficient, every output mode that can present the stream, the preferred per-stream output mode and fragment support. Unknown support is false; a probe failure is non-OK. No allocation of player resources. |
| `CapabilityProvider::CanChangeType` | Control; borrows old/new stream descriptions, including encryption and output; returns whether an in-place config-change write is supported. Does not modify either or perform the change. Probe errors are non-OK. |
| `Player::WriteSamples` | Control; borrows a nonempty same-track span and retains accepted sample descriptors, never copies compressed bytes. Current ticket and one grant required. Validate track/encryption/config-change before consuming grant; errors follow the common contract. Release retained input when consumed, flushed or stopped. |
| `Player::WriteFragment` | Control; borrows descriptor, retains its SharedBytes after acceptance. Fragment mode and participating requested track required; one selected-track grant is consumed. Reject malformed/unknown/ended tracks with `kInvalidArgument`. |
| `Player::EndOfStream` | Control; ticket plus track, no borrowed data. Consumes one grant; input closes, output-drained event follows asynchronously. Stale EOS has no effect; duplicate/current EOS without grant gives `kFailedPrecondition`. |
| `Player::Seek` | Control; strictly larger ticket and finite media position; invalid input gives `kInvalidArgument`. Accept resets queues, grants, EOS, counters and media clock without waiting for platform decode. Later failure is an error callback. |
| `Player::Flush` | Control; same generation/reset rules as Seek but preserves media clock. Non-increasing ticket gives `kInvalidArgument`. |
| `Player::TruncateTrack` | Control; current ticket, a known track and a finite media position `from`. A port whose limits leave `truncation_guard` unset returns `kUnimplemented`. A stale ticket has no effect and returns OK; a future ticket, an unknown track or a non-finite position gives `kInvalidArgument`; a position before the media time plus the guard gives `kOutOfRange`; a track whose `kEndOfStream` was already reported gives `kFailedPrecondition`. A failed call changes nothing. On success the port discards, for that track only, the first sample in write order whose presentation time is at or after `from` and every sample written after it, whether it is queued, decoded or held by the platform. It withdraws the track's outstanding grant and an end of stream that was written and not yet reported, and it issues `NeedsData` for the track again when it can accept the replacement. It reports no `StateChanged` because of the call and changes neither the ticket, the media clock, the rate nor any other track. The next sample Umbra writes for the track is an access point at or after `from` and always carries `config_change`, so the port need not remember which configuration the discarded samples had reached. A platform failure after acceptance is an error callback. The `TruncationConformance` suite of the [port conformance kit](porting-guide.md) states these rules as test cases for every port that declares a guard. |
| `Player::SetTimeline` | Control; a `Timeline` by value, valid at any time after creation, including before the first grant, between grants and after end of stream. Returns OK when the port ignores it. Never changes the ticket, the media clock, the rate or a grant. A platform failure is non-OK and transient. |
| `Player::SetDisplaySettings` | Control; a `DisplaySettings` by value, valid at any time after creation, including after end of stream. A request, not a command: returns OK when the port ignores it or cannot honour it. Never changes the ticket, the media clock, the rate or a grant. A stopped player may return `kFailedPrecondition`. |
| `PlaybackControl::SetAudioSessionSettings` | Control; an `AudioSessionSettings` by value, valid at any time after creation. Only `resume_after_interruption` and `pause_on_route_loss` can change after creation. Returns OK when the port ignores it. Never changes the ticket, the media clock or a grant. |
| `Player::SetPlaybackRate` | Control; finite nonnegative multiplier (0 pauses), no borrowed data. Negative/nonfinite gives `kInvalidArgument`; unsupported positive rate gives `kUnimplemented`; platform failure is non-OK. |
| `Player::SetVolume` | Control; finite normalised linear gain in [0,1], no borrowed data. Out of range gives `kInvalidArgument`; platform failure is non-OK. |
| `Player::SetBounds` | Control; video track in punch-out mode, value bounds/z-order, nonnegative extent (zero hides). Updates may arrive every display frame, not capped at 60 Hz. Apply at next presentation and keep UI composition ordered on that sequence. Wrong track/mode/extent gives `kInvalidArgument`. |
| `Player::GetSnapshot` | Control; returns media clock, decoded/dropped/corrupted counters, audio-output latency and the [output conditions](#output-conditions) by value. Unknown time/latency uses #51 sentinels, not guessed zero. The port answers from cached values and does not query layout. Platform failures are non-OK. |
| `Player::GetCurrentFrame` | Control; texture video track only. Returns optional descriptor; empty means no presentable frame yet. Port-owned storage remains alive through copies, even after Stop. Punch-out/wrong track gives `kInvalidArgument`; no pixel copy. |
| `Player::Stop` | Control; common terminal barrier. Releases retained inputs/callbacks, but previously returned output owners remain valid. Idempotent success; failed quiescence is non-OK and keeps lifetime responsibilities active. |
| `Player` destruction | Owning control sequence, after successful Stop; releases exclusive instance/slot. No callback or failure return. |

## URL player

[ADR-0016](../adr/0016-penumbra-port-contract.md) lets a port offer a URL-player mode and
[ADR-0045](../adr/0045-render-apple-playback-from-sample-buffers-with-an-avplayer-capability-in-m7.md) decides when
Umbra uses it. A URL player is given a stream URL and fetches, demultiplexes, adapts, decodes and presents the media
itself, as `AVPlayer` does. [URL player](url-player.md) explains the design and how Umbra chooses a path; this section
is the contract.

A URL player is a player whose input is a URL. It shares with the push-model `Player` everything that does not
concern input, through the `PlaybackControl` base: `Seek`, `SetPlaybackRate`, `SetPreservesPitch`, `SetVolume`,
`SetDisplaySettings`, `GetSnapshot` and `Stop` have the semantics of the [player table](#player-and-capabilities) on
both. It reports through the same `PlayerCallbacks` and `PlayerEvent`, with the same [tickets](#tickets-flow-control-and-callback-delivery),
the same [presentation states](#presentation-states) and the same `PortError`, so `CallbackDispatcher` serves both
and Umbra has one clock, one event path and one error mapping.

**Capabilities.** `UrlPlayerProvider::GetUrlPlayerCapabilities` declares the URL player in the port's capability set.
An answer with `supported` unset equals a default `UrlPlayerCapabilities`. A supported answer names at least one
protocol, at least one player, and a rate range that contains 1. `UrlPlayerFeatures` lists what the platform player
can do beyond playing: Umbra reads it to choose a path and to decide which API members are
[gaps](../reference/url-player-emulation.md), and never infers a feature from the platform's name.

| Feature | Meaning |
|---------|---------|
| `external_playback` | The player can hand video to an external receiver, such as AirPlay video. |
| `interstitials` | The player presents the stream's interstitials natively. |
| `audio_selection` | `SelectAudioTrack` works. |
| `text_selection` | `SelectTextTrack` works and the platform renders the selected track. |
| `video_ceiling` | `UrlPlayerConfig::video_ceiling` and `SetVideoCeiling` limit the renditions the platform adapts over. |
| `pitch_control` | Pitch preservation can be turned off. Without it the pitch is always preserved. |
| `fast_seek` | `FastSeek` may land on a nearby access point. Without it `FastSeek` is `Seek`. |
| `wall_clock` | The media description carries a wall-clock anchor. |

**Description.** Umbra has no demuxer on this path, so the port describes the media. `GetMediaDescription` returns a
`UrlMediaDescription`: the `Timeline` (duration and seekable range), whether the stream is live, the loaded ranges,
the audio and text tracks with at most one selected in each list, the video size, an optional wall-clock anchor for
media time zero and whether external playback is active. The port issues `MediaChanged` whenever any of it changes.
`MediaChanged` carries nothing: it tells Umbra to read the description again, so the port may coalesce changes and a
discarded stale event loses no state. Umbra also reads the description on every whole-player `kReady`, which follows
every accepted seek.

**States.** A URL player starts prerolling with the clock held. It issues its first `MediaChanged` before its first
`kReady`, and `GetMediaDescription` returns `kUnavailable` until then. `kReady` means the platform can present from
the clock position; `kPresenting` only follows `kReady`; `kStarved` means the platform ran out of loaded media while
presenting, after which the port reports `kReady` and `kPresenting` again; `kEndOfStream` is reported once per
generation, without a track. A URL player never issues `NeedsData` and never names a track in `StateChanged`. The
rate rule is the pipeline's: a positive rate set while prerolling takes effect at `kReady`, a positive rate while
ready gives `kPresenting`, and a rate of zero while presenting gives `kReady`.

**Errors.** The platform fetches the media, so network and source failures arrive as `PortError`. `kNetwork` is a
failure to reach or read the media and `kSource` is media or a playlist the platform cannot use. A failure to load
the URL is `kFatal`, with no `kReady`. Umbra maps an untagged status of these categories by its canonical code:

| Category | Canonical code | Catalogue error |
|----------|----------------|-----------------|
| `kNetwork` | `kDeadlineExceeded` | `NetworkTimeout` |
| `kNetwork` | `kPermissionDenied`, `kUnauthenticated` | `NetworkAccessDenied` |
| `kNetwork` | `kNotFound` | `SourceNotFound` |
| `kNetwork` | any other | `NetworkRequestFailed` |
| `kSource` | `kUnimplemented` | `SourceTypeUnsupported` |
| `kSource` | `kDataLoss` | `MediaCorrupt` |
| `kSource` | any other | `ManifestInvalid` |

An attached authenticated detail takes precedence, as for every port error.

| Call | Sequence, lifetime/ownership and result |
|------|----------------------------------------|
| `UrlPlayerProvider::GetUrlPlayerCapabilities` | Control; returns a snapshot by value and allocates no player. Repeated queries agree. A probe failure is non-OK; a port without a URL player returns the default answer, not an error. |
| `UrlPlayerProvider::CreateUrlPlayer` | Control; consumes the config and retains non-null callbacks; returns an exclusive player that is prerolling. No callbacks before return. A port without a URL player gives `kUnimplemented`. A version mismatch, a zero ticket, an empty URL, null callbacks or a negative or non-finite rate give `kInvalidArgument`. A config that asks for a feature the capabilities do not declare (`allow_external_playback`, `video_ceiling`, `preserves_pitch` unset) or a positive rate outside the declared range gives `kUnimplemented`. Instance exhaustion gives `kResourceExhausted`. Failed creation retains no callbacks. A finite `start_position` is where the clock starts; unknown lets the platform choose, which is the live edge of a live stream. The URL is not fetched before return: a URL that cannot be loaded is an error callback. |
| `UrlPlayer::GetMediaDescription` | Control; returns the description by value from cached values. `kUnavailable` before the first `MediaChanged`. |
| `UrlPlayer::Seek` | Control; the ticket and position rules of `Player::Seek`. The port clamps a position outside its seekable range to the nearest end. Accept resets the clock to the position without waiting for the platform; `kReady` follows under the new ticket. |
| `UrlPlayer::FastSeek` | Control; as `Seek`, but with `fast_seek` the platform may land on a nearby access point on either side. The snapshot reports where it landed. Defaults to `Seek`. |
| `UrlPlayer::SetPlaybackRate` | Control; as `Player::SetPlaybackRate`. A positive rate outside the declared range gives `kUnimplemented`. |
| `UrlPlayer::SetPreservesPitch` | Control; setting it is always accepted. Clearing it without `pitch_control` gives `kUnimplemented`. |
| `UrlPlayer::SetBounds` | Control; value bounds and z-order of the platform's video layer, nonnegative extent (zero hides). A URL player presents in punch-out mode only and has no current frame. A negative extent gives `kInvalidArgument`. |
| `UrlPlayer::SelectAudioTrack` | Control; an identifier from the description. Without `audio_selection`, `kUnimplemented`, and nothing changes. Before the first description, `kFailedPrecondition`. An unknown identifier gives `kNotFound`. On success the description shows the track selected and `MediaChanged` follows. |
| `UrlPlayer::SelectTextTrack` | Control; as `SelectAudioTrack` with `text_selection`. An empty identifier selects no track. |
| `UrlPlayer::SetVideoCeiling` | Control; replaces the ceiling of the config, and unset removes it. Without `video_ceiling`, `kUnimplemented`. |
| `UrlPlayer::SetExternalPlaybackAllowed` | Control; allows or forbids handing video to an external receiver. Without `external_playback`, `kUnimplemented`. Forbidding it while external playback is active returns playback to the device, which the description reports. |
| `UrlPlayer::GetSnapshot` | Control; as `Player::GetSnapshot`. The media time is unknown until the clock position is known. Counters the platform does not expose stay zero. |
| `UrlPlayer::Stop` | Control; the common terminal barrier, idempotent. No callbacks after it returns OK. |

URL players have their own instance budget, `UrlPlayerCapabilities::max_players`, separate from
`PortLimits::max_players`, because a hand-off between the paths creates the second player before the first one stops.
The `UrlPlayerConformance` suite of the [port conformance kit](porting-guide.md) states these rules as test cases for
every port that declares a URL player.

## Reference-player components

The reference player owns scheduling, sync, frame drop, statistics and generation-filtered queues. Granular
decoders obey the same pull grants and ticket rules as Player, and output #51's descriptors with **port-owned**
storage. The source objects below represent the frame queue (a short mutex guards its slots, see [presentation flow](presentation-flow.md)) and preallocated SPSC audio ring; they do
not implement either queue. A reference player must clear or filter them on every generation change before
presentation. Direct players are allowed to return `kUnimplemented` from all component factories.

| Call | Sequence, lifetime/ownership and result |
|------|----------------------------------------|
| `ComponentFactory::GetDecoderCandidates` | Control; returns the port's decoders for one stream type as value descriptors (name, kind, output, secure flag, codecs, size limits, quirks), in the port's preferred order within each kind. Unfiltered: the reference player filters and orders them ([decoder chain](decoder-chain.md)). A probe failure is non-OK; a stream type without decoders gives `kUnimplemented`. |
| `ComponentFactory::CreateDecoder` | Control; creates the named candidate for one stream config with a nonzero ticket and shared callbacks; returns exclusive decoder or canonical unsupported/limit/platform error. The stream type must match the config. Format/encryption validation precedes creation. No callbacks before return or retention on failure. |
| `ComponentFactory::CreateVideoSink` | Control; output mode by value; returns exclusive sink or `kUnimplemented` for unavailable mode. |
| `ComponentFactory::CreateAudioSink` | Control; returns exclusive sink or canonical platform/limit error. No source calls before Start. |
| `DecoderCallbacks::OnDecoded` | Any platform thread; transfers owned ticketed grant/output/EOS/error event to a receiver that only posts to control. Stale decoded output must be discarded there before reaching a queue. Propagate non-OK delivery; no reentry or callbacks after Stop. |
| `Decoder::WriteSamples` | Control; borrows same-track span, retains only accepted descriptors without copying compressed bytes; one grant, current ticket, valid encryption/config change. Same error/consumption rules as Player. |
| `Decoder::EndOfStream` | Control; closes input using one current-ticket grant; reports output-drained EOS asynchronously; stale is OK, duplicate/unsolicited is `kFailedPrecondition`. |
| `Decoder::Flush` | Control; strictly increasing ticket clears input/output work, grants and EOS; stale callbacks still need receiver filtering. Invalid ticket gives `kInvalidArgument`. |
| `Decoder::Stop` | Control; common terminal callback barrier, releases retained input and recipient. Existing decoded owners remain valid. |
| `Decoder` destruction | Control after successful Stop; releases exclusive decoder resources, never invalidates externally retained output storage. |
| `VideoSink::Start` | Control; retains non-null shared frame source. Null gives `kInvalidArgument`, already started/stopped gives `kFailedPrecondition`; platform failures are non-OK. |
| `VideoFrameSource::TakeDueFrame` | Platform vsync thread; `noexcept` pull of at most one due frame for the supplied media time. Moves descriptor ownership, never pixels; empty means no frame due. No engine/port calls or task posting; the reference queue takes only its own short mutex, held to move descriptors. Generation filtering belongs to the source/reference player. |
| `VideoFrameSource::TakeDueFrameAtCurrentTime` | Optional, presentation thread, `noexcept`. A pull with the ownership and return value of `TakeDueFrame`, for a sink that presents at once on a thread of its own. A source with a playback clock samples it while it holds the queue, so the frames and the time belong to the same seek, and ignores the fallback. The reference source reads rate, pause and audio corrections without advancing the published player position. The default forwards the sink's fallback media time to `TakeDueFrame`, so a source and a sink that do not use it need no change, and the contract version stays the same. It is the immediate case of the refresh deadline pull that ADR-0024 assigns to #90. |
| `VideoFrameSource::TakeDueFrameAhead` | Optional, presentation thread, `noexcept`. `TakeDueFrameAtCurrentTime` for a sink that hands the frame to the platform a lead before it is shown: the source selects for its clock at now plus the lead and does not move the published position. The default ignores the lead. |
| `VideoFrameSource::OnFrameRefused` | Optional, platform vsync thread, `noexcept`. A sink calls it for a frame that it took with `TakeDueFrame` and then could not present. The reference player's source records the frame as dropped (`refused`) for [playback evidence](playback-evidence.md) and otherwise ignores it. The default does nothing, so a source and a sink that do not record need no change, and the contract version stays the same. |
| `VideoSink::SetVideoInfo` | Optional, defaulted to nothing. Control; the `VideoInfo` of the stream by value, before `Start` and again when a configuration change reaches presentation ([display settings](#display-settings)). The sink uses the frame rate for display rate matching, and the sample aspect ratio and the [rotation](#video-rotation) for its geometry. No return value: a sink that cannot use a value ignores it. Has no effect after `Stop`. |
| `VideoSink::SetDisplaySettings` | Optional, defaulted to nothing. Control; a `DisplaySettings` by value, before `Start` and at every later change. No return value: the sink reports what it could honour with its display state. Has no effect after `Stop`. |
| `VideoSink::SetBounds` | Control; value bounds/z-order applied in presentation order, nonnegative extent. Same extent errors as Player; composition policy is D-19/D-23. |
| `VideoSink::GetFrameSampling` | Optional, defaulted to `kNone`. Control; answered from atomics and never blocks. Whether the picture that the sink presents can be read back for the current load ([frame sampling](#frame-sampling)). The reference player copies it into `PlaybackSnapshot::frame_sampling` unless a stream is protected. |
| `VideoSink::GetDisplayBox` | Optional, defaulted to a zero box, so the contract version stays the same. Control; answered from atomics and never blocks. The box in pixels that the sink's video is fitted into (the drawable or the bounds of `SetBounds`, not the letterboxed rectangle), or zero by zero while unknown. The reference player copies it into `OutputConditions::display_width` and `display_height`. |
| `VideoSink::Stop` | Control; common terminal barrier, including all source invocations; release source only after quiescence. |
| `AudioSink::Start` | Control; valid positive sample rate/channel count and supported sample format; retains shared preallocated SPSC source. Invalid/null gives `kInvalidArgument`, unsupported gives `kUnimplemented`, started/stopped gives `kFailedPrecondition`. |
| `AudioSource::Read` | Real-time audio thread; `noexcept`, nonblocking, allocation/lock/task-free. Borrowed writable span is a whole number of interleaved frames in Start's format; returns bytes actually read, at most span size and whole frames. Sink fills any shortfall with silence. No ownership escapes the call. Planar formats need an adapter before this sink. |
| `AudioSink::GetOutputLatency` | Control; returns current local/remote output latency by value, unknown sentinel if unavailable, non-OK on query failure. Latency is distinct from queued media duration. |
| `AudioSink::OutputLatencyIncludesQueue` | Control. True when the latest reported latency accounts for the output queue at the time of the corresponding read, including a queue that has drained. The reference player can then compare successive audible predictions at constant latency. The default is false for device-only or unmeasured latency. The web sink reports false for its silent drain. |
| `AudioSink::Stop` | Control; common terminal source-invocation barrier; guarantees the real-time thread can no longer read the source before releasing it. |
| Sink/source destruction | Sink on control after successful Stop. Source may be released on control only after the sink barrier; no allocations, locks or final-owner destruction on the audio callback. |

## Platform hooks

`ControlTaskRunner` is the dependency-neutral bridge, not a replacement for Umbra's scheduler. A port adapter
wraps the existing `umbra::base::SequencedTaskRunner` in platform implementation/test code, never in a Penumbra
header. All accepted tasks are deferred (never inline), sequenced/non-overlapping, ordered by due time then
posting order, with a monotonic clock. Test adapters use `TestTaskEnvironment` and its `FakeTickClock`.
Priorities and blocking policy follow ADR-0015; single-thread event loops reject `kMayBlock`.

| Call | Sequence, lifetime/ownership and result |
|------|----------------------------------------|
| `TaskRunnerProvider::CreateTaskRunner` | Control; priority and blocking policy by value; returns shared runner. Port supplies bounded workers or the required platform event loop; unsupported MayBlock gives `kUnimplemented`, allocation/budget exhaustion gives `kResourceExhausted`. Adapters share Umbra's sequence ordering and virtual clock. |
| `ControlTaskRunner::PostTask` | Any non-real-time thread; consumes move-only task even on rejection. Nonnegative finite delay required (`kInvalidArgument` otherwise). OK means accepted and deferred; stopped runner gives `kUnavailable`. Accepted tasks must run or be released during explicit runner shutdown. No silent dropping while the runner is live. |
| `ControlTaskRunner::RunsTasksInCurrentSequence` | Any thread; returns current sequence membership, not physical-thread identity; no ownership/error. |
| `LogSink::Log` | Any non-real-time thread; preserves verbose/debug/info/warning/error severity per ADR-0020/#50, borrowing an already-redacted message through return. Retain an owned string if queued; no secrets/URL query/fragment/userinfo or credential bodies (ADR-0018/ADR-0020). Return sink rejection as non-OK. Logging may not invoke port/engine callbacks inline. |
| `Port::GetBufferBudgets` | Control; returns optional audio and video byte limits. An absent limit leaves the configured Umbra budget in effect; a port limit caps it. |
| `Port::SetMemoryPressureObserver` | Control; retains shared observer; null unregisters. On return no invocation of a displaced observer remains in flight; future callbacks use the replacement. Non-OK means registration did not change. Observer lifetime must not form a port cycle. |
| `Port::GetDeviceMemorySignals` | Control; returns plain values and never blocks. Umbra reads it once when a player is created. Unset fields and a false low-RAM flag mean no signal. |
| `Port::SetVideoOutput` | Control; borrows a native window at entry and takes its own reference before return; null detaches. On return, whatever the status, the previous window is no longer used, and non-OK means none is attached. May block until codecs have left the previous window. `kUnimplemented` by default, `kInvalidArgument` for a window the platform refuses. |
| `MemoryPressureObserver::OnMemoryPressure` | Any non-real-time platform thread; value normal, moderate or critical signal, receiver posts work to control, never re-enters or frees real-time resources inline. Normal clears a prior pressure state. Non-OK is a reportable delivery failure. Unregister before releasing the owning engine. |
| `ThreadFactory::StartThread` (existing #48 hook) | Worker-creation path, never a player control/audio callback; borrows name/body at entry, implementation copies name and owns body before return. Returns exclusive joinable handle, or null for failure (existing standard-only hook, not a Status API). Task-runner adapter translates null to `kResourceExhausted`; no exceptions. |
| `ThreadHandle::Join` (existing #48 hook) | Blocking teardown path, never the joined thread/control/audio sequence; waits for owned body to finish and releases thread resource. Existing hook has no failure result; join once before handle destruction. |
| `Port` destruction | Owning control sequence after every instance is stopped/destroyed, observer is unregistered and runners are shut down on their appropriate teardown path. No callbacks or failure return. |

## Subtitle character conversion

`Port::GetSubtitleCharsetConverter` returns a shared `SubtitleCharsetConverter`, or null when the port has none.
Umbra asks once, when it creates a player, and gives the converter to every text track that the player loads. A
track keeps it beside its retained source, so an encoding override decodes again with the same converter, even
after the player has gone.

`SubtitleCharsetConverter::Decode` takes a `SubtitleCharset` (Shift_JIS or GB18030) and a byte view. It returns
an owned UTF-8 string on success, including for empty input. It returns `std::nullopt` for malformed, truncated
or unassigned input and for an encoding the platform cannot convert, and never substitutes a replacement
character, because Umbra relies on rejection to tell one encoding from another. The call is synchronous, keeps no
state, retains no input and may run on any thread, including several at once.

Umbra owns [SubRip encoding selection](subrip.md), confidence and fallback policy, and contains no conversion
table for these encodings. With a null converter, detection never proposes them, a configured Shift_JIS or GB18030
fallback behaves like an unknown encoding name, and an override to either fails and keeps the current cues.

`penumbra::subtitle_charset` implements the converter once for the in-tree ports with the platform's own tables:
Core Foundation on Apple platforms, `MultiByteToWideChar` on Windows, `iconv` on Linux and `TextDecoder` on the
web. The desktop and web ports return it. Ports link this library; Umbra does not, and the
[layering checks](layering.md) reject the link. An application that uses a text track without a player may pass
its own converter to `TextTrack::LoadSubRipWithConverter`. The platforms agree on assigned characters. They differ in a few
places that the encodings leave open: private-use mappings for user-defined Shift_JIS characters and the revision
of GB18030 (2000, 2005 or 2022) that the platform ships.

## System fallback fonts

`Port::GetSystemFontProvider` returns a shared `SystemFontProvider`, or null when the port has none. A renderer that
shapes text itself asks it for a font when its own fonts lack a character
([ADR-0035](../adr/0035-text-cue-model-styling-and-ass-renderer.md) keeps desktop text on system fonts). The port
returns the same provider for its whole life.

`SystemFontProvider::FindFallbackFonts` takes a code point and a BCP 47 or ISO 639 language tag, which may be empty,
and returns candidate faces in order of preference. The language chooses between the regional forms of Han
characters. Each `SystemFont` holds the bytes of an OpenType file in `SharedBytes`, which stay valid for as long as any
copy lives unless the file is truncated in place, and names one face in it: by PostScript name when `postscript_name` is
set, and by `face_index` otherwise. The provider maps a file once, so two results for the same file share their bytes. A
candidate need not cover the code point, so the caller checks, and skips a face it cannot open. The call is synchronous,
may read the file system, and may be made from any thread.

The desktop port implements the provider twice. On macOS it asks Core Text for the face of the character, then for
a fixed choice per language and the cascade list, and returns only faces with TrueType or CFF outlines: the system's
default Chinese face stores its outlines in a format that FreeType cannot draw. On Linux and Windows it looks for
well-known files, among them Noto Sans CJK, the Droid fallback and the Windows interface fonts, under the system and
user font directories. It does not read the Fontconfig configuration, so a font that is not in that list is not used.

## Application services

`CreateDefaultPort` takes `PortServices`, the services an application supplies in place of the port's own. Every
default port honours each member that is set. `PortServices::http_transport` replaces the port's `HttpTransport`:
`GetHttpTransport` returns it, the port's `http` and `https` byte stream loads through it, and the port offers no
path that would load those schemes another way, so the Apple port declares no URL player. A CA bundle path belongs
to the port's own transport and is invalid together with a supplied one.

## Network and stream providers

[ADR-0026](../adr/0026-network-stack-and-http-transport.md) (D-08) and
[ADR-0027](../adr/0027-protocol-scope-and-url-resolution.md) (D-14) put networking behind two kinds of port
interface. Both are in non-installed `internal_include/penumbra/interface/`: `http_transport.h` and
`stream_provider.h`. `Port` now also implements `HttpTransportProvider` and `StreamProviderCatalogue`, which is
the `kApiVersion` 2 change. Umbra's data-source layer and URL resolver that consume them are in
[data sources](data-sources.md).

**Sequences and callbacks.** Umbra calls `Start`, `Open`, `Cancel`, `Pause`, `Resume` and `Stop` on its
**network sequence** (ADR-0015), never from inside a port callback, and none of them blocks. A port may call a
callback from **any platform thread**, never under an internal lock. The in-tree receiver posts each callback
to the network sequence and discards what arrives after `Cancel`, as `CallbackDispatcher` does for stale
tickets. Every callback returns an `absl::Status` that reports a delivery failure, like `PlayerCallbacks`.
Callbacks never call back into the port.

**Time.** Every `arrival_time`, `request_start`, `response_start` and `completion` is an `absl::Duration` on the
monotonic clock that Umbra's task runners use (`TickClock`). The port takes an arrival time when the stack
hands over the bytes, before any post, so queueing delay never enters a bandwidth sample. Arrival times of one
request never decrease. The response starts at or after the request starts, and every chunk arrives between
response start and delivery completion. A value the stack
cannot observe is absent (`std::optional`) or, for `coarse_timing`, flagged, never a guessed zero.

### HTTP transport

| Call | Sequence, lifetime/ownership and result |
|------|----------------------------------------|
| `HttpTransportProvider::GetHttpTransport` | Control; returns the port's one shared transport, or a platform error. |
| `HttpTransport::Start` | Network; consumes the request (method, URL, headers, optional range, optional `SharedBytes` body for `kPost`, request class, priority hint, credentials opt-in, connect timeout, redirect policy) and retains the shared callbacks. Returns an exclusive handle. An empty URL, null callbacks, a non-positive connect timeout, a negative redirect limit or a body on a method other than `kPost` gives `kInvalidArgument`; a stopped transport gives `kFailedPrecondition`. No callback is made before `Start` returns. |
| `HttpTransportCallbacks::OnResponse` | Any platform thread; transfers the head: status, headers, protocol (`kUnknown` when the stack hides it) and the **final URL after redirects**. An HTTP error status is a response, not an error: Umbra's recovery decides what a 404 or 503 means (ADR-0018). Not called when the failure precedes any response. The desktop transport calls it when the header block of the final response ends, before any body byte, so a stall after the head leaves the head delivered; interim (`1xx`) responses, followed redirects and proxy `CONNECT` replies are never reported. |
| `HttpTransportCallbacks::OnChunk` | Any platform thread; transfers one body chunk as `SharedBytes`, never copied before the demuxer, with its monotonic arrival time. |
| `HttpTransportCallbacks::OnComplete` | Any platform thread; terminal. Metrics: status, protocol, final URL, request start, response start (time to first byte), completion, total body bytes, optional DNS, connect and TLS times, and `coarse_timing`, which a port sets when chunk times do not match network arrival, as `fetch` does. The optional `network_interval` is for a stack that measures the network apart from delivery, as Resource Timing does for `fetch`. It gives, on the same monotonic clock, the start and end of the time in which the body crossed the network. Its endpoints lie in order between request start and completion, and its end can precede the arrival of the last chunk. A port that sets it also reports the measured response start when the stack exposes one. Umbra then measures the link over this interval and not over the chunk times ([the link meter](abr-decisions.md#the-link-meter)). |
| `HttpTransportCallbacks::OnError` | Any platform thread; terminal. A canonical `absl::Status` whose cause (DNS, connection, TLS, timeout or reset) Umbra's recovery ladder classifies, with any attached ErrorDetail preserved. Exactly one of `OnComplete` and `OnError` ends a request. |
| `HttpRequestHandle::Cancel` | Network; idempotent and nonblocking. A callback already in flight may still arrive and Umbra discards it. After the transport's `Stop` succeeds the port makes no callback. |
| `HttpRequestHandle::Pause`, `Resume` | Network; stop and continue reading the connection as far as the stack allows, so flow control holds the server back instead of the port buffering the body. Umbra pauses a progressive download when its read-ahead is full and excludes paused intervals from bandwidth samples. A finished or cancelled request gives `kFailedPrecondition`. |
| `HttpRequestHandle` destruction | Network; cancels the request as `Cancel` does. |
| `HttpTransport::Stop` | Control; the common terminal barrier. Success means no new callback can begin and every callback in progress has completed. A port that cannot yet promise that returns `kUnavailable` without blocking, and Umbra retries on a later task. A stopped transport rejects `Start`. |

Transports keep **no retry or policy state**. The one allowed replay is a transparent resend of a request that
failed on a reused keep-alive connection before any response byte, which is not an attempt. Request filters,
CMCD, retries, failover and the idle-read timeout stay in Umbra; only the connect timeout, which only the stack
can observe, travels in the request. Transports follow redirects themselves up to `max_redirects`, refuse an
HTTPS to HTTP redirect unless `allow_https_downgrade` is set, and report the final URL. `RedirectPolicy` defaults
to 20 redirects, the Fetch Standard's limit and the `network.http.max_redirects` default, and to no downgrade. Native transports store no cookie, credential or response. `include_credentials` is the web opt-in.

Request classes are `kManifest`, `kLicence`, `kInit`, `kMedia` and `kPrefetch`. M1 implements the classes and
cancel-on-supersede: Umbra cancels the handle of a superseded request, such as a media request that a seek left
behind. Concurrency caps and the priority hint's effect arrive with the segment scheduler (#103).

**Transport error statuses.** A transport reports the cause of a failure in the canonical code, which Umbra maps to
the catalogue ([data sources](data-sources.md#http-sources)):

| Cause | Code |
|-------|------|
| Connect timeout, or a transfer that the stack times out | `kDeadlineExceeded` |
| DNS, refused or reset connection, protocol error | `kUnavailable` |
| TLS handshake or certificate verification failure; the message starts with `TLS:` | `kUnauthenticated` |
| Redirect limit exceeded, or an HTTPS to HTTP redirect that policy refuses | `kFailedPrecondition` |
| Malformed URL or unsupported scheme | `kInvalidArgument` |
| A callback that failed to deliver | `kAborted` |

### Desktop transport

`CurlHttpTransport` (`penumbra/desktop`, target `penumbra::desktop_http`) implements `HttpTransport` on macOS and
Linux with libcurl's multi interface, OpenSSL 3 and nghttp2 ([ADR-0026](../adr/0026-network-stack-and-http-transport.md)).

- **Threads.** One worker thread drives the multi handle. `Start`, `Cancel`, `Pause` and `Resume` only queue work and
  wake it with `curl_multi_wakeup`, so none of them blocks. Every callback runs on the worker, never under the
  transport's lock.
- **Callbacks.** The head is delivered with the first body byte, or at completion for a response without a body, so
  the status, the headers, the protocol and the final URL are those of the response after redirects. Each chunk is
  copied once out of libcurl's buffer into `SharedBytes` with an arrival time taken in the write callback. The metrics
  report the request start, the response start from libcurl's start-transfer time, the completion, the body size and,
  where libcurl measured them, DNS, connect and TLS times; a reused connection reports none.
- **Pause.** `Pause` makes the write callback return `CURL_WRITEFUNC_PAUSE` and calls `curl_easy_pause`, so libcurl stops
  reading the socket and TCP or HTTP/2 flow control holds the server back. `Resume` continues. A finished or cancelled
  request gives `kFailedPrecondition`.
- **Redirects.** `CURLOPT_FOLLOWLOCATION` with `max_redirects`. For an HTTPS URL without `allow_https_downgrade`,
  redirects are limited to HTTPS. libcurl does not forward an `Authorization` header to another host.
- **HTTP version and encoding.** HTTP/2 over TLS through ALPN, HTTP/1.1 otherwise. The transport sets no
  `Accept-Encoding` of its own when the request has none and then accepts every encoding libcurl decodes.
- **Retries.** None. libcurl's transparent resend on a stale keep-alive connection is the one replay, as ADR-0026 allows.
- **TLS trust.** Verification is on, for the peer and the host. On Linux the transport finds the distribution's CA bundle
  at run time (`/etc/ssl/certs/ca-certificates.crt`, then the Red Hat, SUSE and `cert.pem` locations) and sets it with
  `CURLOPT_CAINFO`. On macOS it sets no CA file, because a CA file bypasses SecTrust: vcpkg's `curl` port builds libcurl
  with `USE_APPLE_SECTRUST` for OpenSSL on Apple targets, so libcurl verifies against the Keychain. The tests reject a
  self-signed certificate on both platforms; they make no external connection, so Keychain trust of a public root
  is checked by hand rather than in CI. `CurlTransportOptions::ca_bundle_path` replaces the bundle, which tests and
  integrators with a private CA use; on macOS it bypasses SecTrust. System proxy settings stay unused.
- **OpenSSL series.** The baseline's OpenSSL 3.6 series ended support on 2026-11-01, so `cmake/ports/openssl` overlays
  OpenSSL 3.5.4, a long-term support series until 2030-04-08.
- **`Stop`.** Marks the transport stopped, cancels every request and returns `kUnavailable` while a callback is in
  flight. After it succeeds no callback begins.

The tests run this transport against an in-process HTTP and HTTPS server on the loopback interface: range, redirect,
authentication, TLS, pause and cancel cases, with no external network.

### Stream providers

`ByteStreamProvider` and `ElementaryStreamProvider` serve the schemes that are not plain HTTP and the `file`
scheme; the HTTP byte stream that Umbra builds on `HttpTransport` is the `http` and `https` provider. A port
lists its providers through `StreamProviderCatalogue`, and Umbra's scheme registry registers each of their
lowercase `Schemes()`.

| Call | Sequence, lifetime/ownership and result |
|------|----------------------------------------|
| `StreamProviderCatalogue::ByteStreamProviders`, `ElementaryStreamProviders` | Control; return the shared providers the port supports, which may be none. Umbra registers them once when it starts. |
| `ByteStreamProvider::Schemes`, `ElementaryStreamProvider::Schemes` | Control; the lowercase schemes the provider serves. Empty, invalid or duplicate schemes make registration fail. |
| `ByteStreamProvider::Open` | Network; consumes a request: the stripped URL (never user information), a start offset and optional length, an optional `Credential` that Umbra moved out of the URL, the request class and optional extra request headers (Umbra's CMCD header mode for an initial manifest; the field is additive, defaults to none and leaves `kApiVersion` unchanged, and a provider with no network request ignores it), and an optional connect timeout (`ByteStreamRequest::connect_timeout`; zero, the default, leaves the provider's own timeout; the field is additive and leaves `kApiVersion` unchanged, and a provider with no connection ignores it), and optional protocol options (`ByteStreamRequest::options`, key and value pairs named after the `network.*` settings, holding the settings set above the port defaults and the per-source options for the request's scheme; the field is additive, defaults to none and leaves `kApiVersion` unchanged, and a provider ignores keys it does not own). Retains the shared callbacks. An offset on a stream that is not seekable gives `kInvalidArgument`. |
| `ByteStreamProvider::ListSiblingFileUrls` | Network; optionally enumerates sibling file URLs and reports the result from any platform thread. The default reports `kUnimplemented`; the caller posts results back to its sequence. |
| `ByteStreamCallbacks::OnOpen` | Any platform thread; first callback. Reports `seekable`, the `size` if known, the content type and the final URL. Live transports are neither seekable nor sized. |
| `ByteStreamCallbacks::OnData`, `OnEnd`, `OnError` | Any platform thread; each chunk is `SharedBytes` with its arrival time. `OnEnd` and `OnError` are terminal and exclusive. |
| `ElementaryStreamProvider::Open` | Network; the same request rules without a byte offset. The credential carries an RTSP user name and password, and `ElementaryStreamRequest::options` carries the protocol settings as for a byte stream. |
| `ElementaryStreamCallbacks::OnStreams` | Any platform thread; first callback, with each stream's configuration as `StreamInfo` (#51). |
| `ElementaryStreamCallbacks::OnSample`, `OnEnd`, `OnError` | Any platform thread; each `EncodedSample` shares its bytes and has an arrival time. Samples join the pipeline where demuxed ones do. |
| `ByteStream`, `ElementaryStream` `Cancel`, `Pause`, `Resume` | As for `HttpRequestHandle`. Destroying the stream cancels it. |
| `ByteStream::GetTransportStatistics` | Control; Umbra asks on every time update while playing. Returns the packets received, lost, dropped and retransmitted since the stream connected, the round-trip time and the negotiated latency, or none. The default returns none, and a transport returns none until it connects. The call must not block, so a provider that samples on its own thread copies the figures under a lock. The method is additive and leaves `kApiVersion` unchanged. |

A seek on a byte stream is a new `Open` at the new offset. Providers deliver errors as ADR-0018 statuses and
make no callback after cancellation completes. Blocking socket or library calls run as `MayBlock` work on
the port's workers, never on a sequence. Credentials are held in memory only and never logged.

**The `file` provider.** Every port that can read local files registers a `file` `ByteStreamProvider`. It checks
the URL in `Open` and returns `kInvalidArgument` for a remote host, a malformed percent escape or a missing path,
then does all file work on a worker. Sibling enumeration is capped at 4096 regular files. Its `OnOpen` reports `seekable` true, the file size, an empty content type and
the requested URL. A missing file ends the stream with `OnError(kNotFound)`, an unreadable one with
`kPermissionDenied`, a directory or other non-regular file with `kFailedPrecondition` and a failed read with
`kUnavailable`; Umbra maps these to the catalogue (see [data sources](data-sources.md#byte-stream-data-source)).
The desktop port serves it from the standard library in `penumbra/desktop`.

## Starboard lesson coverage and reserved slots

The research table predates ADR-0016. Where the accepted ADR reserves a decision, this change preserves that
reservation rather than modifying the accepted ADR body or designing the later feature.

| Research §7 row | v1 realisation or ADR-recorded deferral |
|-----------------|----------------------------------------|
| Push model / needs-data → one write | Player, NeedsData and per-stream single-use grants. |
| Seek tickets | Seek/Flush, ticketed samples/events, double generation check in CallbackDispatcher. |
| Arbitrary callback threads / no reentry | Any-thread enqueue, control-only delivery and debug CallbackScope/PortCallScope diagnostics. |
| Preferred output mode | QueryDecoding's per-stream output modes and preferred mode, and the mode committed in PlayerConfig and StreamConfig. |
| Bounds and z-order | OutputBounds and SetBounds, presentation-ordered updates at display rate; D-19/D-23 reserve composition. |
| MIME/key-system capability probe | CapabilityRequest and synchronous QueryDecoding, supported/smooth/power-efficient per ADR-0016. Speed budget/cache conformance is #71. |
| In-place codec-switch query | CanChangeType and sample config_change, with recreate fallback for unsupported changes. |
| Maximum video capabilities | PlayerConfig.video_ceiling before resource allocation. |
| Capability changed/restart | PortErrorCategory::kCapability plus RecoveryHint::kRecreate and canonical non-OK Status. Umbra attempts recreation and, if its attempt budget is exhausted, maps an untagged status to `CapabilityChanged` (4004, category decode, degraded, MediaError 3). An attached authenticated detail takes precedence; a failure to create the replacement uses the creation failure mapping instead. |
| EME DRM handle/session model | ADR-0016 explicitly reserves CDM attachment to D-27; encryption metadata and StreamConfig scheme are present now, no invented CDM interface. |
| Player instance limit | GetLimits and CreatePlayer's `kResourceExhausted`; one instance per playback. |
| Local/remote audio latency | PlaybackSnapshot and AudioSink::GetOutputLatency. |
| Optional URL-player escape hatch | [URL player](#url-player): `UrlPlayerProvider` and `UrlPlayer`, optional and declared in the capability set. D-20 (ADR-0045) decides when Umbra uses it, and [URL player](url-player.md) holds the selection rules. DRM on this path stays with D-27. |
| NPLB conformance | ADR-0016 reserves the suite; #71 implements it as the [port conformance kit](porting-guide.md). The fake port passes it, which certifies no hardware. |

DRM attachment and UI/ad overlay composition remain with their named decisions. The network
interfaces that D-08 (#8) and D-14 (#14) left open are declared in
[Network and stream providers](#network-and-stream-providers).

**Errors:** the existing Status boundary deliberately contains no new structured payload/catalogue. #49's merged
`MakeError`/`GetErrorDetail` helpers and catalogue integrate without changing these interfaces; an integration
test passes their `kDecoderFallback` ErrorDetail through both port events and delivery failures. For capability
change/recreate, the port supplies the canonical status and Umbra applies the catalogue fallback above without
requiring Penumbra to depend on Umbra. Instance exhaustion uses the creation failure mapping.

**API reference:** every call's semantics are documented here, without source comments. The installed value
types (`port_types.h`, `interface.h` and the media types) are in the
[C++ API reference](https://lux.cat/api/cpp/), whose build fails on an undocumented
or stale symbol. The abstract interfaces in `internal_include/` are not installed, so this page remains their
reference.

## Verification scope

`penumbra_port_test` implements the whole abstract contract in `test/penumbra_interface/fake_port.*` and
`fake_network.*`: player/factory, both decoder paths, both sinks, capabilities, runner, logging, memory pressure,
the scripted HTTP transport and both stream providers. It uses
Umbra's existing manual runner and virtual clock, not sleeps or platform SDKs. Its miniature decoder emits
synthetic port-owned output, not actual codec results; it is not a codec capability oracle.

Tests exercise one-write grants, input zero-copy lifetime, fragments, queued and late stale callbacks,
cross-thread marshalling, increasing Seek/Flush tickets, EOS/reset, instance exhaustion, version rejection,
output modes, latency, canonical errors/recreate hints, Stop suppression and debug reentrancy. Queued follow-up
calls from callbacks are allowed. Decoder output owners remain alive after decoder destruction. Both installed
headers and each internal contract header compile alone at exactly C++20; the installed-consumer test additionally
rejects Abseil and C++23 in installed headers.

The fake port also has a URL player (`test/penumbra_interface/fake_url_player.*`), a deterministic model that loads a
served description, prerolls, presents up to its loaded range, starves when loading is stalled and ends at the
duration. It is driven by `Advance`, declares every feature except interstitials, and passes the `UrlPlayerConformance`
suite; four fault switches prove that the suite rejects a port that reports `kReady` before its description, presents
after the end, keeps an old ticket after a seek or selects a track without the feature.

The fake sinks also exercise real cross-thread source calls. A lock-free atomic closed-bit/in-flight-count
barrier rejects new source entries once Stop begins. Stop returns `kUnavailable` while an earlier source call
remains in flight, without blocking or releasing the source; a later successful Stop observes its completion
and releases the source on control. The audio path neither copies shared pointers nor locks/allocates/destroys
owners. Deterministic tests suspend a source with atomics, prove Stop's nonblocking failure and retained lifetime,
resume/join it, then prove successful Stop and suppression of subsequent platform callbacks under TSan.

The fake audio sink supports **interleaved F32 only** and retains Start's channel count to calculate whole-frame
sizes. Other formats, including U8 (whose silence is 128, not zero), return `kUnimplemented` rather than falsely
claiming support. A short read keeps valid whole frames and fills the remaining F32 output bytes with zero
silence; complete underrun and callbacks after Stop likewise produce silence. A malformed source count or
non-whole-frame destination produces silence and an observable `kDataLoss` from GetOutputLatency. The fake
player emits one aggregate EOS only after all per-track EOS events in each generation, resetting on both
Seek and Flush.

The network fakes replay scripted responses from a test thread, as a platform thread would. They check that a
script has monotonic arrival times and metrics, and the tests verify the order of head, chunks and completion,
zero-copy chunks, an error status that is a response, a transport failure that keeps its ErrorDetail, idempotent
and quiet cancellation, pause and resume, a nonblocking `Stop` that reports an in-flight callback under TSan,
marshalling to a sequence from another thread, and the request class, range, body and opt-ins that reach the
transport. The provider tests cover seekability and size, live streams, credentials, elementary-stream
configurations and samples, and cancellation.
