# 0057 — Play the WebCodecs path through the reference player, with browser-backed decoders and sinks

- **Status:** Accepted
- **Date:** 2026-12-08
- **Deciders:** @LuisAhumadaMartens
- **Definition issue:** #148

## Context

[ADR-0004](0004-web-output-hybrid-mse-webcodecs.md) chose two web output paths: Media Source Extensions by default and
WebCodecs with a canvas where MSE cannot play a stream. [ADR-0036](0036-web-output-selection-and-ffmpeg-wasm-addon.md)
set the selection rules and the layers that follow (own remux, then the `lux-ffmpeg` add-on). The MSE path is built
and plays on the demo. Nothing of the WebCodecs path exists: the web port answers every decoder and sink request with
"unimplemented", and `web/output_selection.mjs` holds a selection policy that nothing calls.

So today a stream that MSE cannot carry does not play in a browser at all. The fragment muxer cannot carry MP3, VP8,
Vorbis or Theora, so a VP8 WebM file, an Ogg Vorbis file or an MP3 file fails to load, although every current browser
decodes those codecs through WebCodecs. The add-on layers of ADR-0036 also need this path, because their decoded audio
and frames leave through the same canvas and audio sink.

Four questions decide how the path is built, and none of the earlier ADRs answers them:

1. **Where timing lives.** On this path Lux, not the browser, decides when each frame is shown and keeps audio and
   video together. The desktop port already does this through the reference player
   (`penumbra/reference_player`): a decoder chain with fallback, a media clock driven by the audio sink, frame
   selection with cadence and drop accounting, the presentation states of
   [ADR-0049](0049-report-port-readiness-and-starvation-and-keep-the-forward-buffer-in-umbra.md) and the evidence
   records of [ADR-0052](0052-record-what-a-player-presents-in-one-log-and-check-it-with-one-tool.md). A second
   implementation in JavaScript would have to reproduce all of it and be kept equal to it.
2. **Where frames live.** A WebCodecs `VideoFrame` is a JavaScript object that refers to decoder memory, often a GPU
   surface from a small hardware pool. Copying it into WebAssembly memory costs a read-back per frame. A decoder whose
   outputs stay open stops producing more.
3. **Who drives the display and the audio device.** The browser owns both loops: `requestAnimationFrame` for the
   display and the `AudioWorklet` render quantum for audio. Neither can call into the engine's control sequence on
   its own terms, and a worklet cannot call WebAssembly on the main thread at all.
4. **How the choice between the paths is made.** Capability answers are synchronous in the port contract, while
   `VideoDecoder.isConfigSupported` and `MediaCapabilities.decodingInfo` are asynchronous. The port sees one player
   configuration at a time, and ADR-0036 asks for a rule over the whole presentation.

## Decision drivers

- One timing implementation for every port that owns presentation, so A/V synchronisation, frame dropping and
  evidence are proved once.
- Frames stay in the browser. The number of open `VideoFrame` objects is bounded by a figure the port chooses.
- Every browser API sits behind a C++ interface that host tests can fake, as the MSE path does with
  `MediaSourceDriver`.
- The single-threaded build must work, with the engine on the main thread or in a worker
  ([ADR-0037](0037-wasm-threading-and-cross-origin-isolation.md)).
