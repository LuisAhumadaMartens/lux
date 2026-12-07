# 0050 — Import hardware frames in the presenter and build the native Metal presenter

- **Status:** Accepted
- **Date:** 2026-12-06
- **Deciders:** @LuisAhumadaMartens
- **Definition issue:** #328

## Context

Three desktop tasks have been blocked on the same unanswered question since M1 started: the zero-copy verification
(#328), platform present timing (#379) and hardware decoding (#341). They are the last open work under two M1 epics
(#66 and #83).

[ADR-0030](0030-desktop-graphics-audio-and-ui-renderer.md) put the desktop port on SDL_GPU behind a presenter
interface and kept a native presenter in reserve. It named two triggers: zero-copy import of hardware-decoded
frames into SDL_GPU fails, or the platform timing sources cannot work next to SDL_GPU's swapchain.
[ADR-0029](0029-decoder-selection-and-fallback.md) requires hardware frames to stay on the GPU and forbids copying
them back by default. Neither ADR says what a hardware frame is in code, who imports it, what a second presenter
must share with the first, or what happens to the product UI, which today draws through SDL_GPU types.

What was checked for this decision:

- **SDL_GPU cannot import.** `SDL_gpu.h` at the pinned SDL 3.4.18 has no function and no property that wraps an
  existing platform texture or buffer as an `SDL_GPUTexture`, and none that exposes the `MTLDevice`, `VkDevice`,
  `CAMetalLayer` or drawable it owns. A search of SDL's published documentation found no such API in later
  releases either. The failure is one of interface, so it holds on macOS, Linux and Windows alike, and no
  measurement can change it.
- **SDL_GPU cannot report a present.** The #379 work found the same wall from the other side: a display link or a
  `wp_presentation` request made next to SDL's swapchain cannot identify which submission it describes.
- **Metal imports without a copy.** On an Apple M5 Max with macOS 27.2, `CVMetalTextureCache` returns textures
  whose `iosurface` is the pixel buffer's own surface, for each plane of NV12 at 1920 x 1080 and 3840 x 2160 and of
  P010 at 3840 x 2160. Creating both plane textures costs about 0.003 ms per frame.
- **Mapping is cheap on Apple silicon but still a copy.** Locking the same buffers and copying their planes costs
  0.05 ms (1080p NV12, 3.1 MB), 0.20 ms (2160p NV12, 12.4 MB) and 0.43 ms (2160p P010, 24.9 MB) per frame, before
  the presenter's own upload to the GPU. That is 0.7 to 1.5 GB/s of memory traffic at 60 frames per second.
- **The platform floor allows it.** The compatibility matrix puts macOS at 14, where `CAMetalDisplayLink` exists.
  SDL exposes a window's `CAMetalLayer` through `SDL_Metal_CreateView` and `SDL_Metal_GetLayer` when the
  application owns the Metal view. The generated shaders are plain Metal Shading Language with explicit binding
  slots.

The measurements used buffers made with `CVPixelBufferCreate`; VideoToolbox output joins them when the decoder
exists. Linux could not be measured: this project has no Linux machine with a GPU.

## Decision drivers

- Unblock hardware decoding and honest frame timing on the machine the project can test, without waiting for
  hardware it does not have.
- The decoder must not depend on the presenter's GPU device, so that either can be replaced or tested alone.
- One description of "a presenter" that a second backend can be built against and checked by tests.
- No copy on the default hardware path (ADR-0029), and no silent copy anywhere.
- CI keeps testing the path it can run: SDL_GPU on Metal and on lavapipe.
- Dependencies stay stock. A forked GPU backend inside SDL would be a third backend with none of the tests.

## Considered options

1. **A — Patch SDL_GPU in the overlay port** to accept a platform texture and to call back when a drawable is
   presented.
2. **B — A video plane under the UI.** Keep SDL_GPU for captions and controls, and show video on a separate
   platform layer beneath it (`CAMetalLayer` or `AVSampleBufferDisplayLayer` on macOS, a dma-buf subsurface on
   Wayland).
3. **C — The native presenter that ADR-0030 reserved**, on macOS now, with the seam made exact: surfaces that do
   not belong to a device, the overlay as data, and a refresh and feedback contract.
4. **D — Hardware decoding with a copy.** Map every hardware frame and upload it through the existing presenter.

## Decision

Chosen option: **C**, with D's mapping kept as an explicit, non-default step of the same ladder. ADR-0030's
contingency is triggered on macOS for both of its reasons. Linux keeps SDL_GPU until a Linux GPU machine can run
the same verification; the seam below is what a Vulkan presenter would implement.

### Hardware frames are surfaces without a device

- A hardware decoder emits `PixelFormat::kOpaque` frames whose storage is a `GpuSurfaceHandle`. The handle holds
  one reference to the platform object and nothing from any GPU device. It states its `SurfaceKind`
  (`kCoreVideoPixelBuffer`, `kDrmPrime`, or `kTexturePlanes` for textures a presenter made itself) and its
  `SurfaceLayout`, the plane format and size.
- **The presenter imports.** Importing needs the presenter's device, so it happens on the window thread inside
  `Present`. The Metal presenter turns a Core Video buffer into one `MTLTexture` per plane through
  `CVMetalTextureCache`; the plane formats are the ones the conversion shader already samples.
- A handle may also offer `Map()`, a read-only view of its planes in system memory that stays valid for as long as
  the returned keep-alive lives.
- A handle is immutable and may be released on any thread.

### Import, then map, then refuse

For each presenter and surface kind there is exactly one path, computed by `ResolveSurfacePath`:

| Path | When | Cost |
|------|------|------|
| `imported` | the presenter lists the kind in `imported_surface_kinds` | none |
| `mapped` | it does not, the surface is mappable and the presenter uploads that plane format | one copy per frame |
| `unsupported` | neither | the frame cannot be shown |

- `decode.prefer_hardware` decides which paths a hardware candidate may use (`AllowsHardwareCandidate`): `auto`
  offers it only when the path is `imported`, `always` also accepts `mapped`, and `never` offers none. This is
  ADR-0029's rule that a copy is never the default, stated per presenter.
- The video sink applies the path to every due frame (`PrepareFrameForPresenter`) and counts frames per path. A
  frame that resolves to `unsupported` is a dropped frame, the refresh repeats the previous picture, and the sink
  returns the error. Filtering candidates by path keeps such a decoder from being chosen in the first place.
- The mapped path is what lets the VideoToolbox decoder be built and tested before the Metal presenter exists, and
  what headless capture uses.

### Two presenters, one contract

- **SDL_GPU** stays the presenter for Linux, for every offscreen target and therefore for CI goldens. It imports
  `kTexturePlanes`, reports no present timing, and is driven by blocking calls to `Present`.
- **Metal** is the presenter for windows on macOS. It owns the window's `CAMetalLayer`, imports
  `kCoreVideoPixelBuffer`, is driven by `CAMetalDisplayLink` and reports the time each drawable was presented.
- `SelectPresenterBackend` holds the rule. A request for a presenter the machine cannot provide falls back to
  SDL_GPU and says that the preference was not honoured. There is no settings key for the choice; tests and
  embedders use the port options.
- Both presenters run the same generated shaders and must pass the same conformance suite
  (`test/penumbra_desktop/presenter_conformance.cc`) and the same golden frames.

### The overlay is data

The caption and control layers reach the presenter as an `OverlayFrame`: vertices in one fixed layout, batches
with a scissor rectangle, and coverage updates for the glyph and icon atlases. The presenter owns the textures, the
vertex buffer and the pipeline that draw them. The UI renderer keeps what is its own, turning a draw list into
vertices and managing the atlases, and no longer includes a GPU header. `ValidateOverlayFrame` states what a
backend may assume.

### Refresh drive and present feedback

- A presenter declares its `RefreshDrive`. With `kBlockingPresent` the frame loop calls `Present` and the call
  paces it. With `kDisplayLink` the presenter calls `PresenterObserver::OnRefreshDue` on the window thread with
  the refresh's deadline and target present time, and `Present` is valid only inside that call.
- `RequestRefresh` arms one refresh or every refresh, so a paused player with a still UI draws nothing.
- Each successful `Present` gets the next `refresh_sequence` and one `PresentRecord`. Where the platform reports
  it, the time that refresh reached the display arrives later as one `PresentFeedback` for that sequence. Feedback
  is delivered on the window thread, in sequence order, at most once; a refresh that never reached the display
  produces none.
- Platform callbacks may arrive on any thread. `PresentFeedbackQueue` carries them to the window thread and keeps
  the order, and `HostTimeBridge` moves host times onto the port's tick clock.

The full model, with its states and invariants, is in
[desktop presenters](../architecture/desktop-presenters.md).

## Consequences

**Positive**
- #341's macOS half can start now: the decoder needs only the surface handle and the mapped path.
- #328 has its answer for every platform, and #379's macOS half has a place to live.
- The decoder, the sink and each presenter can be tested alone; a presenter is whatever passes the suite.
- The UI renderer loses its dependency on SDL_GPU, which also removes SDL types from Antumbra's desktop UI.
- The default hardware path has no copy, and every copy is counted and visible in statistics.

**Negative / costs**
- A second GPU backend to maintain on macOS: about a thousand lines of Objective-C++ for the device, the video
  pass, the overlay pass, the layer and the display link.
- macOS users and CI goldens run different presenters by default. The conformance suite and running the golden
  suite against the Metal presenter on macOS runners are what keep them equal.
- Linux has no zero-copy path and no present timing until someone can verify a Vulkan presenter or an upstream
  SDL API on real hardware.
- The mapped path exists and can be forced; on a discrete GPU it is far more expensive than the figures above.

**Follow-ups**
- Move the overlay to `OverlayFrame`: the UI renderer builds data, the SDL_GPU presenter draws it.
- The Metal presenter for CPU frames and the overlay, passing the conformance and golden suites.
- Core Video import in the Metal presenter, with the copy-free evidence that closes #328 for macOS.
- `CAMetalDisplayLink` drive, presented-time feedback and rate matching, which is #379 for macOS.
- The VideoToolbox decoder candidate and its capability answers, which is #341 for macOS.
- Linux: verify VA-API export into a Vulkan presenter, or an SDL import API if upstream adds one, on a machine
  with a GPU. Blocked on hardware.

## Pros and cons of the options

### A. Patch SDL_GPU

- Good, because the change is small on Metal and nothing else moves.
- Bad, because Lux would own a fork of SDL's GPU backends that no SDL test covers and every SDL update must carry.
- Bad, because an embedder that links a stock SDL gets a silent fallback, and the Vulkan half is not small: SDL_GPU
  has no notion of an imported image or a multi-planar format.
- Bad, because present feedback would need a second patch in the swapchain code.

### B. A video plane under the UI

- Good, because the UI renderer is untouched and it matches how the web, Android and Apple ports present video.
- Bad, because the UI swapchain must be transparent, which SDL_GPU does not offer on Vulkan, so the same wall
  returns on Linux.
- Bad, because video and captions would reach the display in separate presents, HDR reference white could no
  longer be applied once, and no golden frame would show the composed picture.
- Bad, because it reopens the texture output mode that ADR-0016 and ADR-0030 settled for desktop.

### C. The reserved native presenter, with an exact seam

- Good, because it is the decision ADR-0030 already made, with the interface now fixed in code and tests.
- Good, because Metal gives import, presented times, present-at-time and layer control in one place.
- Bad, because it is a second backend, and Linux still waits.

### D. Hardware decoding with a copy

- Good, because it works with the presenter that exists and on any machine.
- Bad, because ADR-0029 rejects a copy by default and the cost grows with resolution and with discrete GPUs.
- Kept as the `mapped` path, off unless `decode.prefer_hardware` is `always`.

## References

- [ADR-0029](0029-decoder-selection-and-fallback.md), [ADR-0030](0030-desktop-graphics-audio-and-ui-renderer.md),
  [ADR-0024](0024-media-clock-and-av-sync.md), [ADR-0016](0016-penumbra-port-contract.md),
  [ADR-0015](0015-threading-and-task-runners.md)
- [Desktop presenters](../architecture/desktop-presenters.md) and
  [desktop video output](../architecture/desktop-video.md)
- SDL3: [GPU API](https://wiki.libsdl.org/SDL3/CategoryGPU) ·
  [SDL_Metal_GetLayer](https://wiki.libsdl.org/SDL3/SDL_Metal_GetLayer)
- Apple: [CVMetalTextureCache](https://developer.apple.com/documentation/corevideo/cvmetaltexturecache) ·
  [CAMetalDisplayLink](https://developer.apple.com/documentation/quartzcore/cametaldisplaylink) ·
  [MTLDrawable addPresentedHandler](https://developer.apple.com/documentation/metal/mtldrawable/addpresentedhandler(_:))
- [mpv manual: hwdec](https://mpv.io/manual/stable/#options-hwdec)
