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
  BT.2020 and encoded with PQ. `UiColorToHdr10` gives the HDR10 signal of an SDR interface colour: the sRGB curve
  decoded, BT.709 mapped to BT.2020 and white placed at the 203 cd/m² reference white.
- `EncodeExtendedLinear` gives the extended-linear value: display light from the PQ curve or the same HLG OOTF,
  mapped to BT.709 without clipping, so wide-gamut colours keep their negative components, and scaled so that the
  203 cd/m² reference white lands on the window's SDR white level. When the screen reports its HDR headroom, the
  brightest channel first goes through the same EETF, or is clipped with `ToneMappingAlgorithm::kClip`, to a peak of
  203 cd/m² times the headroom (`ExtendedLinearPeakNits`), and all three channels are scaled by the same ratio, so
  highlights roll off on the screen rather than clipping there and the hue is kept. Without a headroom, the peak is
  10,000 cd/m² and nothing is changed. `UiColorToExtendedLinear` decodes an interface colour's sRGB curve and places
  its white on the same SDR white level.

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
path. On an HDR10 target, PQ frames take
`yuv_to_rgb.frag` unchanged, because their signal is already the output signal, and HLG frames take
`yuv_tone_map.frag` with `ComputeHdr10Params`, which tells the shader to stop after the OOTF and encode PQ. The
interface overlay is drawn into the same target: `ui.frag` takes an output-encoding uniform and, on an HDR10 target,
converts each colour with the steps of `UiColorToHdr10` before it is premultiplied, so captions and controls sit at
the 203 cd/m² reference white rather than at the display's peak. This is the one place the reference white is applied, as
ADR-0030 asks. Blending then happens on PQ values, which is close to blending in light for the opaque and nearly
opaque shapes the interface draws.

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
With a window, the pixel size comes from the swapchain texture, so HiDPI follows the window's pixel density.
`GpuPresenter::HandleEvent` re-reads the density and the refresh rate on `SDL_EVENT_WINDOW_DISPLAY_CHANGED`,
`SDL_EVENT_DISPLAY_CURRENT_MODE_CHANGED` and the pixel-size and scale events.

`DesktopVideoSink::GetDisplayBox` reports the display box for adaptation: the bounds of `SetBounds` when the host set
them, and otherwise the size of the presenter's target in drawable pixels, not points. Both presenters publish that
size in an atomic when the window, its backing scale or the swapchain changes, so the answer is correct on the
control sequence without touching the GPU thread. A presenter without a target, and a headless sink that was not
created with a display size, report zero by zero. `DesktopPortOptions::headless_display` is that size for a headless
port and `lux-cli --display-size` sets it.

## Frame counts and timing hooks

`PresenterStats` carries `presented_frames` (new frames shown), `dropped_frames` (frames that failed to upload or
present), `repeated_refreshes`, `submitted_refreshes` and the acquire and submit times of the last refresh. On a
display-link presenter, `shown_refreshes` counts the refreshes the display reported as shown, `discarded_refreshes`
counts those it handed back unshown, and `refresh_link_running` says whether the link is unpaused, so a link that stalls
because the window server still holds every drawable can be told apart from one the presenter paused.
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
shader toolchain. The vcpkg `sdl3-shadercross` port provides the tool, and DXC does not run on macOS, so the port is
a host dependency of `x64-linux` only. On that platform the `shader_outputs_match_sources` test regenerates the
outputs and fails if they differ from the committed files:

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
| `penumbra_desktop_video_test` | Matrix, range and siting maths, plane layouts, display aspect ratio, letterboxing, pixel density. No GPU. |
| `penumbra_desktop_tone_mapping_test` | PQ and HLG curves, the BT.2020 and BT.709 matrices, output selection, the BT.2390 EETF, the HDR10, extended-linear and sRGB encodings and the tone-mapping shader's parameters. No GPU. |
| `penumbra_desktop_golden_test` (label `golden`) | Colour bars in BT.601 and BT.709, limited and full range, in I420, NV12 and P010, within +/-4 of the reference RGB. Detailed frames against an independent double-precision CPU reference (max error 4, mean error 1). Chroma siting, anamorphic display aspect ratio, letterboxing, bounds, scaling filter, opaque surfaces, counters, observer records. A 200-step resize and pixel-density stress test with resource counters. PQ and HLG bars in P010 against `ToneMapToSdr` (within +/-3), `MaxCLL` darkening the tone map, and SDR frames keeping the SDR conversion. On an offscreen HDR10 target: PQ and HLG bars against `EncodeHdr10` (within +/-3 after the 10-bit values are scaled to 8 bits), `HdrOutputMode::kSdr` still tone-mapping, an SDR frame returning the target to SDR, and overlay colours at the reference white, with the same overlay unchanged on an SDR target. On an offscreen half-float target: PQ and HLG bars against `EncodeExtendedLinear` at SDR white levels of 1.0 and 2.5, with no headroom and with a headroom of 2 under the EETF and clipping (within 1% plus 0.005), highlights held under the headroom's peak while the reference white stays put, HDR10 preferred when both are offered, `HdrOutputMode::kSdr` still tone-mapping, overlay colours at the SDR white level, and the 8-bit readback clamping. On macOS the native Metal presenter renders the same PQ and HLG bars, uploaded and as imported CoreVideo buffers, against `ToneMapToSdr` and within +/-1 of the SDL_GPU presenter. |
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