- No change to the port contract, so the path does not wait for, or collide with, contract 18 (#1030).

## Considered options

Structure:

1. **The reference player with browser-backed components.** The web port builds the reference player and supplies a
   WebCodecs decoder, a canvas video sink and a Web Audio sink through the existing `ComponentFactory`.
2. **A JavaScript player.** Umbra hands encoded samples to JavaScript, as it does on the MSE path, and a JavaScript
   module decodes, keeps the clock and presents.
3. **Decode in WebAssembly.** Copy every decoded frame into WebAssembly memory and present it from there.

Display drive:

1. **The port drives its own frame loop** from `requestAnimationFrame`, reading the media time from its player.
2. **The page drives it**, as the desktop window calls `PresentDesktopWindowFrame`, through a new C API export.

Audio transport into the worklet:

1. **Pull over a `MessagePort`:** the worklet asks for audio when its queue runs low, and the port answers with
   samples read from the reference player's audio ring.
2. **Push on a timer** from the main thread.
3. **A shared ring in a `SharedArrayBuffer`.**

Path choice:

1. **In the port, per player configuration,** with capability answers that report the path through the existing
   `DecodingCapability::preferred_output_mode`.
2. **In JavaScript before load,** with `web/output_selection.mjs` over the whole presentation.
3. **An asynchronous capability step in the port contract.**

## Decision

Chosen options: **the reference player with browser-backed components, a frame loop owned by the port, audio pulled
by the worklet over a `MessagePort`, and the path chosen in the port per player configuration.** The model, with its
states, invariants and tests, is in [the WebCodecs path](../architecture/web-webcodecs-path.md).

### Structure

The web port keeps one element and one player, and builds one of two players for it:

- **MSE:** `CreateMsePlayer`, unchanged.
- **WebCodecs:** `CreateReferencePlayer`, with the web port as its `ComponentFactory` and as its
  `ReferenceAudioConverterProvider`. The factory makes a `WebCodecsDecoder` for each audio and video stream, a
  `CanvasVideoSink` and a `WebAudioSink`.

Each component talks to the browser through one driver interface in
`penumbra/web/webcodecs/internal_include/penumbra/web/webcodecs/frame_output.h`: `CodecDriver` wraps a
`VideoDecoder` or `AudioDecoder`, `CanvasDriver` wraps the canvas and its frame loop, and `AudioOutputDriver` wraps
the `AudioContext` and its worklet. A `FrameOutput` is the per-element factory for them and the registry of open
frames. The Emscripten implementation calls JavaScript controllers in `web/`, and the host tests use fakes, as the MSE
path does.

### Frames stay in JavaScript

A decoded video frame reaches C++ as a `DecodedVideoFrame` with `PixelFormat::kOpaque` and no planes. Its storage is
a `VideoFrameHandle` that names the frame in the `FrameOutput` registry. The handle's destructor closes the frame. A
frame is therefore closed exactly once, when its last C++ reference goes, and the canvas draws it by name.

The reference player keeps copies of frames in more places than the frames it means to keep: a consumed slot of its
frame queue and the selection scratch list hold their frames until they are overwritten. That costs nothing on the
desktop, where a frame is CPU memory or a large surface pool, but it would hold dozens of `VideoFrame` objects open
and stall a hardware decoder. This ADR makes it a reference player invariant on every port: **a frame is released
when it leaves the queue**, and the open frames of a track never exceed the decoder's in-flight bound plus the
track's `max_units` plus two (the current frame and the frame on screen). The web port sets video `max_units` to 6
through a new `ReferencePlayerOptions`, and bounds its decoder at 4 chunks in flight.

### The frame loop belongs to the port

On the desktop the window's render loop asks the player for its time and calls the sink. In a browser the display
loop is `requestAnimationFrame`, which the page does not need to see. The canvas driver runs it while the player
exists and calls the sink with each tick. The web port answers the tick with the reference player's media time,
advanced by one measured frame interval at the current rate, because what is drawn in a callback appears at the next
composite. The sink takes the due frame from the queue and draws it. With no due frame nothing is drawn, and the
canvas keeps its last image.

When the page is hidden, the browser stops calling `requestAnimationFrame`. The reference player already expires late
frames when its sink stops polling (`FrameQueue::ExpireLate`), so a hidden player keeps its audio and its bound on
open frames, and shows the right frame when it becomes visible again.

### Audio is pulled by the worklet

The `AudioWorkletProcessor` keeps a queue of interleaved samples. When the queue falls below its low watermark it
posts a demand with the number of frames it holds, the context time and the output latency. The port answers on the
control sequence: it reads from the reference player's audio ring and writes the samples to the worklet. A demand is
a message, and browsers do not throttle messages as they throttle timers in background tabs, so a hidden tab keeps
playing.

The ring records when each read happened. The sink's output latency is the time the worklet needs to play what it
already held at that moment, plus the context's base and output latency. The media clock then follows the audio
actually heard, as it does on the desktop.

The `AudioContext` is created at the stream's sample rate, so the browser does not resample. It is resumed when the
port's rate first becomes positive, inside the call that carries the user's gesture, and is not suspended again: a
paused player reads silence. A context that cannot start is reported as `PermissionDenied` with a transient hint,
which Umbra turns into a rejected `play()` with `NotAllowedError`, as the MSE path does.

The `SharedArrayBuffer` ring is left to the threaded build (#143). It needs the engine inside the worklet or a
lock-free ring in shared memory, and it keeps the same `AudioOutputDriver` interface.

### Audio conversion without FFmpeg

The desktop converter uses libswresample, which the core WebAssembly bundle cannot contain (ADR-0014). On the web,
`AudioData.copyTo` converts every sample format to 32-bit float planes, so the web converter only interleaves, mixes
down to the output layout and applies rate, pitch and gain. The time stretching (WSOLA), linear resampling, gain ramp
and boundary smoothing of the desktop converter are Lux's own code. They move to a portable converter in
`penumbra/reference_player` that both ports use, and the desktop keeps libswresample only for format and sample-rate
conversion.

### The path is chosen in the port

`penumbra::web::SelectOutputPath` decides, for the audio and video streams of one `PlayerConfig`, which player
`CreatePlayer` builds. It applies the hard rules of ADR-0036 first and then the preference:

| Condition | Path |
|-----------|------|
| A stream is encrypted, a video stream is HDR, or the device has only `ManagedMediaSource` | MSE, or no path when MSE cannot play every stream |
| `engine.output_path` is `auto` or `mse` | MSE when it plays every stream, otherwise WebCodecs when it plays every stream |
| `engine.output_path` is `webcodecs` | WebCodecs when it plays every stream, otherwise MSE when it plays every stream |
| Neither path plays every stream | No path: the load fails with `MEDIA_ERR_SRC_NOT_SUPPORTED` |

Audio and video always take the same path, as ADR-0036 requires. A preference that cannot be met is reported as a
warning with the choice.

`QueryDecoding` answers for the path that would play the stream on its own: MSE when MSE supports it, otherwise
WebCodecs. `DecodingCapability::preferred_output_mode` tells them apart: `kPunchOut` is the element, `kTexture` the
canvas. A switching set whose answers mix the two modes keeps only its `kPunchOut` renditions. That is ADR-0036's
"MSE unless it can play nothing" expressed in the contract's own terms, and it holds on any port that can present a
stream in two ways. A rendition the chosen path cannot play is excluded by ABR, never handed to a player that would
have to change path.

WebCodecs answers must be synchronous. The `FrameOutput` answers from the WebCodecs codec registry (a codec string
the browser's `VideoDecoder` or `AudioDecoder` names) and from the probe cache of `CapabilitySession`, which #151
fills in the background. The decoder confirms with `isConfigSupported` before it configures. A configuration the
browser then refuses is a decoder failure before the first output, which the decoder chain turns into its next
candidate or, with none left, a capability error.

### Decoder candidates

The web port offers one candidate per stream type, `webcodecs`, whose `hardwareAcceleration` follows
`decode.prefer_hardware`: `auto` gives no preference, `always` gives two candidates (prefer hardware, then prefer
software) and `never` gives one that prefers software. The `lux-ffmpeg` add-on of ADR-0036 becomes a further
candidate after these, so the decoder chain's fallback is also the add-on's entry point.

### Threads

All driver calls and all driver callbacks happen on the control sequence. In the single-threaded build that is the
thread that runs the engine, and a browser callback (a decoder output, an animation frame, a worklet demand) enters
the engine as its own task, never inside a call the engine made. A controller that would answer during a call defers
the answer to a microtask. When the engine moves into a worker (ADR-0037), the decoders and an `OffscreenCanvas` move
with it, and the worklet's `MessagePort` is transferred to the worker, so the drivers keep their shape.

## Consequences

**Positive**
- VP8, Vorbis, MP3 and Theora streams, and any stream whose codec the browser decodes but MSE rejects, play in the
  browser without new decoders in the bundle.
- The web path inherits the desktop's synchronisation, frame dropping, decoder fallback, presentation states and
  evidence records. Fixes to the reference player reach both ports.
- The add-on of ADR-0036 has a place to plug in: a decoder candidate, with the same sinks.
- No port contract change. `kApiVersion` stays where #1030 puts it.

**Negative / costs**
- The path loses what the element gives: native Picture-in-Picture (Document PiP only), AirPlay, EME and the IMA SDK,
  as ADR-0036 already accepted.
- Canvas presentation follows page pacing, so a busy main thread drops frames that the compositor would have shown.
  The evidence checker measures it; moving the engine to a worker is the remedy.
- Muted autoplay does not work on this path until the audio sink can run without a started `AudioContext`: a muted
  `play()` without a user gesture is rejected. A follow-up issue covers it.
- The reference player's frame release invariant changes code that the desktop relies on, and needs the frame-count
  tests to prove it on both ports.

**Follow-ups**
- Issues for each component, listed in the architecture document and attached to #148 and #149.
- #151 keeps the probe cache in `web/output_selection.mjs` and feeds the `FrameOutput` answers. Its presentation-level
  selection is replaced by `SelectOutputPath` and the switching-set rule above.
- #173 (M5) adds an active ad provider to the hard rules.

## Pros and cons of the options

### The reference player with browser-backed components
- Good, because timing, fallback, presentation states and evidence exist once.
- Good, because each browser API is behind a small interface with a fake.
- Bad, because every decoded frame and every audio demand crosses the WebAssembly boundary.

### A JavaScript player
- Good, because frames never cross the boundary.
- Bad, because the clock, frame selection, drop accounting, decoder fallback and presentation states would be written
  and tested twice, and drift apart.

### Decode in WebAssembly
- Good, because frames would be ordinary memory.
- Bad, because the read-back of every frame costs more than the decode on weak devices, and loses the GPU surface.

### The port drives its frame loop
- Good, because no new C API export, and the loop stops with the player.
- Bad, because the page cannot draw its own overlay in the same callback (it does not need to: the UI is DOM).

### The page drives the frame loop
- Good, because it mirrors the desktop.
- Bad, because every embedder would have to run it, and the C API would grow a call that only one port uses.

### Pull over a `MessagePort`
- Good, because it works without cross-origin isolation and is not throttled in background tabs.
- Bad, because the latency includes a message round trip, so the worklet holds more audio than a shared ring would.

### Push on a timer
- Good, because it is simple.
- Bad, because timers are throttled in background tabs, which starves the worklet.

### A shared ring
- Good, because it has the lowest latency.
- Bad, because it needs cross-origin isolation, which the demo host and pages with ads do not have.

### Choice in the port
- Good, because the port sees the exact configurations it must play, and no contract changes.
- Bad, because the presentation-level rule depends on ABR honouring the output mode of each answer.

### Choice in JavaScript before load
- Good, because the browser probes are asynchronous there.
- Bad, because JavaScript does not know the streams until Umbra has parsed them, and the choice would have to be
  carried back into the port.

### An asynchronous capability step
- Good, because every answer would come from a real probe.
- Bad, because it changes the port contract and every caller of `QueryDecoding`, for a gap that the decoder's own
  probe closes.

## References

- [WebCodecs](https://www.w3.org/TR/webcodecs/), [Web Audio](https://www.w3.org/TR/webaudio/),
  [WebGL 2.0](https://registry.khronos.org/webgl/specs/latest/2.0/)
- [ADR-0004](0004-web-output-hybrid-mse-webcodecs.md), [ADR-0014](0014-dependency-and-licensing-policy.md),
  [ADR-0029](0029-decoder-selection-and-fallback.md), [ADR-0036](0036-web-output-selection-and-ffmpeg-wasm-addon.md),
  [ADR-0037](0037-wasm-threading-and-cross-origin-isolation.md),
  [ADR-0049](0049-report-port-readiness-and-starvation-and-keep-the-forward-buffer-in-umbra.md),
  [ADR-0052](0052-record-what-a-player-presents-in-one-log-and-check-it-with-one-tool.md)
- [The WebCodecs path](../architecture/web-webcodecs-path.md), [web port](../architecture/web-port.md),
  [presentation flow](../architecture/presentation-flow.md), [audio conversion](../architecture/audio-conversion.md)
