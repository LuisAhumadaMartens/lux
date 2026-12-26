# 0067 — Play Apple sample buffers through a port-owned player that reuses the presentation controller

- **Status:** Accepted
- **Date:** 2026-12-18
- **Deciders:** @LuisAhumadaMartens
- **Definition issue:** #204

## Context

[ADR-0045](0045-render-apple-playback-from-sample-buffers-with-an-avplayer-capability-in-m7.md) chose the
sample-buffer pipeline as the default Apple path and the `AVSampleBufferRenderSynchronizer` as the clock master. The
building blocks exist on main: the Core Media conversions, `SampleBufferVideoFeed` with its seek tickets and
recovery journal, `SampleBufferVideoOutput`, `SampleBufferAudioOutput`, the capability provider and the URLSession
transport. Nothing consumes them. There is no `penumbra::Player` for `LUX_PORT=apple`, so a seek ticket, a grant, a
presentation state or a renderer failure never reaches Umbra.

[ADR-0016](0016-penumbra-port-contract.md) lets a port implement the player contract directly, as the MSE port does,
or build the reference player from decoders and sinks, as the desktop port and the WebCodecs path
([ADR-0057](0057-play-the-webcodecs-path-through-the-reference-player.md)) do. The choice is not free here. The
reference player owns its clock, its frame queue, its audio ring and its cadence estimator, and ADR-0045 puts all four
in the platform on this path. Five questions are open:

1. Which of the two ways to implement the contract fits a pipeline that never decodes in the common case.
2. How the presentation states and the grants are produced when the platform, not the port, owns the clock.
3. Which thread touches the AVFoundation objects, given that the embedder's control sequence is often the main run
   loop.
4. How far ahead of the clock the port enqueues, and what wakes it.
5. How a codec that the system cannot render, AV1 without a hardware decoder, still plays.

## Decision drivers

- One definition of the presentation states for every port (ADR-0049): the same events, in the same order.
- The synchroniser is the clock. The port reads it and never estimates it.
- No lock and no thread of the port's own: platform callbacks do nothing but post to the control sequence.
- Every platform object sits behind a C++ interface that host tests can fake, as the MSE path does with
  `MediaSourceDriver`.
- A failure of the platform path reaches Umbra as a `PortError` with a hint, never as a silent stall.

## Considered options

Structure:

1. **The reference player with a passthrough decoder.** A decoder that returns the compressed sample as a "frame" and
   a video sink that enqueues it. Keeps one player, but `DecodedVideoFrame` and `DecodedAudioBuffer` cannot carry
   compressed samples, the reference player's media clock would run beside the synchroniser, and its queues, drop
   accounting and cadence estimator would measure the wrong thing.
2. **A port-owned player on Core Media objects that reuses `PresentationController`.** The player implements
   `penumbra::Player` itself. It takes only the portable state machine from the reference player.
3. **A port-owned player with its own state machine.** Matches option 2 on behaviour and repeats the controller and
   its test suite.

Software fallback:

1. **Decode in a worker and enqueue the decoded frames as uncompressed sample buffers** on the same display layer.
2. **Offer texture output** through the reference player and a Metal presenter for those streams only.

## Decision

Chosen options: **2 for the structure and 1 for the fallback.**

### The player

`penumbra::apple::SampleBufferPlayer` (`penumbra/apple/sample_buffer_player.*`) implements `penumbra::Player`. It runs
only on the control sequence, takes its renderers and clock from a `SampleBufferSession`, and holds the portable
`PresentationController` for the states and the grants. `CreateSampleBufferPlayer` mirrors `CreateMsePlayer`: the port
class builds one session per player and hands it over with the control runner and the options.

