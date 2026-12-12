# The WebCodecs path

[ADR-0057](../adr/0057-play-the-webcodecs-path-through-the-reference-player.md) decides how the web port plays a stream
that Media Source Extensions cannot carry: the reference player runs in WebAssembly, the browser decodes through
WebCodecs, a canvas shows the frames and an `AudioWorklet` plays the audio. This page is the model: the pieces, who
owns what, the state of each piece, the protocols across the WebAssembly boundary and the invariants that tests hold
them to. Lux code has no comments, so the rules live here.

## Pieces

```text
                    ┌──────────── penumbra::web::WebPort ────────────┐
Umbra ──CreatePlayer▶│ SelectOutputPath ─┬─ MSE: CreateMsePlayer       │
                    │                   └─ WebCodecs: CreateReferencePlayer
                    └──────────────────────────┬─────────────────────┘
                                               │ ComponentFactory, ReferenceAudioConverterProvider
          ┌────────────────────────────────────┼─────────────────────────────────────┐
          ▼                                    ▼                                     ▼
   DecoderChain ─▶ WebCodecsDecoder      FrameQueue ─▶ CanvasVideoSink         AudioRing ─▶ WebAudioSink
                      │ CodecDriver                       │ CanvasDriver                     │ AudioOutputDriver
──────────────────────┼───────────────── WebAssembly boundary ──┼──────────────────────────────────┼──────────────
                      ▼                                         ▼                                  ▼
            VideoDecoder / AudioDecoder              <canvas>, WebGL2, rAF            AudioContext, AudioWorklet
                      └──────── frames by name in the FrameOutput registry ┘
```

| Piece | Where | Responsibility |
|-------|-------|----------------|
| `SelectOutputPath` | `penumbra/web/webcodecs/output_path.cc` | Chooses MSE or WebCodecs for one player configuration. Pure, so it is tested on the host. |
| `FrameOutput` | `penumbra/web/webcodecs/internal_include/penumbra/web/webcodecs/frame_output.h` | The per-element factory for the drivers below, the synchronous codec answers and the registry of open frames. |
| `CodecDriver` | same header | One `VideoDecoder` or `AudioDecoder`. |
| `CanvasDriver` | same header | The canvas, its WebGL2 (or 2D) context, and the frame loop. |
| `AudioOutputDriver` | same header | One `AudioContext` with the Lux worklet processor. |
| `WebCodecsDecoder` | `penumbra/web/webcodecs/webcodecs_decoder.cc` | The `penumbra::Decoder` over a `CodecDriver`, made by `CreateWebCodecsDecoder`, with the candidates from `GetWebCodecsCandidates`. |
| `WebCodecsCodecString`, `MakeCodecConfiguration` | `penumbra/web/webcodecs/codec_configuration.cc` | Derive the WebCodecs codec string and any required `description` from the stream and its codec record. |
| `CanvasVideoSink` | `penumbra/web/webcodecs/` | The `penumbra::VideoSink` over a `CanvasDriver`. |
| `WebAudioSink` | `penumbra/web/webcodecs/` | The `penumbra::AudioSink` over an `AudioOutputDriver`. |
| `VideoFrameHandle` | `frame_output.h` | The storage of a `kOpaque` frame. Closes the frame when the last reference goes. |
| Portable audio converter | `penumbra/reference_player/` | Interleave, mix down, time stretch, resample for rate and apply gain, without FFmpeg. |
| JavaScript controllers | `web/webcodecs_decoder.mjs`, `web/canvas_presenter.mjs`, `web/audio_output.mjs`, `web/audio_output.worklet.mjs` | The browser side of each driver, tested in Node with fakes. |

## Choosing the path

`CreatePlayer` describes each audio and video stream of the configuration as a `StreamPathSupport`: its type, whether
it is encrypted, whether it is HDR (transfer 16 or 18, or a Dolby Vision configuration), and whether MSE and WebCodecs
can play it. `SelectOutputPath` returns the path, the reason and whether the preference was unavailable:

| Reason | When |
|--------|------|
| `kEncrypted` | A stream is encrypted. Only MSE (with EME) can play it. |
| `kHighDynamicRange` | A video stream is HDR. A canvas cannot match the element's tone mapping. |
| `kDeviceRequiresMse` | The page has `ManagedMediaSource` and no `MediaSource` (iPhone). |
| `kPreferred` | The preferred path plays every stream. |
| `kOnlyPathThatPlays` | The preferred path does not play every stream, and the other one does. The preference is reported unavailable when it was explicit. |

