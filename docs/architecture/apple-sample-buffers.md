# Apple sample buffers

[ADR-0045](../adr/0045-render-apple-playback-from-sample-buffers-with-an-avplayer-capability-in-m7.md) makes the
sample-buffer pipeline the default Apple playback path. Umbra demuxes and Penumbra hands compressed samples to
`AVSampleBufferVideoRenderer` as `CMSampleBuffer` objects. The `penumbra::apple_core_media` library
(`penumbra/apple/core_media_convert.*`) is the first building block of that path: it converts the interface types
into Core Media types and nothing else. It owns no renderer, queue or clock, and it builds only with
`LUX_PORT=apple`.

| Function | Purpose |
|----------|---------|
| `CreateVideoFormatDescription` | Builds a `CMVideoFormatDescription` from a video `StreamInfo`. |
| `CreateVideoSampleBuffer` | Wraps one `EncodedSample` in a ready `CMSampleBuffer`. |
| `CreateAudioFormatDescription` | Builds a `CMAudioFormatDescription` from an audio `StreamInfo` (AAC, AC-3, E-AC-3). |
| `CreateAudioSampleBuffer` | Wraps one compressed audio `EncodedSample` as a one-packet `CMSampleBuffer`. |
| `ToCoreMediaTime`, `FromCoreMediaTime` | Convert `MediaTime` and `Timestamp` to and from `CMTime`. |

## Format descriptions

H.264, HEVC and AV1 are supported. The codec record that the container stores (`avcC`, `hvcC` or `av1C`, as
`StreamInfo::codec_config`) is attached unchanged as a sample description extension atom, so Core Media and
VideoToolbox read the parameter sets and profile from the record itself. A record that is too short, has the wrong
version or marker, or is missing is refused with `InvalidArgument`. Other codecs return `Unimplemented`.

The description also carries:

- The colour primaries, transfer function and matrix, when the stream states a code that Core Media names. Codes
  without a Core Media name, and unspecified codes, add nothing so that the decoder falls back to the bitstream.
- The full-range flag, only when the stream states its range.
- The pixel aspect ratio, only when it differs from one to one.