`SampleBufferSession` is the one seam. It exposes the video renderer (`SampleBufferVideoRenderer`, already the seam of
the feed), an audio renderer interface, the clock (`Start`, `SetRate`, `Hold`, `Now`) and three wake-ups. The system
implementation (`CreateSystemSampleBufferSession`) joins a `SampleBufferVideoOutput` to the audio output's
synchroniser, or uses the video output's own synchroniser when there is no audio stream. Tests use a fake session.

### Clock and states

- The synchroniser is the master. `GetSnapshot` reads its time. `Seek` and `Flush` set the time with `Hold`, which
  is `setRate:0 time:`, so the first frame of a paused seek shows without starting the clock.
- The levels that the controller reads are measured against the synchroniser: `buffered` is the end of the last
  enqueued or staged sample minus the clock, and `units` is the number of video samples whose end is still ahead.
  Video prerolls with one sample, audio with 200 ms, and a stream is full at the enqueue-ahead limit. The controller
  is unchanged, so the events are the ones in [presentation flow](../architecture/presentation-flow.md).
- A rate of zero or a held phase calls `Hold`. A positive rate while presenting calls `Start` or `SetRate`. A rate
  outside the audible range of the configuration mutes the audio renderer instead of stopping the clock.
- The audio renderer is the clock master of the controller whenever an audio stream exists, which matches the
  synchroniser: audio starvation holds the clock and reports `kStarved`, and late video is dropped by the renderer.

### Threads

- Every `Player` method and every call into an AVFoundation object runs on the control sequence. `enqueue` is cheap and
  asynchronous, so decoding never happens on that sequence.
- The platform's callbacks are the renderer-ready request, the boundary time observer and nothing else. Each runs on a
  private serial queue and posts one task to the control sequence through a weak pointer. The task re-reads all state.
  A callback never touches the player.
- The ready request is one-shot and is armed only while samples wait in the staging list, so a ready renderer cannot
  spin the control sequence. A generation change cancels all wake-ups.
- The control sequence need not be the main run loop. The player never creates or resizes a view. The UI hosts
  `DisplayLayer` on the main thread and sizes it. `SetBounds` validates its arguments and the host places the layer.

### Enqueue ahead

- The port enqueues until the media time queued ahead of the clock reaches `enqueue_ahead`, 500 ms by default and
  100 to 5000 ms. Samples that the renderer cannot take yet wait in a staging list, which counts towards the level,
  so a busy renderer withdraws grants instead of growing memory.
- A grant carries as many samples as the missing time needs, from the duration of the last sample or the stream's
  frame rate, at least one and at most 30 video or 48 audio samples. A stream gets a grant only while fewer samples
  are staged than one grant holds.
- While the clock runs, a tick every quarter of `enqueue_ahead`, at least 10 ms, refreshes the levels, so the next
  grant, a starvation and an end of stream are noticed without a platform event. A boundary observer at the last
  presentation time ends the stream at the exact time. The tick stops when the clock is held.
- `apple.video.enqueue_ahead_ms` of the issue is the platform-neutral key `playback.enqueue_ahead_ms` (decision 120),
  which reaches the port in `PlayerConfig::enqueue_ahead`. `apple.video.decoder_preference` is
  `decode.prefer_hardware`, which already reaches the port in `PlayerConfig::decoder`.

### Seeks, failures and the background

- A seek or flush advances the ticket, flushes both renderers and the feed, drops the staging lists and the grants,
  holds the clock at the target and resets the controller. Events of an earlier ticket are never delivered. Samples
  that end before the target are decoded for reference and never shown, and they are not counted as dropped frames.
  Audio that ends before the target is not enqueued.
- A renderer failure becomes one `PortError` per generation, then the clock is held: `DataLoss` is
  `kDecode`/`kRecreate`, `Unavailable` (media services reset, interrupted session) is `kPlatform`/`kTransient`, and
  anything else is `kOutput`/`kFatal`.
- A renderer that asks for a flush after the app returns from the background is not an error. The feed flushes it and
  re-feeds the samples since the last key frame without reloading the source. Only a group of pictures larger than the
  journal produces `DataLoss`.
