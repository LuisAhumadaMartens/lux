# Desktop presenters

[ADR-0050](../adr/0050-import-hardware-frames-in-the-presenter-and-build-the-native-metal-presenter.md) decides how
the desktop port shows hardware-decoded frames and where it gets honest present times. This page is the model
behind that decision: what a hardware frame is, who owns it at each step, what every presenter must do, and which
test holds each rule. [Desktop video output](desktop-video.md) describes the SDL_GPU presenter itself.

Everything here is inside `penumbra/desktop/`. None of it is part of the Penumbra interface, so
`penumbra::kApiVersion` does not change.

## Outcome of the zero-copy verification

#328 asked whether hardware surfaces can reach the SDL_GPU presenter without a copy.

| Platform | Into SDL_GPU | Into a native presenter | Decision |
|----------|--------------|-------------------------|----------|
| macOS | Fails. SDL 3.4.18 has no call that wraps a platform texture. | Works without a copy: `CVMetalTextureCache` textures share the pixel buffer's `IOSurface` (NV12 and P010, up to 3840 x 2160, Apple M5 Max). The Metal presenter does it, and [the measurement below](#core-video-import-in-the-metal-presenter) shows the cost. | Metal presenter, imported. |
| Linux | Fails for the same reason. | Not verified: no Linux machine with a GPU. VA-API surfaces export as DRM PRIME layers that Vulkan can import one plane at a time. | Keep SDL_GPU. Hardware decoding on Linux waits for a verified Vulkan presenter. |
| Windows | Fails for the same reason. | Out of scope until the Windows playback milestone ([ADR-0031](../adr/0031-windows-support-scope-and-toolchain.md)). | Keep SDL_GPU. |

SDL_GPU also exposes neither its swapchain layer nor its drawables, so the platform timing sources of #379 cannot
tell which submission they describe. Both of ADR-0030's triggers for a native presenter therefore hold on macOS.

## Pieces

| Header in `penumbra/desktop/video/` | Contents |
|-------------------------------------|----------|
| `presenter.h` | `Presenter`, `PresenterObserver`, `PresenterCapabilities`, and the surface types `GpuSurfaceHandle`, `SurfaceKind`, `SurfaceLayout` and `SurfaceMapping`. |
| `surface_path.h` | `ResolveSurfacePath`, `AllowsHardwareCandidate` and `PrepareFrameForPresenter`. |
| `present_feedback.h` | `PresentFeedbackQueue` and `HostTimeBridge`. |
| `overlay_frame.h` | `OverlayFrame`, `OverlaySource` and `ValidateOverlayFrame`. |
| `gpu_overlay_renderer.h` | `GpuOverlayRenderer`, the SDL_GPU presenter's drawing of an `OverlayFrame`. |
| `presenter_selection.h` | `SelectPresenterBackend`. |
| `core_video_surface.h` | `CoreVideoSurface`, the macOS handle for a `CVPixelBuffer` (Apple platforms only). |
| `video_geometry.h` | `FitVideoInTarget`, the letterbox, pillarbox and bounds rule both presenters call, next to `FitInside` and `ComputeDisplayAspect`. |
| `metal_presenter.h` | `MetalPresenter`, the native Metal presenter (Apple platforms only). |
| `window_presenter.h` | `WindowPresenter`, the interface of what the port and the desktop window use beyond `Presenter`, and the display-state helpers both presenters share. |
| `presenter_factory.h` | `CreateDesktopPresenter`, which fills a `PresenterEnvironment` from the machine, asks `SelectPresenterBackend` and creates the result. |

## A hardware frame

A hardware decoder emits a `DecodedVideoFrame` with `PixelFormat::kOpaque`. Its `storage` is a
`GpuSurfaceHandle`, built with `MakeOpaqueStorage` and read back with `SurfaceOf`.

| Kind | Platform object | Imported by |
|------|-----------------|-------------|
| `kTexturePlanes` | Textures that one presenter's own device created | that presenter only |
| `kCoreVideoPixelBuffer` | A retained `CVPixelBuffer` backed by an `IOSurface` | the Metal presenter |
| `kDrmPrime` | DRM PRIME layers exported from a VA-API surface | a future Vulkan presenter |

A handle states its `SurfaceLayout`: the plane format (`kNv12`, `kP010`, `kI420` or `kI010`) and the size in pixels.
It may also be mappable. `Map()` returns the planes as read-only system memory and a keep-alive; the memory stays valid
until the keep-alive is released.