HDR static metadata and Dolby Vision configuration are not mapped yet. They arrive with the HDR output work in
[#261](https://github.com/LuisAhumadaMartens/Lux/issues/261).

## Sample buffers

A sample buffer holds one sample. Its timing entry carries the duration, presentation time and decode time of the
`EncodedSample`; unknown values become invalid `CMTime` values. Samples that are not key frames carry the
`kCMSampleAttachmentKey_NotSync` attachment.

- **Zero copy.** The block buffer points at the memory of the `SharedBytes` and keeps a reference to it until Core
  Media releases the block. Core Media treats the block as writable, so the bytes must stay read-only. This holds
  while samples are clear; an encrypted sample is refused with `Unimplemented`, and FairPlay support in M9 has to
  decide where decryption output lands. How the key attaches to a buffer is
  assessed in [content keys and `CMReadySampleBuffer`](../research/cmreadysamplebuffer-migration.md).
- **Length-prefixed units.** H.264 and HEVC samples must be length-prefixed with the length size that the codec
  record declares. Samples that arrive in Annex B form (`NalUnitFraming::kAnnexB`) are converted to that form in a
  copy. Start codes of three or four bytes and trailing zero bytes are handled. A sample without a start code is
  refused.
- **Timestamps.** A `Timestamp` keeps its time base exactly when the denominator fits a 32-bit timescale, as with
  the 90 kHz and 1001/30000 bases. Otherwise it is rounded to a microsecond. `MediaTime` always uses a microsecond
  timescale and rounds to the nearest microsecond on the way back.

## Video output

The `penumbra::apple_video` library (`penumbra/apple/sample_buffer_video_feed.*` and
`penumbra/apple/sample_buffer_video_output.*`) feeds those sample buffers to the display. It has two parts.

`SampleBufferVideoOutput` wraps an `AVSampleBufferDisplayLayer` and enqueues through its `sampleBufferRenderer`
(`AVSampleBufferVideoRenderer`, iOS and tvOS 17, macOS 14). It reports readiness, status and
`requiresFlushToResumeDecoding`, calls back when the renderer is ready for more data, and can notify when the
clock reaches a media time. On iOS and tvOS it follows the application's background notifications to answer
`CanResumeDecoding`, and `SetDecodingResumptionCallback` fires when the application returns to the foreground or the
flush requirement changes, so a paused player redraws without waiting for new samples. The output joins a caller-supplied `AVSampleBufferRenderSynchronizer` (the audio
output exposes its own through `SampleBufferAudioOutput::Synchronizer`) so audio and video share one clock, or it
creates a synchroniser of its own for video-only playback. `DisplayLayer` returns the layer for the UI to host.
A failed renderer maps to `DataLoss` for a decode failure, `Unavailable` when the media services were reset or the
session was interrupted, and `Internal` otherwise.

`SampleBufferVideoFeed` sits between the pipeline and any `SampleBufferVideoRenderer`, so its rules are tested
against a fake renderer without a decoder:

| Rule | Behaviour |
|------|-----------|
| Seek tickets | `Flush` flushes the renderer, drops the recovery journal and returns a new ticket. `Enqueue` with an older ticket returns `Aborted` and enqueues nothing, so a callback that raced a seek cannot show a stale frame. |
| Key frame first | After a flush the first sample must be a key frame (no `NotSync` attachment); a delta frame returns `FailedPrecondition`. |
| Back-pressure | A renderer that is not ready returns `ResourceExhausted`; the caller waits for the ready callback and retries. |
| Late frames | A sample whose presentation end is at or behind the playhead gets `DoNotDisplay`, so it is decoded for reference but never shown. The feed counts them. |
| Session recovery | The feed journals the samples from the key frame under the playhead onwards, up to `max_recovery_bytes` (64 MiB); over the budget it retires the oldest group of pictures first. When the renderer reports `requiresFlushToResumeDecoding` the feed flushes it and re-feeds the journal, resuming across back-pressure with `Pump`, without reloading the source. |
| Background | A renderer that needs a flush also reports a failed status, which is not a failure of the player. While the application is in the background the feed does not flush: it keeps accepting samples into the journal, so audio and the clock carry on, and it replays them when the application returns. Picture in picture keeps the decoder, so it never takes this path. |
| Unrecoverable | If the group of pictures outgrew the journal, recovery returns `DataLoss`, advances the ticket and requires a new key frame, so the caller seeks back to one. |

`SampleBufferVideoFeedStats` counts enqueued, late, stale, recovered, re-fed and unrecoverable samples for the QoE
metrics.

## Player

[ADR-0067](../adr/0067-play-apple-sample-buffers-through-a-port-owned-player-that-reuses-the-presentation-controller.md)
decides how the building blocks become a `penumbra::Player`. The `penumbra::apple_player` library
(`penumbra/apple/sample_buffer_player.*` and `penumbra/apple/sample_buffer_session.*`) holds the result.

`CreateSampleBufferPlayer(config, callbacks, dependencies)` returns the player, as `CreateMsePlayer` does for the web
port. The dependencies are a `SampleBufferSession`, the control task runner and `SampleBufferPlayerOptions`. The player
runs only on the control sequence, and a platform callback only posts a task to it.

| Piece | Behaviour |
|-------|-----------|
| Streams | One video stream in punch-out mode and one audio stream at most. H.264, HEVC and AV1 video and AAC, AC-3 and E-AC-3 audio, as far as the conversions go. Text streams, fragments, encrypted streams and a committed texture mode with video return `Unimplemented` at creation or write. A committed output mode concerns video, so a player with audio alone accepts `texture`, the mode its audio answers. |
| Clock | The synchroniser. `GetSnapshot` reads it, `Seek` and `Flush` set it with `Hold`, and the controller decides when it runs. |
| States | `PresentationController` with a video preroll of one sample, an audio preroll of 200 ms and a high watermark of `enqueue_ahead`. The events are those of the reference player. |
| Grants | Sized from the missing time and the duration of the last sample, at most 30 video or 48 audio samples, and withheld while a full grant waits in the staging list. |
| Back-pressure | A renderer that is not ready leaves samples in a staging list. A one-shot ready request wakes the player, and only while the list is not empty. |
| Ticks | Every quarter of `enqueue_ahead` (at least 10 ms) while the clock runs, plus a boundary observer at the last presentation time for the end of the stream. |
| Seeks | A new ticket flushes both renderers and the feed, drops staged samples, grants and wake-ups, and holds the clock at the target. Samples before the target are not shown and not counted as drops. A frame's end is rounded to the microsecond, the precision of a seek position, before the two are compared. |
| Failures | One `PortError` per generation: `DataLoss` is decode and recreate, `Unavailable` is platform and transient, anything else is output and fatal. A renderer that needs a flush after the background is re-fed without an error. |
| Resumption | The session reports when a held or flushed video renderer can take data again, and the player updates even when it is paused. A `Stop` removes the observer. |
| Counters | Enqueued samples are decoded, `DoNotDisplay` samples are dropped, and delta frames before the first key frame are corrupted. |

`enqueue_ahead` is the media time queued ahead of the clock. Umbra passes `playback.enqueue_ahead_ms` (500 ms by
default, 100 to 5000 ms) in `PlayerConfig::enqueue_ahead`, and the value applies from the next load. A direct user of
the port who leaves that field unset gets `SampleBufferPlayerOptions::enqueue_ahead`, which also holds the audio preroll
and the grant sizes. A value outside the range is refused when the player is created.

`CreateSystemSampleBufferSession(has_video, has_audio)` builds the real session. It joins the display layer to the audio
output's synchroniser, or creates its own for a video-only stream, and exposes `DisplayLayer` for the UI to host.

## Port

`CreateApplePort` (`penumbra/apple/apple_port.h`) assembles the Apple `Port` from the pieces above. `CreateDefaultPort`
builds it for the C API, and Umbra's `Player::Create` selects it when `LUX_PORT=apple`, so the Swift SDK reaches it
through the C ABI.

| Part | Behaviour |
| --- | --- |
| Players | One player at a time. `CreatePlayer` builds a `SampleBufferSession` for the streams of the configuration (video, audio or both) with the session factory, hands it to `CreateSampleBufferPlayer` and wraps the result in a lease. A second player fails with `ResourceExhausted` until the first is destroyed. |
| Display layer | `GetApplePlayerDisplayLayer(player)` returns the `AVSampleBufferDisplayLayer` of a player of this port, or null. The player retains it, so it outlives the session. |
| Video output | `Port::SetVideoOutput` takes the host `CALayer*` and shows the layer of the current player inside it, as the [port contract](port-contract.md#video-output) describes. |
| Control runner | The embedder's runner, set with `SetControlTaskRunner`. A port with none creates a serial dispatch queue on demand. A player cannot be created before one exists. |
| Capabilities | The `AppleCapabilityProvider` answers, except that a supported video stream offers punch-out only, as ADR-0067 requires. `CanChangeType` answers for punch-out video what the sample player does with the write: it is true for a supported, unencrypted H.264 or HEVC configuration that states its codec record. |
| Components | There are no decoder candidates, and the decoder and sink factories return `Unimplemented`: the renderers are the decoder and the output. |
| Transport | `UrlSessionHttpTransport`, and an HTTP byte-stream provider on top of it for progressive media. The provider is a copy of the web port's, because ports never depend on each other. |
| URL player | The AVPlayer provider, so the path selection of [ADR-0045](../adr/0045-render-apple-playback-from-sample-buffers-with-an-avplayer-capability-in-m7.md) finds it. |
| Other | No fallback demuxer and no elementary-stream providers. Log lines go to `os_log`. Caption preferences report `enabled` only when the user's Media Accessibility display type is Always On (see the caption defaults in [CEA caption decoding](cea-caption-decoding.md)). The character size, colours, opacities and text edge style are reported only where Media Accessibility marks the user's value as overriding the content; the caption font is not reported. The device memory signals report the physical memory from `hw.memsize`. |

`ApplePortOptions` replaces each of these with a fake in tests: the session factory, the transport, the platform probe,
the output change observer, the URL player provider, the caption display source, the player options and the log
function.

`penumbra_apple_port_test` covers the table above with the real renderers and the H.264 and AAC clips: the player
lease, the stream types reaching the session factory, the punch-out answers, the dispatch runner's ordering and
delays, delegation to the URL player provider, and the HTTP byte-stream provider's range, length and content-type
rules. Build and run it as above with the target `penumbra_apple_port_test`.

## Audio

[Apple audio](apple-audio.md) describes the audio conversions, the renderer output, and the audio session.

## Tests

`penumbra_apple_core_media_test` runs the conversions against the H.264, HEVC and AV1 clips in
`test/fixtures/decode`, read through the Umbra MP4 demuxer. It checks the record bytes, the dimensions, the colour
extensions, the timing and attachments of every sample, the zero-copy pointer and the lifetime of the bytes. It
also decodes every sample of the H.264 and HEVC clips through a `VTDecompressionSession` and expects one frame
per sample at the clip's size; a machine whose VideoToolbox lacks a decoder skips that case.

Build and run it on macOS with:

```sh
cmake --preset debug -DLUX_PORT=apple -B build/apple
cmake --build build/apple --target penumbra_apple_core_media_test
ctest --test-dir build/apple -R penumbra_apple_core_media_test
```

`penumbra_apple_video_test` checks every feed rule with a fake renderer, including 100 random seeks that must not
let a stale sample through. It also plays the H.264, HEVC Main and HEVC Main10 clips to their last frame through a
real display layer, runs 100 random seeks against it and expects no renderer failure, and checks the shared
clock. Build and run it as above with the target `penumbra_apple_video_test`.

`penumbra_apple_player_test` drives the player with a fake session and the H.264 B-frame and AAC clips: creation rules,
grant and ticket rules, the presentation grammar (ready, presenting, starved, end of stream), back-pressure on both
renderers, seeks and 100 random seeks, failure mapping, the background hold and re-feed, and `Stop`. Three cases play the
H.264, HEVC Main and HEVC Main10 clips to the end through the real display layer at four times the speed and expect no
error and every sample enqueued. Build and run it the same way with the target `penumbra_apple_player_test`.

`penumbra_apple_conformance_test` runs the port conformance kit against `CreateApplePort`: every suite except
`UrlPlayerConformance`, which `penumbra_apple_url_player_test` runs against the AVPlayer URL player. Each case gets the
port with a stepped fake session, so the clock moves only when the suite advances it, and the control runner holds every
delayed task until the next step. The fixture is the H.264 B-frame clip and the AAC clip from `test/fixtures/decode`,
and `enqueue_ahead` is set to its maximum so that feeding a whole clip never waits for the clock.

The suites that build players from the kit's synthetic streams reach the port through `PortHarness::AdaptPlayerConfig`.
The Apple harness gives each synthetic stream the codec configuration of the fixture clip and the punch-out output
mode, so the port builds real format descriptions; the four-byte samples are never decoded because the renderers of
the stepped session discard them. Error injection goes through `InjectApplePlayerErrorForTesting`, which delivers the
event under the player's current seek ticket. The transport and byte-stream cases run against a loopback HTTP server
inside the test process, through the port's own `URLSession` transport.

The suites that need a data request hook, a clock step, texture output, a vsync or audio drive, a stepped transport,
an elementary stream, a byte stream that the case can hold back, or a truncation guard report their cases as skipped.
The `penumbra_apple_conformance_report` test checks that no case fails, that the report lists no unexpected result and
that the suites and cases which can run did.

The byte-stream provider sends `Accept-Encoding: identity` unless the caller set that header. `URLSession` otherwise
offers compression on its own, and the provider refuses an encoded response because its byte offsets and length do not
match the resource.

A `URLSession` task names the protocol only in the metrics it gathers as it finishes, so the response head of this
port reports the protocol as unknown and the completion metrics carry it.

Three rules of the contract showed up while the suites were enabled. A write, an end of stream, a seek or a flush
never makes the next grant usable before it returns: the player withholds grants during the call and issues them from a
task posted to the control sequence. A change between H.264 and HEVC is applied in place, because an HLS ladder may mix
them and the display layer starts a new decompression session for the new format description. Any other change of
codec, or of the audio configuration of an AAC track, answers `kUnimplemented` without consuming the grant, and
Umbra [recreates the player](playback-state-machine.md#refused-changes). The port answers
`kUnimplemented` to the fallback demuxer probe, as every port without the slot does, and `WriteFragment` answers
`kInvalidArgument` because a sample player takes no fragments.

### On the simulators

The Apple packages workflow builds every `penumbra_apple` test for the iOS and tvOS simulators and runs it there
with `xcrun simctl spawn`, the port conformance kit included. To run the same tests locally, boot one simulator of
the platform and use its preset:

```sh
cmake --preset apple-ios-simulator-tests
cmake --build --preset apple-ios-simulator-tests
ctest --preset apple-ios-simulator-tests
```

`apple-tvos-simulator-tests` does the same on an Apple TV simulator. The presets target the booted device. With more
than one booted, pass the identifier of the one to use when configuring, as
`-DCMAKE_CROSSCOMPILING_EMULATOR="xcrun;simctl;spawn;<identifier>"`.

## Not covered yet

The `file` scheme, the software fallback for AV1 and the runs on the
reference devices (including a real background and foreground cycle) remain in
[#204](https://github.com/LuisAhumadaMartens/Lux/issues/204). The port activates the audio session through
`ApplePortOptions::audio_session_factory`; it does not yet hand the display layer to a UI, which belongs to the
SwiftUI renderer. The audio path is [#205](https://github.com/LuisAhumadaMartens/Lux/issues/205), described in
[Apple audio](apple-audio.md).