- `GetSnapshot` reports enqueued samples as decoded, samples flagged `DoNotDisplay` as dropped and samples refused
  before the first key frame as corrupted. The counters reset with the generation.

### Output mode and capability

The port offers `kPunchOut` only. The display layer is a platform surface, `GetCurrentFrame` returns
`kInvalidArgument`, and Umbra commits `kPunchOut` for the load as ADR-0061 describes. Texture output would need decoded
frames, which this path does not produce. Fragments and encrypted samples are refused with `kUnimplemented`; FairPlay
arrives in M9.

### Software fallback

When the capability provider reports that the system has no decoder for a stream (AV1 without hardware today), the
port decodes that stream in a worker with the existing decoder chain and dav1d, wraps each decoded frame in an
IOSurface-backed `CVPixelBuffer` and a `CMSampleBuffer` with the presentation time of the sample, and appends it to
the track's staging list through a control task. Everything after the staging list is unchanged: the same renderer,
the same synchroniser, the same states. The recovery journal then holds compressed samples and the decoder runs again
from the last key frame after a flush. `decode.prefer_hardware` set to `never` selects this path for any codec the
decoder chain supports. The path is not part of this change.

## Consequences

**Positive**
- The states, grants and tickets follow the shared controller, so the port conformance kit applies to this player
  without special cases.
- No lock, no thread and no clock of the port's own. The platform callbacks cannot race the player.
- Every AVFoundation object stays behind an interface, so the player has 37 deterministic tests on a fake session and
  three that play the H.264 and HEVC clips to the end through the real renderers.

**Negative / costs**
- The player repeats the grant, ticket and error rules that the reference player and the MSE player already have. The
  conformance suites are the guard against drift.
- A grant arrives at most one tick late. With the defaults that is 125 ms against 500 ms of media ahead.
- `punch_out` only means the UI must host the layer; a build without a UI cannot show Apple video.

**Follow-ups**
- The Apple `Port` class: component factory answers, transport, stream providers, capability and caption providers,
  the control runner, one session per player, and `LUX_DEFAULT_APPLE_PORT` in the C API.
- Wiring the player into the port conformance kit on a simulator, with the video cases of #204.
- The software fallback above, with its capability answers.
- The display-criteria and audio-session hooks (#205, #206).
- The background and foreground UI test and the reference-device runs, which need devices (D-22).

## Pros and cons of the options

### Reference player with a passthrough decoder
- Good, because there is one player implementation.
- Bad, because its clock, queues and counters measure a pipeline that the platform owns, and the frame types cannot
  carry compressed samples.

### Port-owned player on the presentation controller
- Good, because the platform keeps the clock and the shared controller keeps the events.
- Bad, because the grant and ticket plumbing exists a third time.

### Port-owned player with its own state machine
- Good, because it needs no dependency on the reference player target.
- Bad, because the controller and its grammar tests would be duplicated.

## References

- [Apple: sample buffer render synchroniser](https://developer.apple.com/documentation/avfoundation/avsamplebufferrendersynchronizer)
- [Apple: AVSampleBufferVideoRenderer](https://developer.apple.com/documentation/avfoundation/avsamplebuffervideorenderer)
- [ADR-0016](0016-penumbra-port-contract.md), [ADR-0024](0024-media-clock-and-av-sync.md),
  [ADR-0045](0045-render-apple-playback-from-sample-buffers-with-an-avplayer-capability-in-m7.md),
  [ADR-0049](0049-report-port-readiness-and-starvation-and-keep-the-forward-buffer-in-umbra.md),
  [ADR-0057](0057-play-the-webcodecs-path-through-the-reference-player.md),
  [ADR-0061](0061-commit-one-output-mode-per-load-and-filter-every-rendition-against-it.md)
- [Presentation flow](../architecture/presentation-flow.md), [Apple sample buffers](../architecture/apple-sample-buffers.md)
