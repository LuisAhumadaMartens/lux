# Web build size checks

The WASM job builds both `wasm-release` and `wasm-threaded` and publishes `wasm-size-report`. It measures the
production `lux_web_bindings.wasm` and its generated JavaScript glue, not the GoogleTest smoke binary. The report
includes raw, gzip and Brotli bytes, and the 30 largest functions by binary bytes as reported by Binaryen
`wasm-opt --func-metrics`. Release binaries do not retain function names, so these are generated indices rather
than source symbols.

To reproduce the size check, source the Emscripten environment, configure and build both presets, then run:

```sh
node --test tools/wasm/size-report.test.mjs
node tools/wasm/size-report.mjs build build/wasm-size-report
```

`EMSDK` must name the SDK root. `tools/wasm/size-budgets.json` sets a maximum for each combination of build,
artefact and encoding. The check fails with the measured size and limit for every exceeded budget; it writes the
report before returning failure. Gzip uses level 9 and Brotli uses quality 11.

The initial limits use approximately 35% headroom, rounded up, over the Emscripten 6.0.13 macOS arm64 release
baseline below. They are provisional until the Linux CI artefacts establish a runner baseline; changes to limits
need a measured explanation in review. These are bundle-wide limits, not device memory budgets.

| Build | Artefact | Raw bytes | Gzip bytes | Brotli bytes |
|---|---|---:|---:|---:|
| Single-threaded | WASM | 566656 | 197318 | 158131 |
| Single-threaded | JavaScript | 33215 | 9457 | 8576 |
| Threaded | WASM | 580566 | 204584 | 164184 |
| Threaded | JavaScript | 47982 | 13266 | 12036 |

The existing WASM job is path-gated, not run on every pull request. This report does not yet compare against the
base branch or measure browser startup, first frame or peak memory. Those measurements require a working web
playback path and a controlled reference workload; shared-runner timing is not a stable budget under
[ADR-0021](../adr/0021-testing-strategy.md). Desktop, mobile and TV memory and startup budgets remain open.

The current release preset uses `-O3` with SIMD; Emscripten performs its standard optimisation at link time.
On the same macOS toolchain, setting `CMAKE_CXX_FLAGS_RELEASE` and `CMAKE_C_FLAGS_RELEASE` to `-Oz -DNDEBUG` for
the single-threaded build reduced WASM from 566656 to 431253 raw bytes and from 197318 to 171665 gzip bytes.
The vcpkg dependencies remained at their release defaults. The preset remains at `-O3` until playback speed and
startup are measured; a size-only result cannot establish that the trade-off is safe.

LTO, additional `wasm-opt` passes and `-sFILESYSTEM=0` have not yet been measured. Removing Embind is not an
optimisation candidate for this binding, which uses a C ABI rather than Embind. TTML is not currently a separate
loadable module. The FFmpeg add-on has its own scope and budget in #358.
