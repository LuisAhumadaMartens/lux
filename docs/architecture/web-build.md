# Web build size checks

The WASM job builds both `wasm-release` and `wasm-threaded` and publishes `wasm-size-report`. It measures the
production `lux_web_bindings.wasm` and its generated JavaScript glue, not the GoogleTest smoke binary. The report
includes raw, gzip and Brotli bytes, and the 30 largest functions by binary bytes as reported by Binaryen
`wasm-opt --func-metrics`. The release link emits an Emscripten `lux_web_bindings.mjs.symbols` sidecar for each
variant. The report uses Binaryen's function map to match each code size to the compiled symbol at the same
WebAssembly function index, including when the module imports functions. The published artefact includes
tab-separated size and symbol lists and records the function indices in `sizes.json`. The sidecars stay in
the build directory, and the shipped modules remain stripped.

To reproduce the size check, source the Emscripten environment, configure and build both presets, then run:

```sh
node --test tools/wasm/size-report.test.mjs
node tools/wasm/size-report.mjs build build/wasm-size-report
node tools/wasm/size-report.mjs build build/wasm-size-report ../base/build
```

`EMSDK` must name the SDK root. `tools/wasm/size-budgets.json` sets a maximum for each combination of build,
artefact and encoding. The check fails with the measured size and limit for every exceeded budget; it writes the
report before returning failure. Gzip uses level 9 and Brotli uses quality 11. The optional third argument is a
baseline build root with the same artefact layout; missing baseline artefacts fail the check. The Markdown report
shows signed current-minus-baseline byte deltas, and each variant in `sizes.json` adds `baseline` and `delta` objects
alongside the existing `sizes` and `functions`. Both builds use the same compression settings. Only the current
build supplies function symbols and is checked against the budgets.

On every pull request, the WASM job checks out the target base SHA separately and builds both release variants
using the same installed SDK and vcpkg toolchain as the current checkout. Other events produce the original
standalone report. Comparison requires the base revision to support those presets and produce the same artefacts;
an incompatible or missing base build fails rather than silently omitting the comparison. Differences in source,
build configuration or dependency manifests can contribute to the deltas.

The initial limits use approximately 35% headroom, rounded up, over the Emscripten 6.0.13 macOS arm64 release
baseline below. They are provisional until the Linux CI artefacts establish a runner baseline; changes to limits
need a measured explanation in review. These are bundle-wide limits, not device memory budgets.

| Build | Artefact | Raw bytes | Gzip bytes | Brotli bytes |
|---|---|---:|---:|---:|
| Single-threaded | WASM | 566656 | 197318 | 158131 |
| Single-threaded | JavaScript | 33215 | 9457 | 8576 |
| Threaded | WASM | 580566 | 204584 | 164184 |
| Threaded | JavaScript | 47982 | 13266 | 12036 |

