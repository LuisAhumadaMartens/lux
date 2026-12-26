# Desktop video output

[ADR-0030](../adr/0030-desktop-graphics-audio-and-ui-renderer.md) puts the desktop port's video on SDL3 and SDL_GPU
(Metal on macOS, Vulkan on Linux). This page describes what #68 builds: the SDL_GPU presenter behind a narrow
presenter interface, the YUV conversion shaders, the geometry, the timing hooks and the tests. Everything lives in
`penumbra/desktop/`; no SDL header reaches Umbra or the Penumbra interface, and none of it changes
`penumbra::kApiVersion`.

## Layout

| Path | Contents |
|------|----------|
| `penumbra/desktop/internal_include/penumbra/desktop/video/presenter.h` | The presenter interface: `Presenter`, `PresentRequest`, `PresenterStats`, `PresenterCapabilities`, `PresenterObserver`, `RefreshRate`, `GpuSurfaceHandle`. It has no SDL types. |
| `.../gpu_presenter.h`, `video/gpu_presenter.cc` | `GpuPresenter`, the SDL_GPU implementation, with the resource counters used by the leak tests. |
| `.../color_conversion.h` | `ComputeConversionParams`: matrix, range, bit depth and chroma siting as the shader's uniform block. |
| `.../plane_layout.h` | Plane textures of each CPU format (I420, NV12, P010). |
| `.../video_geometry.h` | Display aspect ratio from the sample aspect ratio, letterboxing and pixel density. |
| `.../video_sink.h` | `DesktopVideoSink`, the `VideoSink` implementation that pulls `TakeDueFrame` once per refresh. |
| `.../sdl_session.h` | RAII for SDL's video subsystem and the window. |
| `video/shaders/*.hlsl` | HLSL sources. |
| `video/shaders/generated/` | Generated SPIR-V (`.spv`) and MSL (`.msl`), embedded into the port by CMake. |

## Presenter boundary

`Presenter` is the interface a native Metal or Vulkan presenter would replace. It accepts, for each refresh, a
`PresentRequest` with an optional new frame (CPU planes or a `PixelFormat::kOpaque` GPU surface), the sample aspect
ratio and the bounds inside the target. A request without a frame repeats the last frame. It reports the display's
refresh rate, a `PresenterStats` snapshot, its capabilities and, through `PresenterObserver`, refresh-rate changes
and a `PresentRecord` for every refresh.

`GpuPresenter` has two targets. With a window it claims the window, sets the `SDR` composition and always the
`VSYNC` present mode; `MAILBOX` and `IMMEDIATE` are never used, and there is no `render.video.vsync` key. Without a
window it renders into an offscreen texture whose pixel size is the logical size times the pixel density, and
`ReadbackTarget()` downloads it with `SDL_DownloadFromGPUTexture`. CI uses this path for golden frames.
`frames_in_flight` defaults to 1, the minimum; #93 measures whether one holds at 144 Hz and above.

## Colour conversion

Each plane is uploaded as its own texture (`R8`, `R8G8`, `R16` or `R16G16`) through a transfer buffer, and one
fragment shader converts. For a texture sample `s`, the shader computes `yuv = s * scale + bias` and then
`rgb = M * yuv`:

- `scale` and `bias` come from the range and the bit depth. Limited range maps codes 16 to 235 (luma) and 16 to 240
  (chroma) to 0 to 1, scaled by `2^(depth-8)`; full range uses the whole code range. P010 keeps its 10 bits in the
  high bits of an `R16` sample, so its sample-to-code factor is `65535/64`.
- `M` follows from the luma weights of BT.601, BT.709 or BT.2020 non-constant luminance. The matrix comes from the
  stream's H.273 `matrix` code (1, 5, 6 and 9). Any other code, including 2 (unspecified), picks BT.709 from 1280 x 720
  upwards and BT.601 below it.
- Chroma is upsampled bilinearly with its siting. `ColorSpace` gained `ChromaSiting` (`kUnspecified`, `kLeft`,
  `kCenter`, `kTopLeft`); `kUnspecified` is treated as `kLeft`, the MPEG-2 and H.264 default.
