# Web port

The web port is the Penumbra port of the browser build. It plays through Media Source Extensions: Umbra demuxes in
WebAssembly, the [MSE player](web-mse-player.md) remuxes the samples to fragmented MP4, and the page's `<video>`
element decodes and presents them. The port declares punch-out video and has no decoders and no audio or video sinks.

A stream that MSE cannot play is to take the [WebCodecs path](web-webcodecs-path.md) instead
([ADR-0057](../adr/0057-play-the-webcodecs-path-through-the-reference-player.md)): the port builds the reference player
with WebCodecs decoders, a canvas sink and an `AudioWorklet` sink, and `SelectOutputPath`
(`penumbra/web/webcodecs/output_path.cc`) chooses between the two players for each configuration. Until that path is
wired into `CreatePlayer`, everything below describes the only player the port builds.

## Layout

| Piece | Where | Responsibility |
|-------|-------|----------------|
| `CreateWebPort` | `penumbra/web/port/web_port.cc` | The `Port` implementation. It runs on the host, so GoogleTest drives it with a fake `MediaOutput`. |
| `HttpByteStreamProvider` | `penumbra/web/port/http_byte_stream_provider.cc` | Opens `http` and `https` byte streams over the `HttpTransport`, with range requests and `Content-Range` validation. |
| `FetchHttpTransport` | `penumbra/web/fetch_http_transport.cc` | The `HttpTransport` over `fetch`. |
| `ClaimEmscriptenMediaOutput` | `penumbra/web/emscripten_media_output.cc` | The `MediaOutput` and `MediaSourceDriver` that call into JavaScript. |
| `ClaimEmscriptenFrameOutput` | `penumbra/web/emscripten_frame_output.cc` | The `FrameOutput` and `CodecDriver` that call into the WebCodecs controllers. See [the WebCodecs path](web-webcodecs-path.md#the-browser-side-of-the-decoder). |
| `CreateDefaultPort` | `penumbra/web/default_port.cc` | Builds the port for `umbra::player::Player::Create` in the WebAssembly build. |
| `MediaSourceController` | `web/media_source_driver.mjs` | Owns the `MediaSource`, the source buffers, and the element for one player. |
| `createMediaOutputs` | `web/media_output.mjs` | The per-module registry that connects the controllers to the exported C callbacks. |
| `createFrameOutputs` | `web/webcodecs_decoder.mjs` | The per-module registry of WebCodecs controllers and open frames. |

## Attaching a media element

```js
const player = LuxPlayer.create(module, { video: document.querySelector("video") });
player.src = "https://cdn.example/clip.mp4";
player.load();
```

`LuxPlayer.create` offers the element to the module just before it creates the engine player, and the port claims it
while it is built. A module can serve several players, each with its own element. Without `video`, the port reports
that nothing is decodable, the engine reports the usual decoder error on load and every other property works as
before. The `<lux-player>` element exposes its own `videoElement`, which is the element to pass here.

`player.setSetting` forwards `engine.mse.managed_media_source` and `engine.mse.airplay_alternate_source.enabled` to
the output. Both take effect on the next load, as the schema says.

## Capabilities

`QueryDecoding` builds the MIME type that the fragmented MP4 muxer would use (`video/mp4` or `audio/mp4` with the
codec string) and asks `MediaSource.isTypeSupported`, or `ManagedMediaSource.isTypeSupported` when the preference or
the browser requires it. A codec the muxer cannot carry (MP3, VP8, Vorbis and Theora), a key system, an encryption
scheme or a text stream is unsupported. `CanChangeType` is true for an identical type, and otherwise needs
`SourceBuffer.prototype.changeType` and support for the new type.

Umbra's sources ask for texture output on every video stream. The port declares punch-out, because the element is
the only video output it has, so `CreatePlayer` sets that mode on each video stream before it creates the MSE
player.

## Media source selection

| `engine.mse.managed_media_source` | Standard `MediaSource` present | Result |
|-----------------------------------|-------------------------------|--------|
| `auto` or `never` | yes | `MediaSource` |
| `auto` or `never` | no | `ManagedMediaSource` |
| `always` | `ManagedMediaSource` present | `ManagedMediaSource` |
| `always` | `ManagedMediaSource` missing | `MediaSource` |

With `ManagedMediaSource` the controller reports `startstreaming` and `endstreaming` to the player, which stops and
resumes granting samples, and it forwards `bufferedchange` as a buffered-range update. It sets
`disableRemotePlayback`, unless `engine.mse.airplay_alternate_source.enabled` is true and the source URL ends in
`.m3u8`. In that case the element gets two `<source>` children: the object URL, and the HLS URL for AirPlay.

## The controller

One `MediaSourceController` serves one engine player.

- **Open.** It creates the media source, attaches an object URL and, on `sourceopen`, adds one source buffer per
  track in `segments` mode with the timestamp offset from the player. Appends and removals that arrive before
  `sourceopen` wait for it.
- **Operations.** Each source buffer has a `SourceBufferQueue` with `evictOnQuota: false`. A completed operation
  reports its identifier, the outcome (done, quota exceeded, failed) and the buffered ranges. The MSE player owns the
  eviction policy, so a `QuotaExceededError` goes back to it unchanged.
- **Reset.** A seek or flush aborts an updating buffer, disposes the queue, creates a new one, and queues a removal of
  the whole buffer. It sets the element time when every removal has settled, and not before, because a browser that
  seeks into media that is still buffered completes the seek against it and then loses that media to the removal.
  Completions of the old epoch are dropped, and so is the element time of a reset that a newer one replaced.
- **Snapshots.** `loadedmetadata`, `playing`, `pause`, `waiting`, `seeking`, `seeked`, `ratechange`, `timeupdate`,
  `progress` and `ended`, and a 100 ms timer while the element advances, produce an element snapshot: the epoch, the
  `performance.now()` clock, the current time, the ready state, whether it is advancing, seeking or ended, the
  frame counters from `getVideoPlaybackQuality`, the display box and the element's `videoHeight`.
- **Display box.** A `ResizeObserver` watches the element with `box: "device-pixel-content-box"` and reads
  `devicePixelContentBoxSize`. A browser that rejects that box (Safari) gets a plain observer and the content
  rectangle times `devicePixelRatio`, and a `matchMedia` query on `(resolution: Ndppx)` follows a change of the ratio
  and is re-armed for the new one. Before the first observation the element's `clientWidth` and `clientHeight` stand in.
  While the video is in picture-in-picture the box is the `pictureInPictureWindow` size times `devicePixelRatio`, which
  follows that window's `resize` event. A hidden document (`visibilitychange`), an empty element or a half-empty box reports
  unknown (0, 0). Values are rounded to integers, and a snapshot is sent when the box changes (once the source is open).
  The player turns the box and the frame counters into `PlaybackSnapshot::output`
  ([MSE player](web-mse-player.md#output-conditions)).
- **Playback.** A rate of zero pauses the element. A positive rate is clamped to 0.0625 to 16, which is what
  browsers accept, and starts the element. A rejected `play()` is reported as not allowed for `NotAllowedError`, is
  ignored for `AbortError` and is an unsupported error otherwise.
- **End of stream.** `endOfStream` waits until no source buffer is updating.
- **Errors.** An element error maps to decode (`MEDIA_ERR_DECODE`), unsupported (`MEDIA_ERR_SRC_NOT_SUPPORTED`) or
  source closed. A `sourceclose` while buffers exist is a source-closed error.
- **Close.** Closing removes every listener (including those on the document, the media query and the
  picture-in-picture window) and every `<source>` child, disconnects the resize observer, stops the timer, clears
  `src`, calls `load()` and revokes the object URL.

## Media payload copies

The WebAssembly bridge makes one owned JavaScript copy of each MSE append payload with `HEAPU8.slice`.
The append queue can outlive the native fragment storage and WebAssembly can grow its memory during playback.
The queue forwards that same array to `SourceBuffer.appendBuffer`.
ADR-0038 sets no numeric target for these copies, so the test enforces this rule: exactly one heap copy per append
and no further copy before the browser call.

The Chromium playback test checks both steps during real playback. It reads the sample counts from the muxer's
`trun` boxes and reports fragment copies and bytes copied per sample. The per-sample figures cover media
appends that reach the browser, exclude initialisation segments and include the fragment headers in the byte
count. The measurement covers the bridge and JavaScript queue. The muxer's writes to native fragment storage
and the browser's handling of the append are outside that boundary.

Run the playback benchmark with `LUX_TEST_WASM_BINDINGS=1 node tools/site/scripts/mse-playback.browser.test.mjs`
after building the `wasm-release` preset and installing the site's Playwright dependency and Chromium.

## Task pump

The C API runs posted tasks inside the calls that the embedder makes. In a browser nothing calls in between, so
`LuxPlayer` starts a timer on the first `src`, `load` or `play` that schedules a drain every 8 ms until the player is
disposed. The timer holds the player weakly and does not keep Node.js alive. It is the web counterpart of the main
loop that the desktop command line runs, and it bounds the latency of every task that a network or media callback
posts.

## Limits

- The port declares a truncation guard (one second) and its player accepts `TruncateTrack`, so a manual track choice
  replaces buffered media instead of waiting behind it ([MSE player](web-mse-player.md#truncating-a-track)).
- One engine player for each `<video>` element, and one video and one audio track.
- No encrypted media (it needs the media key path), no text tracks (the UI renders them) and no live seekable range
  yet.
- The [web transport](web-networking.md) reports when it delivers each chunk. Where the browser exposes a
  Resource Timing entry for the request, it also reports the network interval used to estimate bandwidth.
- Sources load through `fetch`, so cross-origin media needs CORS. Most servers do not expose `Content-Range` or
  `Accept-Ranges` to scripts, so the provider treats a response with a known length and no visible `Accept-Ranges` as
  seekable, and trusts a 206 response to a range request that carries no visible `Content-Range`. The total size of
  such a 206 response stays unknown; a visible `Content-Range` is still validated.
- A browser hides `Content-Encoding` from the same servers and reports the compressed `Content-Length` of a body that
  it has already decoded. A `200` response therefore reports a size, and counts as seekable without a visible
  `Accept-Ranges`, only for audio, video and image types, and for responses with no `Content-Type`. Manifests,
  playlists and subtitles are read to the end of the stream instead of to the declared length, which a compressing CDN
  would otherwise truncate.
- Browser timer throttling in background tabs slows the task pump.

## Tests

- `penumbra_web_mse_test` covers the port (`WebPortTest`) and the byte stream provider
  (`HttpByteStreamProviderTest`, `ContentRangeTest`) against fakes.
- `penumbra_web_mse_conformance_test` runs the shared
  [output and truncation suites](porting-guide.md#suites) against the web port's MSE player.
  The output suite checks that the display box is well formed and overload starts at zero, including after a flush.
  The harness uses synthetic samples, a fake media source, and a stepped clock. Each grant holds one sample, so the
  fake source buffer can remove whole fragments at the requested access point.
- `node --test web/media_source_driver.test.mjs` runs the controller against fake `MediaSource`, `SourceBuffer`,
  element, `ResizeObserver`, `matchMedia` and picture-in-picture objects, including quota failures, stale completions
  after a seek, `ManagedMediaSource`, the alternate source and the display box (resize, pixel ratio, picture in
  picture, hidden and empty boxes, release on close).
- `LUX_TEST_WASM_BINDINGS=1 node --test scripts/player-element-engine.browser.test.mjs` in `tools/site` runs
  the Chromium tests used by the WebAssembly CI job, including a trusted click on Play with a progressive AV1 MP4.
  For the desktop H.264/AAC cases, run the same command with `LUX_BROWSER` set to `chromium`, `chrome`, `msedge`,
  `firefox` or `webkit`. Install the selected browser with `pnpm exec playwright install <browser>`.
  Set `LUX_MSE_TRACE_DIR` to retain a Playwright trace for each failing desktop MSE fixture.
  The selected Playwright browser needs H.264/AAC MSE support. The four cases cover progressive MP4, HLS TS,
  HLS fMP4, and DASH. Each checks that the unmuted element calls `play()` during the trusted click, plays multiple
  frames, buffers the expected tracks and reaches `ended` in both the element and Lux. The HLS TS case also checks
  that the browser's audio and video buffers retain the transport stream's relative timing. The adaptive clips are
  synthetic test patterns and a tone, with B-frames and the AAC priming frame ahead of the first picture. To
  regenerate them, run
  `bash test/fixtures/web/mse_conformance/generate.sh test/fixtures/web/mse_conformance` from the repository root.
  The [Web MSE conformance workflow](../process.md#continuous-integration) runs these cases in all five desktop
  browsers and in Chrome on an API 36 Google APIs Android emulator. To run the Android cases locally, boot a
  Google APIs emulator with Chrome installed, unlock its screen, and make it the only device listed by `adb devices`.
  With `adb` on `PATH`, run the same command with `LUX_BROWSER=android-chrome`. The test forwards its fixture
  server's loopback port through ADB and uses a trusted tap on Play.
  Two more Chromium cases use an HLS stream with twelve one-second segments, two renditions, and two audio languages
  (`test/fixtures/web/hls_switch`, regenerated with its `generate.sh`) with adaptation off. A quality chosen in the
  `<lux-player>` menu while playing reaches the picture within three seconds of media time (the one-second guard, the
  one-second lead and one segment), and an audio language chosen the same way is heard within two seconds, which an
  analyser on the element measures as the tone of the new language. Both require no `waiting` event, no `error`, and a
  `currentTime` that never goes back, and the audio case keeps the picture on the same rendition.
  The automatic quality test uses a 180p and 360p HLS ladder
  (`test/fixtures/web/hls_two_heights`, regenerated with its `generate.sh`). It checks that a 320×180 video element
  requests only the lower rendition after the opening segment. The test holds the fourth segment response until the
  reported display width becomes 640 pixels, then checks that the browser requests and presents the higher rendition.
- `node tools/site/scripts/mse-playback.browser.test.mjs` plays a VP9 and Opus WebM file and an AV1 MP4 file through
  the WebAssembly engine and a real `<video>` in headless Chromium, seeks, and waits for the end. A stamped clip is
  also recorded with the [browser evidence producer](playback-evidence.md#the-browser-producer) through two seeks and
  judged by the evidence checker. It reads `build/wasm-release/web`, or `LUX_WASM_BINDINGS_DIR`.
  A fixture with a six-second hole in the video of an HLS stream (`test/fixtures/web/hls_hole`, regenerated with its
  `generate.sh`) checks that the player raises `waiting` in front of the hole, holds its position, and resumes after a
  seek past it. The [MSE player](web-mse-player.md#starvation-and-holes) describes the rule. Another case wraps
  `_lux_web_mse_element` and checks that the engine is told the element's box in device pixels (a resize, then
  unknown while the element is hidden) and the height of the decoded video.

## Faults in the module

A C++ exception that reaches JavaScript through a call into the module, a trap, or an exception thrown by a JavaScript
callback that the module invoked, leaves the engine without the cleanup its frames would have run, so the player
cannot be used again. `LuxPlayer` wraps every `_lux_*` export of its module and handles such an exception once:

- the pump stops, and no later call enters the module (calls throw the fault);
- pending `play()` promises reject with a `NotSupportedError` whose `cause` is the fault;
- one `error` event follows, as a microtask, with a `MediaError` (code 3) whose message is
  `LUX-8003: Player invariant failed: <name>: <message>` and whose `luxCode` is 8003, and `error` and `getError()`
  return it from then on;
- the UI and caption handles are released, and `<lux-player>` shows its error panel with the code;
- `dispose()` tries to destroy the engine player and ignores a failure, so the handle and the callbacks are released
  as far as possible.

`faulted` reports the state. The usual cause is an allocation failure: the module's heap is capped at 512 MiB
(`-sMAXIMUM_MEMORY`), and the engine bounds its loader by the forward goal as the [adaptive source](adaptive-source.md)
describes.