The table above is the baseline the limits were first derived from. The web port and the MSE output path, which
landed afterwards, grew the production module to about 2.2 MB without a change to the limits, so the first limits
no longer described `main`. The UI module ([#926](https://github.com/LuisAhumadaMartens/lux/issues/926)) is built
into both bundles, and the limits were reset from measurements of the same macOS arm64 Emscripten 6.0.13 release
build, with and without `LUX_BUILD_UI`, about 4% above the build that includes the UI:

| Build | Artefact | Without the UI module | With the UI module | Cost | Limit |
|---|---|---:|---:|---:|---:|
| Single-threaded | WASM raw | 2196475 | 2471270 | 274795 | 2570000 |
| Single-threaded | WASM gzip | 823518 | 930529 | 107011 | 970000 |
| Single-threaded | WASM Brotli | 615980 | 695353 | 79373 | 725000 |
| Threaded | WASM raw | 2195901 | 2477652 | 281751 | 2580000 |
| Threaded | WASM gzip | 827226 | 928068 | 100842 | 970000 |
| Threaded | WASM Brotli | 620959 | 695097 | 74138 | 725000 |

The JavaScript glue is the same size in both builds, because a build without the UI module still exports the nine
`lux_ui_*` functions, as stubs that return `LUX_STATUS_UNSUPPORTED`. The `LuxUi` class lives in `web/lux_ui.mjs`
and is not part of the glue.

The limits above were measured on macOS, and the first Linux CI artefacts then showed that the Linux Emscripten
build is larger. On 10 December 2026 the job reported 2575166 raw and 975493 gzip bytes for the single-threaded
module, which already exceeded the limits, and 2584594 raw and 978375 gzip bytes for the later `main` build
recorded below. The raw and gzip limits for the WASM modules were therefore reset about 2% above the later Linux
measurements, which makes the Linux runner the baseline the original text promised. The Brotli limits and the
JavaScript glue limits were left unchanged at that point, because both still passed.

The WebCodecs decoder bridge then added about 1.9 kB of Brotli to each module, and the Linux job measured 725264
Brotli bytes for the single-threaded module and 725203 for the threaded one, just over the macOS-derived limit of
725000. The Brotli limits were therefore rebased in the same way, about 2% above the Linux measurements.

The AudioWorklet bridge (#1071) adds 3116 raw WASM bytes and 296 raw glue bytes to the single-threaded build
in a same-toolchain comparison on macOS. Its raw limits increase by 3200 and 300 bytes respectively to cover
the measured growth.

| Build | Artefact | Linux CI measurement | Limit |
|---|---|---:|---:|
| Single-threaded | WASM raw | 2584594 | 2643200 |
| Single-threaded | WASM gzip | 978375 | 1000000 |
| Threaded | WASM raw | 2589517 | 2650000 |
| Threaded | WASM gzip | 976494 | 1000000 |
| Single-threaded | WASM Brotli | 725264 | 740000 |
| Threaded | WASM Brotli | 725203 | 740000 |

The WASM job also publishes `wasm-startup-report`, which measures both bundles in headless Chromium.
On pull requests, the debug build and conformance suites run when the changed paths select WASM and the
pull request carries `full-ci`. Each startup sample uses a fresh browser context, a local HTTP server
with caching disabled and an `application/wasm` response. The builds are sampled in alternating order. The
report records five samples, their median and range for streaming instantiation and for the complete module
factory call. The latter excludes importing the JavaScript glue and includes the streaming operation.
Cross-origin isolation is enabled for both builds. To
reproduce the report after building both variants and installing the locked site dependencies and Chromium:

```sh
node tools/site/scripts/wasm-startup-report.mjs build build/wasm-startup-report
LUX_WASM_STARTUP_REPORT_DIR=build/wasm-startup-report node --test tools/site/scripts/wasm-startup-report.test.mjs
```

The pull request report also measures the checked-out base revision. It uses the same Chromium instance and
playback fixture for both revisions. Each revision serves its own SDK and bindings.
For each build and workload, the report measures the two revisions back to back and alternates which one
runs first. The artefact records both commit hashes, all samples, and the median and range for each metric.
Each change is the tested revision minus the base. To reproduce the comparison, pass a base checkout with
both release variants built under its `build/` directory.

```sh
node tools/site/scripts/wasm-startup-report.mjs build build/wasm-startup-report ../base
```

The report also plays the checked-in VP9/Opus HLS fixture to completion through Lux and MSE. Each build has
five samples per profile, with a fresh context for each sample. Every profile plays the same 160 × 90
rendition and default English audio. The desktop, mobile and TV profiles vary the viewport and use
[Chromium CPU slowdown factors](https://chromedevtools.github.io/devtools-protocol/tot/Emulation/#method-setCPUThrottlingRate)
of 1, 4 and 6 respectively.

First-frame time runs from before importing the bindings through the first video frame callback. It includes
module creation, fixture requests and decoding. Heap sampling runs every 100 ms through playback and includes
endpoint samples. The report captures WASM linear memory capacity and
[used JavaScript heap for the page's V8 isolate](https://chromedevtools.github.io/devtools-protocol/tot/Runtime/#method-getHeapUsage).
WASM capacity can stay at its starting allocation for this fixture. The heap measurements exclude decoder,
MSE and worker memory.

The HLS fixture checks both builds against a 64 MiB WASM linear memory limit in each synthetic profile.
The four hosted Linux baseline runs used Chromium 159.0.8154.6. All 120 samples started at 64 MiB and
stayed there through playback. The ceiling catches growth during playback and increases in the starting
capacity. The check uses the largest sampled capacity across all five repetitions.
See the baseline runs [48995944524](https://github.com/LuisAhumadaMartens/lux/actions/runs/48995944524),
[48964154432](https://github.com/LuisAhumadaMartens/lux/actions/runs/48964154432),
[48930393584](https://github.com/LuisAhumadaMartens/lux/actions/runs/48930393584), and
[48924307579](https://github.com/LuisAhumadaMartens/lux/actions/runs/48924307579).

The Wasm CI job publishes the JSON and Markdown reports even when the check fails. Both record the
measured peak and limit for each profile and build. The [budget file](../../tools/site/scripts/wasm-startup-report-budgets.json)
lives alongside the report script. Include fresh hosted measurements in any change to the limits or workload.

Timing and JavaScript heap measurements remain informational. Desktop, mobile, and TV device budgets
require reviewed workloads, measured baselines and uncertainty under [ADR-0021](../adr/0021-testing-strategy.md)
and [#263](https://github.com/LuisAhumadaMartens/lux/issues/263). The byte limits in
[ADR-0034](../adr/0034-buffer-model-and-memory-budgets.md) apply to media buffering.

## Release optimisation experiments

The release presets use `-O3` with SIMD by default. Both compile `umbra/manifest/hls_parser.cc` with `-Oz`
and `umbra/pipeline/adaptive_source.cc` with `-Os` to keep HLS rendition parsing, adaptive playback and
rendition evidence within the bundle limits.

The experiment rebuilt the single-threaded `lux_web_bindings` target
at `91e3932949b5` on macOS arm64 (Apple M5 Max) with Emscripten 6.0.13. Each candidate started from the same
release configuration. The vcpkg dependencies kept their release defaults.

- **Size optimisation.** Set both `CMAKE_C_FLAGS_RELEASE` and `CMAKE_CXX_FLAGS_RELEASE` to `-Oz -DNDEBUG`.
  The C++ release flags also apply at the final link.
- **Link-time optimisation.** Set the same flags to `-O3 -DNDEBUG -flto` for the Lux objects and final link.
- **Extra Binaryen pass.** Run the SDK's `wasm-opt -Oz` with `--enable-bulk-memory`,
  `--enable-multivalue`, `--enable-mutable-globals`, `--enable-nontrapping-float-to-int`,
  `--enable-reference-types`, `--enable-sign-ext` and `--enable-simd`. Pair the output with the original
  JavaScript glue. For this experiment, skip symbol attribution because the baseline symbol map refers to
  the original function indices. The broader `--all-features` option produced an import section that
  Node.js 26.13.0 rejected.
- **Filesystem off.** Set `CMAKE_EXE_LINKER_FLAGS_RELEASE` to `-sFILESYSTEM=0`, keeping the preset's
  common linker flags.

Use a separate CMake build directory for each candidate. Pass the contents of the `.wasm` and `.mjs` files
as buffers to `measure()` in `tools/wasm/size-report.mjs` to use the same gzip and Brotli settings as CI.
See the compiler and link flag definitions in the
[Emscripten optimisation guide](https://emscripten.org/docs/optimizing/Optimizing-Code.html).

```sh
cmake --preset wasm-release -B build/wasm-oz \
  '-DCMAKE_C_FLAGS_RELEASE=-Oz -DNDEBUG' \
  '-DCMAKE_CXX_FLAGS_RELEASE=-Oz -DNDEBUG'
cmake --build build/wasm-oz --target lux_web_bindings
```

| Build | WASM raw bytes | WASM gzip bytes | WASM Brotli bytes | Glue raw bytes | Glue gzip bytes | Glue Brotli bytes |
|---|---:|---:|---:|---:|---:|---:|
| Baseline | 2628483 | 985047 | 738147 | 44861 | 12638 | 11460 |
| `-Oz` | 1728685 | 716841 | 571053 | 43976 | 12413 | 11231 |
| LTO | 2809226 | 1002126 | 741246 | 46141 | 12873 | 11645 |
| Extra Binaryen pass | 2584487 | 982213 | 737913 | 44861 | 12638 | 11460 |
| Filesystem off | 2628458 | 985075 | 738415 | 44861 | 12638 | 11460 |

`-Oz` saves 167,094 Brotli bytes (22.6%) for the module. LTO exceeds the single-threaded limits for the
module and the glue. The extra Binaryen pass saves 43,996 raw bytes and 234 Brotli bytes. Turning off the
filesystem leaves the glue size unchanged and adds 268 Brotli bytes to the module.

The binding already uses a C ABI. Reducing RTTI and splitting TTML out of the core module remain
unmeasured. The FFmpeg add-on has its own scope and budget in #358.

### Chromium playback comparison

Each comparison used five fresh Chromium 159.0.8154.6 contexts per build for streaming instantiation and
five per build and profile for HLS playback. The baseline and candidate alternated across rounds. To pair the
two single-threaded builds, give the existing report tool a directory with the baseline in its
`wasm-release` slot and the candidate in its `wasm-threaded` slot. The report labels come from those slots.

For example, after building the baseline and the `-Oz` candidate:

```sh
mkdir -p build/compare-oz
ln -s ../wasm-release build/compare-oz/wasm-release
ln -s ../wasm-oz build/compare-oz/wasm-threaded
node tools/site/scripts/wasm-startup-report.mjs build/compare-oz build/compare-oz/report
```

Each timing cell shows the median in milliseconds for the paired baseline and candidate, in that order.

| Candidate | Module factory | Desktop first frame | Mobile first frame | TV first frame |
|---|---:|---:|---:|---:|
| `-Oz` | 5.6 / 5.4 | 80.5 / 63.6 | 189.4 / 158.3 | 281.2 / 248.5 |
| Extra Binaryen pass | 11.1 / 10.4 | 96.1 / 82.1 | 266.8 / 251.8 | 299.4 / 331.1 |
| Filesystem off | 6.4 / 6.5 | 79.9 / 80.1 | 205.2 / 204.6 | 265.9 / 281.9 |

All 30 play-throughs completed for each comparison in the table. The sampled WASM heap held at its
64 MiB starting allocation. The LTO build instantiated, then failed on the first desktop playback sample
with `LUX-8003` and a type error at the JavaScript boundary on both attempts.

`-Oz` had a lower median first-frame time in all three profiles in its paired run. This fixture plays two
seconds of low-resolution HLS through browser MSE from a loopback server. Sustained playback on
higher-resolution streams and measurements on physical devices remain open before changing the release
preset.

## Binding memory check

`web/bindings.wasm.test.mjs` runs against the production module, which exports `_mallinfo` for it. After a warm-up
of 50 player lifecycles, it records the bytes in use and the size of the WASM heap. It then creates and disposes 500
players, each with a text track, a track enumeration, statistics reads and an active-cue read. The test fails when
the bytes in use rise by more than 1 KiB of allocator slack, when the heap grows, or when a player instance stays
registered. A control step first holds one player open and requires the measurement to rise, then requires it to
fall back after `dispose()`, so a measurement that cannot see a leak fails the test too.