A hard rule (the first three) admits only MSE: if MSE cannot play every stream, there is no path. With no path, the
result is `kUnimplemented` naming the first stream that no path plays, and the load fails with
`MEDIA_ERR_SRC_NOT_SUPPORTED`. Text streams take no part. `auto` prefers MSE.

`QueryDecoding` answers for one stream: supported through MSE with `kPunchOut` when MSE supports it, otherwise
supported through WebCodecs with `kTexture` when the `FrameOutput` says so, otherwise unsupported. When the answers for
the renditions of one switching set mix `kPunchOut` and `kTexture`, the rendition filter keeps the `kPunchOut` ones.
`CanChangeType` answers for the path of the current player: the MSE rules for MSE, and WebCodecs support of the new
codec for WebCodecs.

## Frames

### Lifetime

```text
VideoDecoder output ──▶ registry.add(frame) = id ──▶ DecodedVideoFrame{kOpaque, storage = VideoFrameHandle(id)}
   ──▶ staged ──▶ FrameQueue ──▶ taken by the sink ──▶ drawn ──▶ last reference gone ──▶ registry.close(id)
```

- A frame is named by an identifier that is unique within its `FrameOutput`. The registry holds the `VideoFrame`.
- `VideoFrameHandle` holds a shared reference to the `FrameOutput`, so the registry outlives every frame it named,
  including frames that outlive the decoder after a fallback or a seek.
- Destroying the last `VideoFrameHandle` closes the frame. Nothing else closes a frame that C++ has seen.
- The JavaScript controller closes, itself, every output it does not hand to C++: outputs of an old configuration,
  outputs after `reset()` and outputs that arrive after the driver was closed.
- The sink keeps the frame on screen until the next one is drawn, so a lost WebGL context can be restored with it.

### The bound on open frames

For one video track, the open frames never exceed:

```text
decoder in flight (4) + staged and queued (max_units, 6 on the web) + current frame (1) + frame on screen (1) = 12
```

That holds only if the reference player releases a frame the moment it leaves its queue. Today a consumed slot of
`FrameQueue` and the scratch list that `TakeDueFrame` selects from keep their copies until they are overwritten. The
reference player follow-up makes release on consumption an invariant for every port and lets a port set its stream
flow limits through `ReferencePlayerOptions`. `FrameOutput::OpenFrames` reports the count, and a browser test reads
it after every phase of a play-seek-play run.

### Timestamps

A chunk carries the sample's presentation time and duration in whole microseconds. For video, the decoder
keeps a map from that timestamp to the sample timing so it can associate frames returned in presentation order
with the samples submitted in decode order. A frame with no matching entry keeps its browser timestamp.

Chromium derives audio timestamps from the first chunk's time and the number of frames it has decoded, so they drift
from the demuxer's millisecond-rounded packet times and do not reproduce a gap in the packet timeline. In Chromium 159,
the last packet of a 48 kHz Opus WebM came back at 113000 µs after submission at 114000 µs, and when the demuxer left a
50 ms gap before the fourth packet the outputs after it continued from the previous output without the gap.

The decoder queues the audio packet timings in decode order and gives each output to one packet:

1. It looks for the queued packet closest to the output's time shifted by the offset of the previous match (the
   difference between the browser's time and the packet's time), within half the longer duration of the two. The first
   output after a start, seek or replacement uses no offset.
2. Failing that, an output that starts where the previous output ended (within the same half duration) is the next
   output of the browser's own timeline. It belongs to the first queued packet, which is how a gap in the packet
   timeline is preserved.
3. An output that fits neither keeps the browser's time and all of its samples, and the queue is left alone.

An output that matches a packet drops every earlier queue entry, because those packets produced no output. The packet's
presentation time, duration and trim are applied to the output, and the offset follows the latest match so a drift of
one millisecond does not accumulate. A seek or codec replacement clears the queue, the offset and the expected next
output time. This association assumes at most one output per input chunk, and it cannot tell a skipped packet from
a gap when both occur between two outputs.

## The decoder

### States of a `CodecDriver`