### The Core Video handle

`CoreVideoSurface::Create` takes the pixel buffer as an opaque pointer, so the header holds no Objective-C or Core
Video type, and retains it. It accepts bi-planar 4:2:0 in 8 bits (`kNv12`) and 10 bits (`kP010`), in video or full
range, and returns `kUnimplemented` for any other pixel format, `kInvalidArgument` for a null buffer, and retains
nothing on failure. A buffer without an `IOSurface` is accepted: `HasIoSurface()` is false, and a presenter must
not try to import it, though it can still be mapped.

`Layout()` is the buffer's pixel size and plane format. `Map()` locks the buffer read-only, returns both planes with
their real strides (a stride may exceed the plane's row bytes), and its keep-alive unlocks and releases the buffer's
own reference. A mapping therefore stays valid after the surface and the frame are gone, and any number of mappings
can coexist. The range and the matrix stay on `DecodedVideoFrame::color`; the handle carries no colour. `PixelBuffer()`
returns the retained buffer for the Metal presenter's import.

### Ownership

1. **Decoded.** The decoder creates the handle on its own thread. The handle owns one reference to the platform
   object and nothing from a GPU device.
2. **Queued.** The reference player's frame queue holds the frame, and with it the handle.
3. **Due.** The video sink takes the frame on the window thread and resolves its path.
4. **Bound.** The presenter holds the frame's storage from the `Present` that shows it until a later `Present`
   replaces it and the GPU has finished the work that sampled it.
5. **Released.** The last reference may go on any thread. A mapped frame releases its mapping before its surface.

A decoder with a fixed surface pool, as VA-API has, must size the pool for the frames in steps 2 to 4 on top of
its own reference frames. VideoToolbox allocates buffers on demand, so macOS has no such limit.

## One path per frame

`ResolveSurfacePath` gives each surface one of three paths on a given presenter. A frame with CPU planes takes a
fourth, `cpu`, which is the upload every software frame already uses.

| Path | Condition | What the sink does |
|------|-----------|--------------------|
| `imported` | The presenter lists the kind in `imported_surface_kinds`. | Passes the opaque frame on. |
| `mapped` | Otherwise, the surface is mappable and the presenter uploads its plane format. | Maps it and presents the planes as a CPU frame whose storage keeps the surface and the mapping alive. |
| `unsupported` | Otherwise. | Presents a repeat, counts a dropped frame and returns `kUnimplemented`. |

`DesktopVideoSink::SurfacePaths()` counts frames per path, for statistics.

`AllowsHardwareCandidate` connects the path to `decode.prefer_hardware`, so the port offers a hardware decoder
only where ADR-0029 allows it:

| `decode.prefer_hardware` | `imported` | `mapped` | `unsupported` |
|--------------------------|------------|----------|---------------|
| `auto` | offered | not offered | not offered |
| `always` | offered | offered | not offered |
| `never` | not offered | not offered | not offered |

The macOS desktop port applies this table to the VideoToolbox candidate: the Metal presenter imports Core Video
surfaces, so `auto` offers it, and the SDL_GPU presenter maps them, so there only `always` does
([FFmpeg decoders](ffmpeg-decoders.md#videotoolbox-hardware-decoding)).

## What every presenter does

A presenter is used from the window thread only. The conformance suite in
`test/penumbra_desktop/presenter_conformance.cc` checks these rules against a model presenter in both drive modes
against the SDL_GPU presenter and, on macOS, the Metal presenter; a new presenter joins by adding one harness.

| Rule | Test |
|------|------|
| Each `Present` that reaches the target takes the next `refresh_sequence` and produces one `PresentRecord` before it returns. | `SequencesAdvanceByOnePerPresentedRefresh` |
| A refresh is either a new frame or a repeat, and the three counters add up. | `CountsEveryRefreshAsNewOrRepeated` |
| A frame the presenter cannot take is one dropped frame and no refresh, and the previous picture stays bound. | `RefusedSurfaceCountsOneDropAndNoRefresh` |
| The backend, drive, imported kinds, CPU formats and timing support do not change after creation. | `CapabilitiesStayStableWhilePresenting` |
| Without platform timing there is a reason, no deadline and no feedback. With it, every record has a deadline and feedback arrives in increasing sequence and time. | `TimingMatchesTheDeclaredSupport` |
| A display-link presenter announces each refresh and refuses a `Present` outside one, counting the frame as dropped. | `DisplayLinkDriveAnnouncesEveryRefresh` |
| A replaced frame's storage is released within three further refreshes. | `ReleasesAFrameOnceItIsReplaced` |
| Destroying the presenter releases every frame. | `ReleasesEveryFrameWhenDestroyed` |
| Every observer call happens on the thread that presents. | `CallsTheObserverOnThePresentingThread` |

## Refresh drive

`PresenterCapabilities::refresh_drive` tells the frame loop who paces it.

- **`kBlockingPresent`** (SDL_GPU). The loop calls `Present` once per iteration and the swapchain makes the call
  wait for its slot. `RequestRefresh` does nothing.
- **`kDisplayLink`** (Metal). The loop arms the presenter with `RequestRefresh` and returns to the event loop.

A display-link presenter moves through these states:

| State | Event | Next state |
|-------|-------|------------|
| Idle | `RequestRefresh(kSingle)` or `RequestRefresh(kContinuous)` | Armed |
| Armed | The display link fires. The presenter delivers pending feedback, then calls `OnRefreshDue` with the deadline and the target present time. | Open |
| Open | `Present` succeeds. | Submitted, with the next sequence |
| Open | `OnRefreshDue` returns without a `Present`. | Skipped: the display repeats its content and no sequence is used |
| Submitted or Skipped | End of the callback. | Armed after `kContinuous`, otherwise Idle |

`Present` in any state but Open returns `kFailedPrecondition`. The frame loop asks for `kContinuous` while video
plays or the UI animates, and for `kSingle` when one redraw is enough.

## Present feedback

A submitted refresh ends in exactly one of three ways, and `PresentFeedbackQueue` accounts for each:

- **Presented.** The platform reports the time. The queue delivers one `PresentFeedback` for the sequence.
- **Discarded.** The platform reports that the drawable was never shown. Nothing is delivered.
- **Abandoned.** No report arrived before `kDefaultCapacity` (8) later refreshes were submitted. Nothing is
  delivered, and a late report is counted as unmatched.

The queue's rules, each with a test in `presenter_contract_test.cc`:

- Feedback leaves in submission order. A refresh that is still pending holds back the ones after it.
- `Presented` and `Discarded` may be called from any thread; `Submitted` and `TakeReady` belong to the window
  thread.
- Delivered, discarded and abandoned refreshes plus those still pending always equal the number submitted.

All times in `PresentRecord`, `RefreshDeadline` and `PresentFeedback` are on the port's tick clock.
`HostTimeBridge` converts a host time, sampled once against the tick clock, because both count from the same
monotonic source on macOS.

Each display-link update carries the platform's submission deadline for its drawable. A deadline can be
earlier than the previous update's deadline or already in the past when the callback runs. `PresentRecord`
keeps the deadline from that update. Use `refresh_sequence` to order submitted refreshes.
[Apple's display-link deadline documentation](https://developer.apple.com/documentation/quartzcore/cametaldisplaylink/update/targettimestamp)

## The overlay

Captions and controls reach a presenter as an `OverlayFrame` from an `OverlaySource`:

- `vertices` in the `OverlayVertex` layout that the `ui` shaders read;
- `batches`, each a scissor rectangle and a range of whole triangles;
- `atlas_updates`, single-channel coverage for a rectangle of the glyph or icon atlas, with the atlas size so the
  presenter can create or replace the texture;
- `image_updates`, the whole RGBA8 pixels of one bitmap, keyed by a caller-chosen non-zero identifier, and
  `released_images`, identifiers whose textures the presenter drops. An image stays resident from its update until its
  release, and each batch names the image it samples in `OverlayBatch::image` (zero for none).

Bitmap images are a separate resource from the two atlases, for three reasons. Captions in the IMSC image profile and
other bitmap subtitle sources are few, large and unpredictable in size, which a shelf-packed atlas would waste space
on and could not hold when a single image is larger than the atlas. A texture per image gives each image a lifetime:
the compositor uploads it once when its cue starts and releases it when the cue ends, so memory follows the active
cues and a retained frame uploads nothing. And a bound image needs no atlas rectangle arithmetic in the shader: a
bitmap quad runs the full `0..1` texture range.

The pixels are premultiplied by alpha, which keeps bilinear scaling from bleeding transparent black into the edge.
Vertices of kind 3 sample the image and multiply it by the vertex alpha, which carries the cue's opacity; the `ui`
fragment shader divides the colour by the texel's alpha before it applies the output encoding, so SDR, HDR10 and
extended-linear targets treat a bitmap like any other overlay colour. A batch has one image, so a builder closes the
batch where the image changes. Both presenters bind the glyph atlas to the image sampler slot for batches that draw no
image, which keeps the sampler valid without a placeholder texture.

The spans stay valid until the next `BuildOverlay` call. `ValidateOverlayFrame` is the list of things a backend may
rely on: batches in order and inside the vertices, scissors inside the target, updates inside their atlas with one
byte per pixel, images with an identifier, a size up to `kMaxOverlayImageDimension` and four bytes per pixel, and
finite positions. A batch that names an image the presenter does not hold fails the present with
`kFailedPrecondition`, like a batch that draws before both atlases exist.

`Presenter::SetOverlaySource` installs the source, and a null source removes it. A presenter calls `BuildOverlay` once
per presented refresh, after it has acquired its target, and passes the target's size in pixels and its pixel density.
It validates the frame before it draws anything. An invalid frame fails that `Present` with the validation status,
draws no overlay and counts a dropped video frame only when the request carried one. The presenter conformance suite
checks both rules for the model presenter and the SDL_GPU presenter.

The SDL_GPU presenter draws the overlay with `GpuOverlayRenderer`. It owns the `ui` shader pair and pipeline, the
vertex buffer and its transfer buffer, the two single-channel atlas textures and the sampler, all counted by
`GpuResourceCounters`. It creates or replaces an atlas texture when an update names a different size, uploads only the
rectangle of each update and draws the batches inside the video render pass, after the video. It keeps one
RGBA8 texture per resident image in a map by identifier and rebinds the image sampler only where a batch changes its
image. Replacing the source
creates a fresh renderer, so the new source's first frame sends both atlases whole. The desktop UI's
`UiOverlayBuilder` is the production source ([desktop UI renderer](desktop-ui.md)).

## The Metal presenter

`MetalPresenter` is an Objective-C++ class in `penumbra/desktop/video/metal_presenter.mm`, built only on Apple
platforms and linked into `penumbra::desktop_port` with the Metal framework. Its header holds no Objective-C type: the
state lives behind a private implementation class, and `MetalResourceCounters` is plain C++.

It targets either an offscreen texture or a window ([below](#the-metal-presenter-in-a-window)). It creates one `MTLDevice` and command queue, compiles the generated
`fullscreen_triangle.vert.msl` and `yuv_to_rgb.frag.msl` at creation, and draws with the same `ConversionParams` block,
binding slots and sampler arrangement as the SDL_GPU presenter. It does not carry a second shader. Both presenters
call `FitVideoInTarget` for the video rectangle, so the letterbox, bounds and scaling filter rules are written once.

| Part | Behaviour |
|------|-----------|
| Target | An RGBA8 `MTLTexture` of `offscreen_logical_size` times the pixel density, replaced by `ResizeOffscreen` after the queue has drained. `ReadbackTarget` blits it into a shared buffer and returns the same `RgbaImage` as `GpuPresenter`. |
| CPU frames | I420, NV12, P010 and I010. The presenter uses one texture per plane and calls `replaceRegion` with the frame's stride. It uploads each row without repacking. |
| Plane sets | A set of plane textures is free when only the presenter holds it. A present takes a free set, or creates one up to three, or waits for a command buffer to finish. A command buffer that samples a set holds it until its completion handler runs, so a texture is never rewritten while the GPU can still read it. A change of format or size waits for the queue to drain, then drops the old sets. |
| Opaque frames | Two kinds are imported: `kTexturePlanes`, created by `CreateTestSurface`, and `kCoreVideoPixelBuffer` ([below](#core-video-import-in-the-metal-presenter)). A surface from another presenter is refused as `kInvalidArgument`; any other kind is refused as `kUnimplemented`. The frame's storage is released by the completion handler of the last command buffer that sampled it. |
| Frames in flight | A present waits until fewer than three command buffers are in flight. A hardware frame therefore stays bound for at most three refreshes after it was replaced, however fast the caller presents. |
| Drive and timing | An offscreen target reports `kBlockingPresent` and `kNone`, with the reason that it has no display link. A window on macOS 14 or later reports `kDisplayLink` and `kPlatform` ([below](#the-display-link-in-a-window)); on an earlier macOS it reports `kBlockingPresent` and `kNone` with that reason. |
| Overlay | The source is asked once per presented refresh, after the frame is bound, so the source sees the video rectangle of the frame being shown. The frame is validated and then drawn ([below](#the-overlay-pass)). |
| Accounting | `MetalResourceCounters` counts textures, buffers, libraries, pipelines and samplers. `Live()` is zero once the presenter is destroyed, and the destructor waits for every command buffer, so a frame is never released after the presenter is gone. |

A present never waits for the GPU unless every plane set is busy or three command buffers are already in flight. `ReadbackTarget` and `ResizeOffscreen` do wait,
because they need the queued work to be complete.

### The Metal presenter in a window

`MetalPresenterOptions::window` selects a window target. The presenter calls `SDL_Metal_CreateView` and `SDL_Metal_GetLayer`, so SDL_GPU never claims the window and no SDL_GPU device exists while the Metal presenter is chosen. It destroys the view before the window lifetime that `SetWindowLifetime` installed is released.

| Part | Behaviour |
|------|-----------|
| Layer | The `CAMetalLayer` gets the presenter's device, `BGRA8Unorm`, `framebufferOnly`, `displaySyncEnabled`, three drawables, an opaque sRGB colour space and a contents scale equal to the window's pixel density. |
| Target size | Every `Present` and every display event (`HandleEvent` accepts the same events as `GpuPresenter`) reads `SDL_GetWindowSizeInPixels` and `SDL_GetWindowPixelDensity`, sets the layer's drawable size when it differs, and updates `TargetPixels()` and `PixelDensity()`. A resize, a move between displays of different density and fullscreen therefore all refit the picture on the next present. |
| Present | The presenter acquires the drawable last, encodes the video and overlay in one render pass, calls `presentDrawable` and commits. A zero-sized window or an unavailable drawable counts a dropped frame, uses no refresh and returns success, as the SDL_GPU presenter does. |
| Refresh rate | Read from the window's display mode through `ReadWindowRefreshRate`, shared with the SDL_GPU presenter, and reported to the observer when it changes. |

### The display link in a window

On macOS 14 and later the window presenter creates a `CAMetalDisplayLink` on its layer and adds it to the run loop of the thread that created the presenter, which is the window thread. The link starts paused and `RefreshSequencer` (the state table in [Refresh drive](#refresh-drive), a plain C++ class with a fake link in its tests) pauses and resumes it as demand comes and goes. A callback that arrives while the sequencer is not armed is ignored.

| Part | Behaviour |
|------|-----------|
| Update | The presenter opens the refresh, delivers the feedback that is ready, converts `targetTimestamp` and `targetPresentationTimestamp` with `HostTimeBridge` (sampled once, when the link is created) and calls `OnRefreshDue`. The update's drawable is the one `Present` draws into, so `Present` is valid only inside that call. Outside it, `Present` returns `kFailedPrecondition`, counts a dropped frame when the request carried one and uses no sequence; `CanPresent()` tells a caller beforehand, and `DesktopVideoSink::RunFrame` asks it before it takes a frame from the source. |
| Size | A drawable that was allocated before a resize can still have the old size. `Present` draws at the drawable's own size and the next refresh is at the new one. |
| Record | The `PresentRecord` of a refresh carries the deadline. |
| Feedback | Each presented drawable gets a presented handler, which runs on a Metal thread and only calls `PresentFeedbackQueue::Presented` or `Discarded` (zero presented time). The window thread takes the ready entries at the start of the next update. `MetalPresenter::FeedbackCounters` exposes the queue's counters. |
| Hidden windows | The system can still deliver occasional updates for a covered window. The desktop window checks SDL visibility flags and, on macOS, the native window's occlusion state before presenting. |
| Rate matching | `PlanDisplayRateMatch` runs with the rates the window's screen can follow: when the screen's refresh interval range is variable, the candidates from 48 Hz up that fall inside it; otherwise none. `PresenterCapabilities::variable_refresh` reports whether the screen has that range. A request sets the link's `preferredFrameRateRange` to the exact rate, and `PresenterCapabilities::rate_match_effective` becomes true once eight consecutive updates average within 3 % of the requested interval. Candidates start at 48 Hz so that the UI animates smoothly; a 24 fps clip therefore asks for 48, 72, 96 or 120 Hz, as the screen allows, and a screen without variable refresh reports why it cannot follow. The content rate arrives with `SetContentFrameRate` and the policy with `SetDisplayRateMatch`, both from the video sink ([display settings](port-contract.md#display-settings)); each call plans again at once, so turning `playback.display.rate_match` to `off` returns the link to its default range without a reload. |

The desktop window (`antumbra/desktop_ui/desktop_window.cc`) follows `Capabilities().refresh_drive`. With `kBlockingPresent` it presents from `RenderFrame`, as before. With `kDisplayLink` it installs an observer and presents from `OnRefreshDue`:

- `RenderFrame` builds the UI and captions and then sets the demand. It asks for `kContinuous` while the player is playing or the UI is animating. When that stops it asks for `kSingle` once more. Otherwise it asks for `kSingle` only when something changed since the last drawn refresh: an event was handled, the media time moved or the draw list differs. A paused player with a still UI therefore receives no refresh at all.
- `OnRefreshDue` builds the same frame, then passes the media time at the refresh's target present time to `TakeDueFrame` (the current time plus the lead to the target, limited to 100 ms and scaled by the playback rate, while playing) and presents. `VideoFrameSource` takes a media time only, so the deadline reaches frame selection through that time; display resample ([ADR-0024](../adr/0024-media-clock-and-av-sync.md)) is still to do.
- The loop never blocks on a present: `PumpEvents` waits at most 8 ms for an event and the link's callbacks run inside that wait.

Both refresh paths skip presentation when SDL reports that the window is hidden, minimised, or occluded.
On macOS they also check the native window's visibility. While the window is off screen, the sink stops
pulling frames. The reference player starts expiring late frames two seconds after the last pull, so
covering a window just before the end can briefly delay completion. For a display-link window, going
off screen clears the last drawn state and ends continuous refresh demand. Returning on screen requests
a new draw, including while paused.

### The overlay pass

`MetalPresenter` draws an `OverlayFrame` with the generated `ui.vert.msl` and `ui.frag.msl` in the video render pass, after the video. It owns the pipeline, the sampler, the two single-channel atlas textures and a ring of three vertex buffers. The vertex buffer binds at slot 1 because the vertex shader's viewport uniform uses slot 0; the blend is premultiplied alpha, like the SDL_GPU pipeline.

- An atlas texture is created when an update names a different size and needs a whole-atlas update first, as in `GpuOverlayRenderer`.
- An image update creates a new RGBA8 texture and fills it with `replaceRegion`, so it never rewrites a texture a command buffer may still read. A release drops the presenter's reference, and a command buffer that sampled the texture keeps it until it completes.
- A rectangle update to an existing atlas waits for the command buffers in flight, because the textures are shared and the GPU might still be reading them. Frames without an atlas update never wait.
- The ring has three slots and a present waits until fewer than three command buffers are in flight, so the buffer a present writes belongs to a command buffer that has finished.
- Replacing the source waits for the queue and drops the renderer, which releases its textures, buffers, libraries and pipeline. `MetalResourceCounters` counts them, so the golden suite checks that removing the UI returns the count to its starting value.

### Core Video import in the Metal presenter

`CoreVideoSurface` is an imported kind on the Metal presenter, so `ResolveSurfacePath` returns `imported` for it and
the sink hands the opaque frame over untouched. The presenter owns one `CVMetalTextureCache`, created with the
device.

| Step | Behaviour |
|------|-----------|
| Import | A surface whose buffer has an `IOSurface` gets one `CVMetalTexture` per plane from the cache: `R8Unorm` and `RG8Unorm` for NV12, `R16Unorm` and `RG16Unorm` for P010, at each plane's own size. The textures are views of the buffer's `IOSurface` and nothing is copied. The conversion pass, `ConversionParams` and the sample scale for P010 are the ones the CPU frames use. |
| Ownership | The bound frame holds the frame's storage and every `CVMetalTexture`. A command buffer that samples the frame holds the same references until its completion handler runs, so the next frame can replace the bound one while the GPU still reads it. |
| Flush | The cache is flushed when the offscreen target is resized and when the presenter is destroyed, after the queue has drained. |
| No `IOSurface` | The presenter maps the surface itself, uploads the planes as it does for a CPU frame and releases the mapping before `Present` returns. It is not counted as `mapped` by the sink, which only sees an imported kind. |

`MetalPresenter::BoundPlanes()` reports, for the bound frame, the `IOSurface` and plane index of each texture and its
size. The golden suite compares them with the pixel buffer's own `IOSurface`.

#### Measured cost

`metal_import_benchmark` (not part of CTest) presents rotating pools of six pixel buffers to a 1920 x 1080 offscreen
target and waits for the GPU every 16 frames. Mapped frames take the path a presenter without the import takes:
`PrepareFrameForPresenter` locks and maps the buffer, and `replaceRegion` uploads each plane. Figures are wall time per
frame, the median of three runs of a release build on an Apple M5 Max under macOS 27.2, while other builds shared the
machine.

| Frame | Imported | Mapped |
|-------|----------|--------|
| NV12, 1920 x 1080 | 89 us | 267 us |
| P010, 1920 x 1080 | 68 us | 550 us |
| NV12, 3840 x 2160 | 100 us | 1,259 us |
| P010, 3840 x 2160 | 93 us | 1,695 us |

The imported path's cost does not depend on the frame size, which is the evidence that nothing is copied. The mapped
path grows with the bytes it moves. Run it with `build/release/test/penumbra_desktop/metal_import_benchmark`.

#### Decoded frames on a window

`VideoToolboxWindowTest.DecodedSurfacesReachTheDisplay` opens a window on the Metal presenter and presents frames
from the `videotoolbox.h264` decoder. For each frame, it checks that the two bound textures are views of planes 0
and 1 of the decoded buffer's `IOSurface`. It also checks that each present record carries the frame's presentation
time and a non-empty video rectangle, and that display feedback includes a real display time for at least one
submitted drawable. The test records the frame size, the imported and displayed frame counts, and the median
duration of the present call.

`HevcMainSurfacesReachTheDisplay` and `HevcMain10SurfacesReachTheDisplay` apply the same window checks to
the repository's HEVC fixtures. Main must produce NV12 and Main 10 must produce P010. `Av1MainSurfacesReachTheDisplay`
checks the 8-bit AV1 Main fixture and requires NV12. `Av1Main10SurfacesReachTheDisplay` checks the 10-bit AV1 Main
fixture and requires P010. A VideoToolbox capability probe gates these tests. They require the Metal presenter to
import every decoded frame and check that both textures share the decoder's surface.
The test executable queries [the hardware decoder property][videotoolbox-hardware-property] on each decompression
session created during decode. It requires at least one observed session and a true value from every session.
The HEVC and AV1 fixtures each used one hardware session on an Apple M5 Max with macOS 27.2. The Metal presenter
imported all 24 frames per fixture.

The offscreen Metal comparison also verifies hardware session use and checks both imported textures against the
original decoder surface before comparing each rendered frame with the software decode. Headless `lux-cli` runs
the same H.264, HEVC and AV1 fixtures, including the two 10-bit clips, and verifies that the chosen hardware
decoder completes playback through the mapped surface path.

[videotoolbox-hardware-property]: https://developer.apple.com/documentation/videotoolbox/kvtdecompressionpropertykey_usinghardwareacceleratedvideodecoder

`LUX_DECODE_SPIKE_FIXTURE` accepts the absolute path of an H.264 file, so the same test runs on larger clips. These
figures come from a debug build on an Apple M5 Max under macOS 27.2, with other builds sharing the machine. The
inputs are two-second `testsrc2` clips encoded with `libx264`. The timings measure the import and present path.

| Clip | Frames imported | Frames shown | Median present call, in microseconds |
|------|-----------------|--------------|---------------------|
| 160 x 96, the repository fixture | 24 | 19 | 178 |
| 1920 x 1080, 60 frames per second | 120 | 115 | 146 |
| 3840 x 2160, 30 frames per second | 60 | 57 | 151 |

The median present calls at 2160p and 1080p are within five microseconds of each other, consistent with the pooled-buffer
figures. The frames shown column counts positive display feedback observed by the end of the two-second drain after the
last submission. These results confirm the native presenter decision for macOS and cover its portion of #328. The
Linux spike remains #917.

## Choosing a presenter

`DesktopPortOptions::presenter_preference` (default `kAuto`) is the only way to choose; there is no settings key. When the port creates the video sink for an attached window, `CreateDesktopPresenter` fills a `PresenterEnvironment` (platform, window or offscreen, and whether `CheckMetalAvailable` finds a Metal device) and `SelectPresenterBackend` takes the preference and those facts. If the Metal presenter cannot be created even though it was chosen, the factory falls back to SDL_GPU and marks the preference as not honoured. The port logs one warning per port with the reason whenever the preference is not honoured.

`DesktopWindowControl::GetPresenterStatistics` returns the choice and its reason, the capabilities, the presenter's `PresenterStats`, the target size, the video rectangle and the pixel density of the window's presenter. The capabilities' `backend` is `metal` for the native presenter and `sdl_gpu:<driver>` (for example `sdl_gpu:vulkan`) for SDL_GPU, so the two never share a name on macOS.

The headless capture sink in the port still creates the SDL_GPU presenter, because it reads the offscreen target back through `GpuPresenter`.

| Preference | Target | Result |
|------------|--------|--------|
| `kAuto` | A window on macOS with Metal available | Metal |
| `kAuto` | A window elsewhere, or Metal unavailable | SDL_GPU, with the reason |
| `kAuto` | Offscreen | SDL_GPU, so that every platform and CI render alike |
| `kSdlGpu` | Any | SDL_GPU |
| `kNative` | macOS with Metal available, window or offscreen | Metal |
| `kNative` | Anything else | SDL_GPU, marked as a preference that was not honoured |

## Tests

| Target | Covers |
|--------|--------|
| `penumbra_desktop_presenter_test` | The path table and the hardware rule, frame preparation and its lifetimes, the sink's three surface outcomes, the feedback queue, the clock bridge, overlay validation, presenter selection, and the conformance suite on the model presenter in both drive modes. No GPU. |
| `penumbra_desktop_golden_test` | The same conformance suite on the SDL_GPU presenter, next to the golden frames. On macOS it also runs the suite on the Metal presenter, and every colour-bar, detailed-frame, chroma-siting, aspect-ratio, letterbox, bounds, scaling-filter, opaque-surface, accounting and resize case runs once per presenter with the same references and tolerances. `metal_presenter_test.cc` adds the Metal cases: padded rows, bounds outside the target, a rapid burst of different frames, the bound on live plane sets, draining on destruction, and surface ownership. |
| `metal_core_video_test.cc` (in `penumbra_desktop_golden_test`) | macOS only. The imported plane textures are the buffer's own `IOSurface` planes, for NV12 and P010 in both ranges; a buffer without an `IOSurface` renders through the presenter's own mapping; imported and CPU frames follow each other; a replaced frame is released once the GPU is done; the pixel buffer's retain count returns to its starting value when the presenter is destroyed; a burst of pooled buffers keeps the live textures bounded; and the sink reports `imported_frames` on Metal and `mapped_frames` on SDL_GPU for the same frames. `video_golden_test.cc` renders colour bars (BT.601 and BT.709, limited and full range) and the detailed frame from Core Video buffers and compares them with the references and with the CPU path. The presenter conformance suite also runs with imported surfaces. |
| `desktop_ui_golden_test` | The desktop UI goldens, the caption goldens and the input tests run once per presenter (`SdlGpu` and, on macOS, `Metal`) with the same references. `presenter_window_test.cc` opens a real window through the port: backend per preference (and that SDL_GPU does not claim a Metal window), offscreen selection, the warning for a preference that is not honoured (non-macOS only), resizing, display-scale events and fullscreen keeping the picture fitted, and a 45-frame clip presented without a dropped frame. |
| `refresh_sequencer_test.cc` (in `penumbra_desktop_presenter_test`) | The state table with a fake link: arming, pausing, continuous and single demand, a request made while open, skipped refreshes, spurious fires. A sink test shows that a display-link sink takes no frame outside a refresh. |
| `metal_window_test.cc` (in `penumbra_desktop_golden_test`) | macOS only, with a real window and link. The conformance suite on the windowed presenter through a harness that pumps SDL events until the link fires and runs `Present` inside the update; the capabilities; a presenter that is idle receives nothing; a single request opens one refresh and a request made inside a refresh arms the next; continuous demand until it drops, with `refresh_link_running` following it; a ten-second run at the display's rate in which presented times advance in multiples of the refresh interval within one millisecond (of half the interval on a display with variable refresh, which presents on a finer grid) and no refresh is abandoned; the rate-match plan for 24 fps. Tests skip when the display link never fires, and fail instead under `LUX_REQUIRE_GPU=1`. A hidden window is throttled by the system, so the harness keeps its window on top. |
| `desktop_ui_golden_test`, `DesktopWindowDisplayLinkTest` | macOS only. The window with the Metal presenter: a still window draws once and then sleeps, an event asks for exactly one more refresh, and playing keeps the link running until it pauses. If playback falls short of 20 refreshes, the test still fails when the link was paused, and skips with the counts when the link was running but the window server had stopped showing or discarding frames for a quiet second, so it held every drawable. |
| `penumbra_desktop_core_video_test` | macOS only. `CoreVideoSurface` on NV12 and P010 buffers in both ranges: layout, strides, retain and lock balance in every release order, rejected formats, and the mapped path rendering the same pixels as the CPU frame, with padded rows. |