- The output is the swapchain's encoded `SDR` values. SDR streams need no transfer-function conversion; PQ and HLG
  streams go to an `HDR10_ST2084` or `HDR_EXTENDED_LINEAR` swapchain or take the tone-mapping shader, as described in
  [HDR output and tone mapping](#hdr-output-and-tone-mapping).

The luma plane is sampled with `render.video.scaling_filter` (`linear` or `nearest`); chroma is always bilinear.

## HDR output and tone mapping

`tone_mapping.h` holds the CPU reference for HDR output (#261), and `GpuPresenter` renders PQ and HLG frames on
the GPU against it: as HDR10 on a window that supports the `HDR10_ST2084` swapchain composition, as extended-linear
light on a window that supports `HDR_EXTENDED_LINEAR` but not HDR10, and tone-mapped to SDR everywhere else.

- `ClassifyTransfer` reads the stream's H.273 `transfer` code: 16 is PQ (SMPTE ST 2084), 18 is HLG, and every other
  code is SDR.
- `ChooseHdrOutput` picks the output path. SDR streams stay SDR. With `HdrOutputMode::kSdr`, PQ and HLG are tone-mapped.
  Otherwise PQ and HLG use the `HDR10_ST2084` swapchain composition where the window supports it, then
  `HDR_EXTENDED_LINEAR`, and are tone-mapped where it supports neither.
- `SourceRange` gives the content's luminance range: for PQ, the black of the mastering display and the
  `MaxCLL` peak, or the mastering peak without one, or 1000 cd/m² without either; for HLG, 0 to 1000 cd/m².
- `ToneMapToSdr` turns a PQ or HLG signal into display light, maps BT.2020 to BT.709 and clips negative values, and
  compresses the brightest channel with the ITU-R BT.2390 EETF, or clips it with `ToneMappingAlgorithm::kClip`. All
  three channels are scaled by the same factor, so a colour keeps its hue. The result is linear light relative to the
  SDR peak, which is the BT.2408 reference white of 203 cd/m² by default.
- HLG is rendered with the BT.2100 OOTF for a 1000 cd/m² display, a system gamma of 1.2, which places the BT.2408
  reference white, a 75% signal, at 203 cd/m².
- `EncodeHdr10` gives the HDR10 signal: a PQ signal unchanged, and an HLG signal through the same OOTF, kept in
  BT.2020 and encoded with PQ. `UiColorToHdr10` gives the HDR10 signal of an interface colour: the sRGB curve
  decoded with its sign (`ExtendedSrgbToLinear`), so a colour of a wider palette keeps its channels outside 0 to 1
  ([overlay gamut](desktop-presenters.md#overlay-gamut)), BT.709 mapped to BT.2020 and white placed at the 203 cd/m²
  reference white.
- `EncodeExtendedLinear` gives the extended-linear value: display light from the PQ curve or the same HLG OOTF,
  mapped to BT.709 without clipping, so wide-gamut colours keep their negative components, and scaled so that the
  203 cd/m² reference white lands on the window's SDR white level. When the screen reports its HDR headroom, the
  brightest channel first goes through the same EETF, or is clipped with `ToneMappingAlgorithm::kClip`, to a peak of
  203 cd/m² times the headroom (`ExtendedLinearPeakNits`), and all three channels are scaled by the same ratio, so
  highlights roll off on the screen rather than clipping there and the hue is kept. Without a headroom, the peak is
  10,000 cd/m² and nothing is changed. `UiColorToExtendedLinear` decodes an interface colour's sRGB curve in the same way
  and places its white on the same SDR white level.

For each frame, `GpuPresenter` classifies the transfer code. For PQ and HLG it draws with `yuv_tone_map.frag`
in place of `yuv_to_rgb.frag`: the same YUV to RGB conversion, then the steps of `ToneMapToSdr`, then BT.1886
encoding (a 2.4 power) for the SDR target. `ComputeToneMapParams` fills the shader's second uniform block: the
transfer, whether to clip, the target peak, and the EETF's source range in PQ and knee. The source range comes from
the stream's `HdrStaticMetadata`, which `DesktopVideoSink` passes to the presenter in each `PresentRequest`, so a
stream's `MaxCLL` or mastering display sets the curve. The `video.hdr.mode` and `video.tone_mapping.algorithm`
settings arrive as `DisplaySettings::hdr_output` and `tone_mapping` ([display settings](port-contract.md#display-settings)),
and the sink copies them into every `PresentRequest`. The native Metal presenter makes the same choice with the same
Metal source of `yuv_tone_map.frag` and the same uniform block, for uploaded and imported CoreVideo frames alike.

Before each refresh, `GpuPresenter` runs `ChooseHdrOutput` for the frame it is about to draw and the request's
`hdr_output`. When the answer is HDR10, it waits for the swapchain and switches it to the `HDR10_ST2084` composition,
a 10-bit BT.2020 PQ target; when the answer is extended-linear, it switches to `HDR_EXTENDED_LINEAR`, a half-float
BT.709 linear target; when the answer is SDR or tone-mapped, it switches back to `SDR`. The composition
changes only when the answer does, so a stream that stays HDR or SDR keeps its swapchain. If the window refuses the
HDR10 or extended-linear composition, the presenter stops offering that composition and falls back to the next
path. HDR10 requires support for a sampleable half-float render target. A frame without overlays goes directly to
the HDR10 target. `yuv_to_rgb.frag` preserves the video signal for PQ and `yuv_tone_map.frag` applies the OOTF
and encodes PQ for HLG.

When a frame has overlays, `yuv_tone_map.frag` writes linear BT.2020 light in cd/m² into the half-float target.
`ui.frag` converts overlay colours from sRGB to linear BT.2020 at the 203 cd/m² reference white, then
premultiplies them by opacity and coverage. The GPU blends into the linear target. Finally,
`hdr10_encode.frag` encodes the composite to PQ for the HDR10 target.

On an extended-linear target, 1.0 is the window's SDR white, which the presenter reads from
`SDL_PROP_WINDOW_SDR_WHITE_LEVEL_FLOAT`: the SDR white level of scRGB on Windows, which follows the system's SDR
brightness, and 1.0 for EDR on Apple platforms. PQ and HLG frames both take `yuv_tone_map.frag` with
`ComputeExtendedLinearParams`, which tells the shader to stop after display light, map BT.2020 to BT.709 without
clipping, run the EETF on the brightest channel towards the screen's peak and scale by the SDR white level over
203 cd/m². The headroom comes from `SDL_PROP_WINDOW_HDR_HEADROOM_FLOAT`, the screen's peak over its SDR white, and
the source range from the stream's `HdrStaticMetadata`, as for the SDR tone map. The overlay takes the steps of `UiColorToExtendedLinear`,
so the reference white again lands on the same value for video and interface, and blending happens in linear light.

`PresenterCapabilities::hdr10_output` and `extended_linear_output` report whether the window, or the offscreen
target, offers each composition. The window's answers come from `SDL_WindowSupportsGPUSwapchainComposition` and,
with the SDR white level and the HDR headroom, are read again whenever the display state is, including
`SDL_EVENT_WINDOW_HDR_STATE_CHANGED`, so moving the window between screens or turning HDR on or off changes them.
An offscreen presenter offers HDR10 only with `GpuPresenterOptions::offscreen_hdr10` and a device that renders to
`R10G10B10A2_UNORM`; `ReadbackTarget` then scales the 10-bit values to 8 bits. It offers extended-linear light only
with `offscreen_extended_linear` and a device that renders to `R16G16B16A16_FLOAT`, with the SDR white level taken
from `offscreen_sdr_white_level` and the headroom from `offscreen_hdr_headroom`; `ReadbackLinearTarget` returns the half-float values as floats, and
`ReadbackTarget` clamps them to 0 to 1 before scaling them to 8 bits.

`penumbra_desktop_tone_mapping_test` checks the PQ and HLG curves and the BT.2020 to BT.709 matrix against their
published values, the shape of the EETF (unchanged below its knee, monotonic, never brighter than its input, the
content peak on the target peak), the hue of tone-mapped colours, BT.1886 encoding, the HDR10 and extended-linear
encodings of PQ, HLG and interface colours, the roll-off of highlights to the screen's HDR headroom, and the shader
parameters.

## GPU surfaces

`PixelFormat::kOpaque` frames are designed in. By convention, the `storage` of an opaque frame in the desktop port
points at a `GpuSurfaceHandle` (build it with `MakeOpaqueStorage`), whose `Kind()` selects an import path. The
SDL_GPU presenter imports one kind, `kTexturePlanes`, which wraps textures its own device created
(`CreateTestSurface`), and the same conversion shader runs on them. SDL_GPU cannot wrap a platform texture, so the
Core Video and DRM PRIME kinds are imported by a native presenter or mapped and uploaded here:
[desktop presenters](desktop-presenters.md) has the outcome of the zero-copy verification and the rules.

## Geometry

The display aspect ratio is `width * SAR.num : height * SAR.den`. The video is fitted inside the bounds with
letterboxing or pillarboxing, centred, and drawn with a viewport and scissor so that the rest of the target stays
black. The `OutputBounds` of `VideoSink::SetBounds` are in target pixels, and empty bounds mean the whole target.

`PresentRequest::fit` (`VideoFit`, from `DisplaySettings::fit`) changes how the picture sits in that box.
`PlaceVideoInTarget` returns two rectangles. The `picture` is where the whole frame is drawn: inside the box for
`kContain`, the box for `kStretch`, and for `kCover` the smallest rectangle of the display aspect ratio that covers
the box, centred, so it can reach outside the box. The `visible` part is the picture clipped to the box. The viewport
is the picture, the scissor is the visible part clipped to the target, and the presenters report the visible part as
`PresentRecord::video_rect` and `WindowPresenter::VideoRect`. The desktop UI lays captions out in that rectangle, so
under `kCover` it is the box and a caption never leaves it.

`PresentRequest::fill` (`VideoFill`, from `DisplaySettings::fill`) is what shows where the picture does not. The
presenters clear the target to `fill.colour` at the start of the video pass, in the same pass that draws the picture,
so the letterbox of `kContain` and the pillars of a narrow box show the colour and a frame that covers the box
overwrites it. Both the SDL_GPU and the Metal presenter honour the alpha of the colour on an offscreen target.
`kAmbient` draws [ambient fill](#ambient-fill) over that colour.
Every presenter declares `PresenterCapabilities::frame_sampling`, which is `kEveryFrame` because each one composites
the picture itself, and `DesktopVideoSink::GetFrameSampling` returns it.
With a window, the pixel size comes from the swapchain texture, so HiDPI follows the window's pixel density.
`GpuPresenter::HandleEvent` re-reads the density and the refresh rate on `SDL_EVENT_WINDOW_DISPLAY_CHANGED`,
`SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED` and the pixel-size and scale events.

`DesktopVideoSink::GetDisplayBox` reports the display box for adaptation: the bounds of `SetBounds` when the host set
them, and otherwise the size of the presenter's target in drawable pixels, not points. Both presenters publish that
size in an atomic when the window, its backing scale or the swapchain changes, so the answer is correct on the
control sequence without touching the GPU thread. A presenter without a target, and a headless sink that was not
created with a display size, report zero by zero. `DesktopPortOptions::headless_display` is that size for a headless
port and `lux-cli --display-size` sets it.

## Ambient fill

With `VideoFillMode::kAmbient`, both presenters draw a copy of the current picture that covers the output box, behind
the picture ([ADR-0070](../adr/0070-size-the-player-from-a-preferred-aspect-ratio-and-fill-the-frame-through-bounded-filter-stacks.md),
"Fill"). The copy is sampled on the GPU with the video pipelines into a working image whose longer side is at most 256
pixels (`AmbientWorkingSize`), tone-mapped to SDR, and scaled back up with linear filtering. The composite uses the
overlay shaders, so on an HDR target it lands at SDR reference white and never above it. The pass is skipped when the
picture covers the box. The Metal presenter adds up the GPU time of its completed presentations
(`CompletedGpuTimeNs`), which the [ambient fill budget](performance-budgets.md#ambient-fill-gpu-time) measures.

The theme's [filter stack](port-contract.md) is applied to the copy when it is sampled, never to the picture, so it
costs nothing between samples. `PlanAmbientFilter` turns the stack into passes that both presenters run with one
fragment shader, `ambient_filter.frag`:

1. The blur's standard deviation is converted from box pixels to working pixels on each axis. While it is above four
   texels, the image is halved with linear filtering. A horizontal and a vertical Gaussian pass then blur it, with
   the edge texels repeated. A deviation below a quarter of a texel is not drawn.
2. One colour pass at the working size runs the operations in list order, and lays a translucent result over the fill
   colour, so that two samples cross-fade without the colour showing through twice.

Every intermediate fits within the working image. A stack without a blur or an operation adds no pass. A new stack,
or a new fill colour under a stack, samples the current picture again and cross-fades to it, also while paused.

### Registered effects

A stack can name a registered effect in place of its operations
([ADR-0083](../adr/0083-register-native-video-effects-per-renderer-and-draw-them-as-the-final-pass.md)). The app
registers the effect with its window, and the interface is `experimental`:

```cpp
#include "lux/desktop_ui/desktop_window.h"

const lux::desktop_ui::VideoEffectStatus status =
    window->RegisterVideoEffect({.name = "com.example.effect.duotone",
                                 .parameters = {{.name = "strength", .value = 1.0F}},
                                 .blur = true,
                                 .passes = 1,
                                 .spirv = duotone_spirv,
                                 .msl = duotone_msl});
```

The window copies the code and gives its effects to each presenter that attaches. A theme then names the effect, and
its fallback is what every other renderer draws:

```json
"ambient": [
  {
    "op": "effect",
    "name": "com.example.effect.duotone",
    "parameters": { "strength": 0.6 },
    "fallback": [{ "op": "blur", "radius_percent": 6 }, { "op": "saturate", "amount": 0.4 }]
  }
]
```

The effect is one fragment shader, written in HLSL and compiled in the app's build to SPIR-V and to Metal Shading
Language source, as SDL_shadercross does for the shaders of this repository. The entry point is `main` in SPIR-V and
`main0` in the Metal source. The shader declares the resources of the built-in pass:

```hlsl
Texture2D<float4> source_image : register(t0, space2);
SamplerState source_sampler : register(s0, space2);

cbuffer VideoEffectParams : register(b0, space3) {
  float4 extent;
  float4 backdrop;
  float4 parameters[4];
};

struct PixelInput {
  float4 position : SV_Position;
  float2 uv : TEXCOORD0;
};

float4 main(PixelInput input) : SV_Target0 {
  float4 pixel = source_image.SampleLevel(source_sampler, input.uv, 0.0);
  return float4(lerp(pixel.rgb, pixel.bgr, parameters[0].x), pixel.a);
}
```

| Input | Value |
|-------|-------|
| `source_image` | The working image: the sampled picture, after the leading blur of the stack when the effect set `blur`. The sampler is linear and clamps at the edges. |
| `input.uv` | The position in the working image, from 0 to 1. `input.position.xy` is the same position in pixels. |
| `extent` | The width and height of the working image in pixels, then their reciprocals. |
| `backdrop` | The fill colour, non-linear sRGB with straight alpha. |
| `parameters` | The declared parameters in declaration order: parameter `i` is component `i % 4` of `parameters[i / 4]`. A value the theme sets replaces the declared value, and unused slots are zero. |

The shader returns the finished pixel of the working image: a non-linear sRGB colour with straight alpha. The result is
stored as returned, so a shader that returns a translucent colour lays it over `backdrop` itself, as the built-in
pass does. `penumbra/desktop/video/shaders/sample_effect.frag.hlsl` is a complete effect that the tests register.

`PlanAmbientFilter` draws the effect as the last pass in place of the colour pass. The halving and blur passes run
before it only when the effect set `blur`, with the `radius_percent` at the head of the fallback. The effect adds no
other pass and no larger image. The stack's fallback draws instead, with its own blur and operations, when:

- no effect of that name is registered with the window, or `RegisterVideoEffect` refused it, which includes an effect
  that asks for more than one final pass;
- the theme sets a parameter that the registration does not declare;
- the shader does not build on the presenter's backend, or the registration has no code for it. The presenter
  tries once for each registration.

Registering an effect samples the current picture again and cross-fades to it, also while paused.

`AmbientFill` decides what each presentation does, from the request, a clock and the system's conditions:

- A new sample is taken at most every 100 ms and cross-fades from the last one over 100 ms. The first sample fades in
  from the solid colour over 200 ms. A paused picture is not sampled again, and on the Metal display link the presenter
  asks for single refreshes until the fade has finished.
- Reduced motion, reduced transparency, increased contrast, low memory, power saving and a serious or critical
  thermal state draw the solid colour on the next presentation and discard the cached images. The presenter reads them
  from the system where it can. macOS reports all of them, Windows reports low memory and battery saver, and Linux
  reports only an ACPI platform profile of `low-power`
  ([playback pressure](desktop-ui.md#window-and-driver)).
- Each `DesktopVideoSink` presents as its own `PresentRequest::source`. A new source discards everything, and nothing
  is sampled before that source has presented a frame of its own, so the last picture of one load never fills the next.
- The load is drawn solid from then on when a video frame is late while the pass runs, or when sampling fails. A frame
  counts as late when the media time between two presented frames skips between one and four frames, or when the
  Metal display-link presenter submits after its deadline. Variable frame rate content can trip the first rule, which
  errs towards the solid colour.

The player sends `kSolid` in place of `kAmbient` under reduced motion or the high-contrast context of the UI, when
`ui.motion.reduce` is `always`, and under the low-memory profile. `ui.motion.reduce` set to `never` does not override
the macOS reduced-motion preference for this decoration. The reference player sends `kSolid` for every stream that
declares an encryption scheme, and a [protected picture](#protected-pictures) is drawn solid whatever the mode.

## Protected pictures

[ADR-0070](../adr/0070-size-the-player-from-a-preferred-aspect-ratio-and-fill-the-frame-through-bounded-filter-stacks.md#fill)
never reads protected content for decoration. On desktop the pipeline decrypts ClearKey samples itself and gives the
port clear streams, so no stream declares an encryption scheme. The mark therefore travels with the samples and stays
with the pictures decoded from them:

1. `PlaybackStateMachine::DecryptSamples` sets `EncodedSample::protected_content` on every sample that reaches it
   with encryption information, and on every sample after the first of those until the next load, on the control
   sequence and before the write to the port. The mark stays on the sample after it is decrypted
   ([port contract](port-contract.md#frame-sampling)). A port player that the pipeline creates in the middle of a
   protected load, after a change it could not make in place or a platform failure, is therefore marked by the first
   sample it is given, also when it resumes in a clear period.
2. The reference player marks the frame queue of every video track in the `WriteSamples` call that carries the first
   marked sample, before the sample reaches a decoder, so no frame of it can be queued unmarked. The queue keeps the
   mark for as long as it lives. A flush does not clear it, and neither does a `Stop` that fails: when an audio sink
   refuses to stop, the player and its video sink stay as they were, with frames still queued, and the queue still
   answers `HoldsProtectedFrames`.
3. `DesktopVideoSink` asks the queue after it takes the due frame, in the same call and before it presents, and
   once more when it stops, and keeps the answer for as long as it lives. Asking after the take means a mark that
   is set while the frame is taken still covers that frame. The sink sets `PresentRequest::protected_content` on
   every request from then on. A sink belongs to one port player, and a player to one load, so the mark of a sink
   never comes off. A sink that outlives its load, because its player could not stop at once, is marked whether or
   not it presented a frame before the next load began.
4. `AmbientFill` records the mark for the presenting source, and both presenters ask it before they sample. A marked
   source gets the solid fill and the solid fallback of each glass surface, the cached images are discarded on that
   presentation, and the picture is not drawn into any other image. A request without the mark does not clear it.
   The next source starts unmarked and samples nothing before it has presented a frame of its own.

The window adds what the queue cannot know. `PlaybackStateMachine::HoldsProtectedSamples()` turns true with the first
marked sample and lasts until the next load, and the player answers `ShowsProtectedContent` for the content pipeline
and the ad pipeline together. The desktop window passes that answer to `PresentDesktopWindowFrame` for each
presentation, and the sink keeps it like the mark of its queue. This is what draws a clear creative solid while it
plays inside a protected load. It is a second source of the mark and never the only one: the answer follows the load
that Umbra is on, and the frames in a queue can be older than that.

The mark follows samples that reach the pipeline encrypted, which is what Encrypted Media Extensions call protected
and what the [web player](web-player-element.md) checks. HLS `AES-128` and `SAMPLE-AES` with a key from the playlist
are decrypted inside the source and carry no mark, on desktop as in a browser. A load with a clear lead is sampled
until its first encrypted sample is held.

`PresenterStats::picture_samples` counts each time a presenter draws the picture into an ambient or glass image.
It does not move while a protected picture is presented, which is how the tests check the rule from end to end.

## Glass surfaces

A theme surface of kind `glass` reaches the presenters as an `OverlayGlass` in the `OverlayFrame`, at most
`kMaxOverlayGlass` of them. Its three layers are ranges of the overlay's own vertices, which no batch draws:

| Layer | Vertices | Drawn |
|-------|----------|-------|
| `backdrop` | The surface as an image quad whose texture coordinates run across `box`. | With the filtered image, at the opacity of the controls. |
| `tint` | The surface as a box in the tint colour; empty without a tint. | Over the backdrop. |
| `fallback` | The surface as a box in the fallback colour. | In place of the other two. |

`box` is the part of the target that the backdrop image holds: the bounds of the surface on the target, in pixels.
`scissor` clips all three layers, and the surface also carries its [filter stack](port-contract.md#filter-stacks) and
the opacity of the controls. Both presenters draw the layers after the picture and the ambient fill and before the
batches of the overlay.

The [desktop UI](desktop-ui.md) builds the layers where it builds every other quad, so they take the motion of their
region. A surface that an animation turns or scales is drawn in its own shape: the bounds are only what is sampled,
and the pixels of the bounds outside the surface keep the picture. The tint and the fallback are the box that a
solid surface of the same area and colour would be, vertex for vertex, and the presenter draws them through the
overlay's pipeline. A fallback that the presenter chooses is therefore the pixel that the UI paints when glass is
off, in the same colour on a wide-gamut or HDR target, where a colour of the theme can lie outside sRGB.

For each surface the presenter composes what lies under the box (the fill colour, the ambient copy where one is drawn
and the picture) into a working image of at most 256 pixels on its longer side, then runs the passes of
`PlanAmbientFilter` over it. It does so on every presentation, so the glass follows the picture, and each surface
keeps its own images. An `opacity` operation is not a pass: it lets the unfiltered picture through the filtered one.
The backdrop holds no captions or controls.

A surface takes its fallback layer, and its images are released, on the first presentation where any of these holds:

- the system asks for reduced transparency or increased contrast, or reports low memory;
- there is no picture of the presenting source to sample;
- the presenting source shows a [protected picture](#protected-pictures);
- sampling fails.

A surface that is no longer in the frame releases its images too. The UI sends no glass at all, and paints the
fallback itself, while glass is off.

## Frame counts and timing hooks

`PresenterStats` carries `presented_frames` (new frames shown), `dropped_frames` (frames that failed to upload or
present), `picture_samples` ([protected pictures](#protected-pictures)), `repeated_refreshes`, `submitted_refreshes` and the acquire and submit times of the last refresh. On a
display-link presenter, `shown_refreshes` counts the refreshes the display reported as shown, `discarded_refreshes`
counts those it handed back unshown, and `refresh_link_running` says whether the link is unpaused, so a link that stalls
while the presenter believes it is running can be told apart from one the presenter paused, and the counts show whether
the display showed or discarded the drawables it had.
`DesktopVideoSink::PlaybackQuality()` exposes the first two for `getVideoPlaybackQuality()`.

ADR-0030 assigns the vsync and present timing for display resample to the desktop port. `PresentRecord` has slots
for the platform deadline, and the time a refresh reached the display arrives separately as `PresentFeedback`
([desktop presenters](desktop-presenters.md#present-feedback)); the existing acquire and submit times remain in
`SDL_GetTicksNS` units. `PresenterCapabilities::present_timing` reports the active source or its specific fallback
reason. The portable rate-match planner receives the content rate and the `off`, `seamless` or `always` policy,
both from the video sink ([display settings](port-contract.md#display-settings)), then reports an exact cadence already in use, a requested exact multiple, or why no request can be made.

SDL_GPU does not expose the `CAMetalLayer` or `MTLDrawable` it owns, so macOS cannot attach
`CAMetalDisplayLink` or a presented handler to that swapchain. It likewise does not bind `wp_presentation` for its
Wayland surface or expose X11 Present completion events. Consequently the SDL_GPU presenter keeps
`present_timing` at `kNone`, reports a platform-specific reason and leaves the cadence estimator on audio master.
On macOS 14 and later a window uses the native Metal presenter, which owns its layer and reports `kPlatform` timing
from `CAMetalDisplayLink` ([the display link](desktop-presenters.md#the-display-link-in-a-window)). The native hooks
for Wayland and X11 remain #379 follow-up work; this avoids presenting estimated timestamps as actual display times.
The frame selection itself and the clock are #90's.

## Shaders

The HLSL sources are compiled by `tools/shaders/generate.py`, which runs SDL_shadercross (HLSL to SPIR-V with DXC,
then SPIR-V to MSL with SPIRV-Cross). The outputs are generated, never edited by hand, and CMake embeds the files in
`generated/` into the port's binary, so nothing compiles shaders at run time and the build on macOS needs no
shader toolchain. `sample_effect.frag` is the exception: it is the [registered effect](#registered-effects) of the
tests, generated and checked with the others but embedded only in the test binary. The vcpkg `sdl3-shadercross` port provides the tool, and DXC does not run on macOS, so the port is
a host dependency of `x64-linux` only. On that platform the `shader_outputs_match_sources` test regenerates the
outputs and fails if they differ from the committed files. Pull requests that change the HLSL sources, the
generated files, the generator or the port run that test alone in the **Check compiled shaders** CI job, without the
`full-ci` label, and the job uploads its output as the `shaders-regenerated` artefact:

```sh
python3 tools/shaders/generate.py \
  --shadercross build/debug/vcpkg_installed/x64-linux/tools/sdl3-shadercross/shadercross \
  --library-path build/debug/vcpkg_installed/x64-linux/lib
```

DXC and SPIRV-Cross are build-only tools and are never shipped; their licence entries are in
[THIRD_PARTY.md](../../THIRD_PARTY.md).

## Dependencies

The `desktop` feature selects the vcpkg `sdl3` port with its `vulkan` feature, plus `wayland` and `x11` on Linux. The
port's stock recipe turns X11's XRandR off, so `cmake/ports/sdl3` overlays it with `SDL_X11_XRANDR=ON`
([overlay ports](../../cmake/ports/README.md)); without XRandR the X11 backend reports no refresh rate. The stock
recipe already sets `SDL_WAYLAND_LIBDECOR=OFF`. The manifest also lists `sdl3` as an explicit `host` dependency on
`x64-linux`: without it, the host copy that `sdl3-shadercross` needs for the sanitizer triplets would take the port's
default features, which build D-Bus and systemd. Linux builds need the `libx11-dev`, `libxext-dev`, `libxrandr-dev`,
`libwayland-dev`, `wayland-protocols`, `libxkbcommon-dev` and `libegl1-mesa-dev` packages (and `autoconf`, `autoconf-archive`,
`automake` and `libtool` for the ALSA audio backend, [desktop audio output](desktop-audio.md#linux-backend)), and the tests need Mesa's
lavapipe (`mesa-vulkan-drivers`, `libvulkan1`) because CI has no GPU.

## Tests

| Target | Covers |
|--------|--------|
| `penumbra_desktop_video_test` | Matrix, range and siting maths, plane layouts, display aspect ratio, letterboxing, the placement of a picture under each fit, pixel density. No GPU. |
| `penumbra_desktop_tone_mapping_test` | PQ and HLG curves, the BT.2020 and BT.709 matrices, output selection, the BT.2390 EETF, the HDR10, extended-linear and sRGB encodings and the tone-mapping shader's parameters. No GPU. |
| `penumbra_desktop_ambient_fill_test` | The working-size formula, the sample placement, the fade and sampling schedule, each fallback condition, a protected load between clear ones, a protected picture and the source after it, and late frames, with a fake clock, the filter pass plan, and the plan of a registered effect: its single final pass, the blur it may ask for, its parameter slots and each case that keeps the fallback. No GPU. |
| `penumbra_desktop_golden_test` (label `golden`) | Glass surfaces on every backend: the filtered picture and fill behind the box only, a blur across an edge, the tint, opacity, the control fade, the fallback under each condition, released images, and a protected picture: solid from its first frame, after a clear lead, without the mark on later requests, between clear loads and under an ambient fill. Colour bars in BT.601 and BT.709, limited and full range, in I420, NV12 and P010, within +/-4 of the reference RGB. Detailed frames against an independent double-precision CPU reference (max error 4, mean error 1). Chroma siting, anamorphic display aspect ratio, letterboxing, bounds, a 4:3 and a 21:9 picture in a 16:9 box under each fit against an independent placement, the visible rectangle recorded for each fit, scaling filter, opaque surfaces, counters, observer records. A 200-step resize and pixel-density stress test with resource counters. PQ and HLG bars in P010 against `ToneMapToSdr` (within +/-3), `MaxCLL` darkening the tone map, and SDR frames keeping the SDR conversion. On an offscreen HDR10 target: PQ and HLG bars against `EncodeHdr10` (within +/-3 after the 10-bit values are scaled to 8 bits), `HdrOutputMode::kSdr` still tone-mapping, an SDR frame returning the target to SDR, and overlay colours at the reference white, with the same overlay unchanged on an SDR target. On an offscreen half-float target: PQ and HLG bars against `EncodeExtendedLinear` at SDR white levels of 1.0 and 2.5, with no headroom and with a headroom of 2 under the EETF and clipping (within 1% plus 0.005), highlights held under the headroom's peak while the reference white stays put, HDR10 preferred when both are offered, `HdrOutputMode::kSdr` still tone-mapping, overlay colours at the SDR white level, and the 8-bit readback clamping. Ambient fill on every backend: the fade from the solid colour to the cropped picture, the cross-fade, a protected load, a condition and the release of its images, and on the HDR10 and half-float targets a fill no brighter than reference white. The ambient filter shader on every backend against each vector in `test/fixtures/video_filter_vectors.json`, a blurred edge, a translucent result over the fill colour, and a stack changed while paused. A registered effect on every backend: the sample effect in place of its fallback, the fallback without a registration, with a parameter the effect does not declare and with a shader that does not build, the declared parameter slots, the extent and the fill colour in the shader, the blur only for an effect that asks for it, and a registration made while paused. On macOS the native Metal presenter renders the same PQ and HLG bars, uploaded and as imported CoreVideo buffers, against `ToneMapToSdr` and within +/-1 of the SDL_GPU presenter. |
| `shader_generator.unit`, `shader_outputs_match_sources` | The generator, and the drift check on `x64-linux`. |

The GPU tests run through the same SDL_GPU code path on Metal (macOS) and on lavapipe (Linux, selected through SDL's
`offscreen` video driver). They skip when no device exists, unless `LUX_REQUIRE_GPU=1`, which CI sets on Linux.
Linux CI runs the native and sanitizer suites under Xvfb so that tests of windowed presentation also have an X11
display. Those tests still require a working GPU device.
The tolerances cover 8-bit quantisation of the encoded bars and the filtering precision of each GPU. ADR-0021 leaves
numeric image thresholds to per-case review, so these values are #68's calibration for Metal and lavapipe, not a
project-wide threshold. Leak freedom is checked by `GpuResourceCounters` (`Live()`) (every texture, transfer buffer, shader,
pipeline, sampler and fence the presenter creates is counted, and the count must return to zero) and by the ASan
legs.

## Deferred

- The frame loop that shares the window thread with the embedder's runner, the media clock and frame selection: #90.
- The developer-overlay pass of the composition order: #98. The UI and caption passes reach the presenter as an
  `OverlayFrame` ([desktop presenters](desktop-presenters.md#the-overlay)).
- The audio sink: #69, described in [desktop audio output](desktop-audio.md).
- The Wayland and X11 present timing sources and their rate-match requests: #917. macOS has both on the Metal
  presenter of [ADR-0050](../adr/0050-import-hardware-frames-in-the-presenter-and-build-the-native-metal-presenter.md),
  and `playback.display.rate_match` reaches every presenter through the
  [display settings](port-contract.md#display-settings) of the port contract.
- Hardware-decoded surfaces and their zero-copy import: #341, through the same presenter
  ([desktop presenters](desktop-presenters.md)).
- HDR10 and extended-linear output on a real HDR screen in CI, and HDR output in the Metal presenter: #261.