| State | Entered by | Leaves on |
|-------|-----------|-----------|
| unconfigured | creation, `Reset` | `Configure` |
| probing | `Configure` | the `isConfigSupported` answer: configured, or a `kNotSupported` fault |
| configured | a supported probe | `Flush` (flushing), `Reset`, a fault, `Close` |
| flushing | `Flush` | `OnFlushed` (configured), `Reset`, a fault |
| failed | a fault | `Reset`, `Close` |
| closed | `Close` | none |

`Configure` returns a configuration number. Every callback carries the number it belongs to, and the controller
drops (and closes) outputs whose number is not current. `Decode` is accepted in probing and configured states; the
controller holds chunks while it probes. A key frame must follow `Configure` and `Reset`, as WebCodecs requires.

### `WebCodecsDecoder` over the driver

| `penumbra::Decoder` call | Driver call | Event back to the reference player |
|--------------------------|-------------|-----------------------------------|
| creation | `Configure` with the codec string, `description` from the stream's codec configuration and `hardwareAcceleration` from the candidate | `NeedsData` once the probe succeeds |
| `WriteSamples` | `Decode` for each sample | none |
| driver `OnDequeue` | none | `NeedsData` for `4 − decodeQueueSize` samples, when positive and no grant is outstanding |
| driver output | none | `DecodedVideoFrame` or `DecodedAudioBuffer` |
| `EndOfStream` | `Flush` once the current configuration is ready | `StateChanged{kEndOfStream, track}` after `OnFlushed` |
| `Flush` (a seek) | `Reset`, then `Configure` with the same configuration | `NeedsData` once configured |
| `Stop` | `Close` | none |
| driver fault `kDecode` on a sample | `Reset`, then `Configure` | `PortError{kDataLoss, kDecode, kTransient}` and decoding resumes from the next key frame |
| driver fault before the first output | none | `PortError{kDecode, kRecreate}`; the decoder chain moves to its next candidate |
| driver fault `kNotSupported` | none | `PortError{kCapability, kFatal}` once no candidate is left |
| driver fault `kReclaimed` (the browser reclaimed an idle codec, as Chromium does in background tabs) or `kInternal` | none | `PortError{kDecode, kRecreate}`; the chain recreates the candidate and replays its retained samples from the last key frame |

Audio outputs are copied out of `AudioData` as 32-bit float planes into module memory by the controller and closed at
once. The decoder applies the demuxer's packet trim to every plane, advances the presentation time by the leading
frames removed and hands the remaining frames on as `DecodedAudioBuffer` with `SampleFormat::kF32Planar`.
The decoder clears Opus header pre-skip in the browser configuration because the demuxer supplies trim on the media
timeline. This keeps a browser reset or reconfiguration from applying the startup trim again midstream.

A write that changes the stream configuration returns `kUnimplemented`. The reference player's decoder chain recreates
the decoder and replays the sample when the change leads the write and the decoder has already produced output.
Before the first output, the chain handles it as a write error. WebCodecs port wiring is in [#1073][web-port-wiring].

[web-port-wiring]: https://github.com/LuisAhumadaMartens/lux/issues/1073

The candidate list follows `decode.prefer_hardware` as ADR-0057 sets out. Candidates are named `webcodecs`,
`webcodecs-hardware` and `webcodecs-software`, of kind `kPlatformSoftware`, `kHardware` and `kPlatformSoftware`,
with GPU-surface output for video.

## The browser side of the decoder

`web/webcodecs_decoder.mjs` holds every piece of the `FrameOutput` and `CodecDriver` interfaces that runs in the
browser. `penumbra/web/emscripten_frame_output.cc` (`ClaimEmscriptenFrameOutput`) is the C++ half. The module offers
the registry as `Module.LuxFrameOutputs` when the page attaches an element, next to `Module.LuxMediaOutputs`,
and the port claims it while it is built. A browser without `VideoDecoder` and `AudioDecoder` offers nothing, the
claim returns no `FrameOutput` and the port can play only through MSE.

| Piece | Responsibility |
|-------|----------------|
| `FrameRegistry` | The open `VideoFrame` objects by identifier. Identifiers are unsigned 32-bit numbers, never zero, never in use by an open frame, and wrap. `close` removes the entry first and then closes the frame, so a frame whose `close` throws is still gone. |
| `CodecSupportRegistry` | The synchronous answer to `SupportsCodec`. It answers from the results of earlier `isConfigSupported` probes (its own, and those of the `CapabilitySession`, which records the answer for each codec string it probes), `kUnknown` when no probe ran, and `kUnsupported` when the browser has no decoder of that kind. A codec that probed as supported once stays supported, because a probe at one size says nothing against a smaller one. |
| `CodecController` | One `VideoDecoder` or `AudioDecoder`, with the state machine of [The decoder](#the-decoder). |
| `createFrameOutputs` | The per-module registry that connects controllers to the exported callback. |

### Controller rules

- `configure` returns the new configuration number, or zero when the configuration is unusable (no codec, an unknown
  hardware preference, no sample rate or channel count for audio). Every configuration number is higher than the last
  one the controller issued.
- The probe is `isConfigSupported` of the decoder class. The decoder is constructed only after a supported answer, and it
  is configured with the configuration the browser returned.
- `decode` while the probe runs holds the chunk. After the answer the held chunks are submitted in order. A flush that
  was requested during the probe starts once the held chunks have been submitted.
- `reset`, `close`, a fault and a new `configure` each discard the decoder, the held chunks and a flush in progress, and
  advance the configuration number. A promise or callback that belongs to an older number does nothing, and an output
  of an older number is closed by the controller.
- Every callback into the module (`configured`, a video frame, audio data, `dequeue`, `flushed`, a fault) is delivered
  from a microtask and only if its configuration number is still current and the controller is open. A video frame
  that cannot be delivered is closed by its identifier. A call from the module never produces a callback before it
  returns. The fault callback identifies the failed configuration, and a subsequent reset or configure discards
  the pending fault notification.
- A fault closes the decoder, and the controller then refuses chunks until `reset`. A fault of a number that is no
  longer current is dropped.
- The fault mapping is `NotSupportedError` to `kNotSupported`, `EncodingError` to `kDecode`, `QuotaExceededError` to
  `kReclaimed` and any other error to `kInternal`. A probe that rejects with `TypeError` is `kNotSupported`.
- `decode` returns a status the C++ side maps to `absl::Status`: `DataError` and `TypeError` (a rejected chunk) are
  invalid arguments, `InvalidStateError` is a failed precondition, and anything else is internal.
- Audio is copied out plane by plane with `copyTo(..., { format: "f32-planar" })` into memory taken from the module's
  `malloc`, and the `AudioData` is closed at once. The memory belongs to the controller until the module callback
  returns, and the controller frees it afterwards or when it discards the delivery. The C++ side must copy what it keeps.

### The boundary

To keep the loader small, the C++ side calls JavaScript through one trampoline with an operation number and four
unsigned arguments (`FrameOutputOperation` covers frame registry, codec and canvas operations), and two typed calls for the operations
that carry more data: configuring a codec (the codec string, the description bytes and the dimensions are read from
module memory) and decoding a chunk. A `Codec` registers a numeric controller identifier and keeps the frame output
alive until it closes. Callbacks come back through
one export, `lux_web_codec_event(core, event, configuration, a … h, payload)`, where the event is configured, video
frame, audio data, dequeue, flushed or fault. The `a … h` arguments carry the event's numbers and `payload` points to
audio samples or a fault message. Closing the driver revokes the
identifier before destroying the controller. The export ignores unknown identifiers.

An offered canvas belongs to the next frame output that the port claims. The canvas driver uses that output's frame
registry and calls back through `lux_web_canvas_event(core, event, timestamp_ms, interval_ms)` for animation ticks and
context restoration. Destroying the driver revokes its identifier and stops the presenter.

`penumbra_web_port` carries the claimed `FrameOutput` in `WebPortOptions::frame_output`. The port holds it for the
WebCodecs path and does not use it yet.

## The frame loop

The `CanvasDriver` calls `OnTick` for every animation frame while it is started, with the callback's timestamp and
the median of the last eight intervals. The port answers each tick on the control sequence:

1. Read the reference player's snapshot: its media time `t` and rate `r`.
2. Ask the sink to run a frame at `t + interval × r`.
3. The sink takes the due frame from the queue. With one, it asks the driver to draw it scaled to fit the canvas,
   honouring the stream's sample aspect ratio. With none, it draws nothing.

### `CanvasVideoSink` and `WebCodecsFrameLoop`

`CanvasVideoSink` is the `penumbra::VideoSink` over a `CanvasDriver`. `Start` hands the driver a `WebCodecsFrameLoop`,
so the driver ticks only while the sink is started. After a successful start, `Stop` (or destroying the sink) detaches
the loop, clears the canvas when a frame is held and stops the driver. A sink starts once. Everything runs on the
control sequence.

| Rule | Behaviour |
|------|-----------|
| Target time | The loop reads (media time, rate) from the supplied clock and runs the sink at `t + interval × rate`. A rate at or below zero, or an interval that is zero or not finite, adds nothing. The lead is capped at 250 ms, so a throttled tab cannot pull frames far ahead. A tick without a clock reading or with an unknown media time does nothing. |
| One frame per tick | `RunFrame` calls `TakeDueFrame` once. With no due frame it draws nothing and the frame on screen stays. |
| Draw request | The frame's identifier from its `VideoFrameHandle`, and a display size whose width is the frame width times the sample aspect ratio (set with `SetVideoInfo`) and whose height is the frame height. An unusable ratio leaves the frame size. |
| Refusal | A frame without opaque storage, or a draw that fails, calls `OnFrameRefused` and counts as a dropped frame. The sink keeps drawing on later ticks. Opaque storage on this output path holds a `VideoFrameHandle` from the WebCodecs decoder. |
| Frame on screen | The sink holds the newest frame it was given to draw, whether or not the draw succeeded, so one frame is open beyond the queue. A frame that cannot be named does not replace it. |
| Context restored | The loop passes `OnContextRestored` to the sink, which draws the frame on screen again. A failed redraw is not a dropped frame, because the viewer was never owed a new frame. |
| Quality | `PlaybackQuality` reports presented frames (successful draws) and dropped frames (refusals). |

| Canvas event | Effect |
|--------------|--------|
| page hidden | no ticks; the reference player expires late frames itself, and audio continues |
| `webglcontextlost` | ticks continue; draws fail softly and count as refused frames |
| `webglcontextrestored` | the driver rebuilds its resources and redraws the frame on screen |
| WebGL2 unavailable | a 2D context draws the same frames |
| size or device pixel ratio change | the backing store follows the element's box in device pixels before the next draw |

`CanvasPresenter` looks up each frame in the session registry and draws it into a centred rectangle based on the
requested display size. WebGL2 uploads the frame to a single reusable texture. If WebGL2 is unavailable, the 2D
context draws the same rectangle. Both fill the surrounding area with black. The presenter borrows frames from the
registry for each draw, and the sink retains the frame needed for redraw after context restoration.

The canvas sits in the same box as the `<video>` element of `<lux-player>`. The element shows the canvas and hides the
video while a WebCodecs player exists, so fullscreen and the caption layer, which work on the element's box, need no
change.

## Audio

### The demand protocol

```text
worklet                                   main thread (control sequence)
queue < low watermark ──demand{frames wanted, frames queued, context time, latencies}──▶
                                          WebAudioSink reads the AudioRing (records the read time)
              ◀──samples{interleaved f32, transferred}──                     AudioOutputDriver.Write
```

- The worklet keeps at most one demand outstanding. Its low watermark is 100 ms and it asks for enough to reach
  200 ms. Both are constants of the worklet until measurement on devices (#143) says otherwise.
- The sink can return fewer frames than requested. If the sink writes nothing, the driver posts an empty reply so the
  worklet can ask again on the next render quantum. The worklet plays silence for missing frames and reports the
  total underrun frames for the current epoch with each demand. The reference player observes short ring reads.
- `Discard` (a seek or flush) empties the worklet's queue and starts a new demand epoch. Samples written for an old
  epoch are dropped by the worklet.
- While paused, the worklet sends no new demands and fills its output with silence. It keeps queued samples and plays
  them in order on resume. The main thread acknowledges an outstanding demand with an empty reply while paused.
- The driver tracks queued PCM from demand reports and writes. At end of stream, the reference player waits for the
  worklet to report an empty queue before emitting the end event.
- The worklet timestamps each demand at the end of the render quantum, when its reported queue depth applies.
  The driver copies samples out of module memory before transferring the backing buffer to the worklet.

### Latency and the clock

For each read the sink computes the output latency of the samples it just read:

```text
queued_now   = demand.frames_queued − (context_time_now − demand.context_time) × sample_rate
latency      = max(queued_now, 0) / sample_rate + base_latency + output_latency
```

`output_latency` is the context's `outputLatency` where the browser reports it, and zero otherwise. The reference
player feeds the latency to its clock with the read time the ring recorded, as on the desktop, and slews changes
larger than its threshold.

The sink reads whole frames of interleaved 32-bit float audio. Each demand can read at most one second of
audio and transfer at most 1 MiB. It samples the context time just before the read. A successful write records
the latency for that read. An empty ring or a demand for zero frames leaves the previous latency in place,
because the reference player still has the previous read time. Latency is unknown before the first write,
after a flush or stop, or when the timing cannot be represented.

On a flush the sink calls `Discard` and remembers the new epoch. An outstanding demand from an earlier epoch
is dropped before it can read the ring. A failed write reports an output error with the recreate recovery hint.
Stopping the sink detaches the demand handler before closing the driver and releasing the source.

### States of an `AudioOutputDriver`

| State | Meaning | Reached by |
|-------|---------|------------|
| closed | No context | creation, `Close` |
| suspended | The context exists and does not run | `Open` |
| running | The context runs and the worklet can play when resumed | `Resume` that the browser allows |
| not allowed | The browser refused to start the context | `Resume` without user activation |

`Resume` is called when the port's rate first becomes positive, inside the call that carries the user's gesture.
`navigator.userActivation.hasBeenActive` decides synchronously where it exists; elsewhere the state follows the
`resume()` promise. Not allowed reaches Umbra as `PortError{PermissionDenied, kPlatform, kTransient}`, and the next
`Resume` tries again. The context stays running when the player pauses. The port sends pause and resume messages to
the worklet on playback rate changes.
The browser starts the context during the resume call and reports it as running once the worklet node connects.
If worklet setup fails, the driver reports an output error that requires recreating the output. The demo packages
the worklet at the module-relative URL used by the controller.

## Threads and re-entry

- Every driver call and every sink callback runs on the control sequence. In the single-threaded build that is the
  engine's thread.
- A controller never calls back into the module during a call the module made. It defers to a microtask.
- Each driver holds its C++ sink through a registration that `Close` and the driver's destructor revoke, as the MSE
  controllers do with their core pointer. A callback after revocation is dropped.

## Invariants and their tests

| Invariant | Test |
|-----------|------|
| `SelectOutputPath` applies the hard rules before the preference and never mixes paths | `OutputPathTest` (this design) |
| A frame is closed exactly once, by its last reference | `WebCodecsDecoderTest` with the fake `FrameOutput`; `web/webcodecs_decoder.test.mjs` |
| Open frames of a track stay within the bound | `ReferencePlayerTest` with a counting fake decoder; the browser frame-count test |
| Outputs of an old configuration never reach C++ | `web/webcodecs_decoder.test.mjs` |
| A seek discards every queued chunk and output, and the next output follows a key frame | `WebCodecsDecoderTest` |
| The clock follows the audio heard, within the D-02 threshold | the evidence play-through test on the WebCodecs path |
| A tick draws at most one frame and never a frame that is not due | `CanvasVideoSinkTest` |
| A context loss and restore resumes drawing without a reload | `web/canvas_presenter.test.mjs`; the browser context-loss test |
| A play without user activation is rejected with `NotAllowedError` and a later one with activation plays | `WebAudioSinkTest`; `web/audio_output.test.mjs` |
| Audio and video take the same path | `OutputPathTest`; `WebPortTest` |

## Not on this path

- Encrypted media, HDR, native Picture-in-Picture, AirPlay and the IMA SDK, as ADR-0036 says.
- Muted autoplay without a user gesture, until the audio sink can run its clock without a started context.
- The `SharedArrayBuffer` audio ring and the engine in a worker (#143).

## Work items

| Issue | Piece | Depends on |
|-------|-------|------------|
| #1065 | Reference player releases frames on leaving the queue; `ReferencePlayerOptions` | nothing |
| #1066 | Portable audio converter | nothing |
| #1067 | `WebCodecsDecoder` and the web decoder candidates | this design |
| #1068 | JavaScript codec controllers, frame registry and Emscripten bridge | this design |
| #1069 | `CanvasVideoSink` and the frame loop | this design |
| #1070 | `WebAudioSink` | this design |
| #1071 | `AudioContext` output and the pulling worklet | this design |
| #1072 | Canvas presenter (WebGL2, 2D fallback, context loss) | #1068 |
| #1073 | Web port wiring and the `<lux-player>` canvas | #1065, #1066, #1067, #1069, #1070 |
| #1074 | Browser tests and a demo preset | #1073, #1068, #1072, #1071 |
| #1075 | One output mode per switching set in the rendition filter | #1013 |
| #1076 | Muted autoplay | #1070, #1073 |
