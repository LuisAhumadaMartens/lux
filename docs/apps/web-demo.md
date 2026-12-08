# Web demo

**Package and product names may change before 1.0.0.** No package will be published before then;
see [ADR-0041](../adr/0041-releases-and-package-publication.md).

The web demo is a static page that runs the Lux engine in the browser. It is published at
[lux.cat/demo](https://lux.cat/demo/) by the Pages workflow and is also the place where the generated
[settings panel](../architecture/web-settings-panel.md) is mounted.

## What it offers

- **Stream box.** Accepts an `http` or `https` address of an HLS playlist, a DASH manifest or a media file. A
  malformed address, a non-web scheme or an address that carries a user name and password is rejected with an
  explanation. A network failure from the player is reported with the cross-origin requirement, because the
  server must send `Access-Control-Allow-Origin` and an `https` page cannot load `http` media.
- **Subtitle box.** An optional address of a SubRip, WebVTT, TTML, or ASS file. The page adds it to the player
  with `addTextTrackFromUrl` after it sets the stream, shows it at once and lists it in the captions menu under
  its filename. The subtitle server must allow cross-origin requests as well. A file that cannot be fetched or
  parsed is dropped by the engine, so the captions menu simply does not list it. A subtitle address obeys the same
  rules as a stream address, and a bad one is explained before anything loads.
- **Presets.** Public test streams from `tools/site/demo/presets.json`. Each preset records its source page and
  its terms, and both appear next to the preset in the page.
- **Permalinks.** The address bar always holds the current stream and the settings that differ from their
  defaults. A preset is stored as `?preset=<id>`, any other stream as `?src=<url>`, a subtitle file as
  `&sub=<url>`, and settings as `#set.<key>=<value>`, the format that the settings panel already reads. Opening a permalink selects the stream
  and applies the settings but does not start playback, because browsers refuse unattended playback.
- **Statistics overlay.** The statistics button of the player shows the engine counters, the engine build, the
  output path that the capability probe selects for a reference H.264 and AAC stream, and whether the page is
  cross-origin isolated.
- **Settings.** Every key in the schema appears in the panel. Keys that apply on the next load or on restart are
  held until the engine is restarted.

The page is responsive and every control is a native button or input, so it is usable on phones and operable
with the arrow keys on television browsers. Arrow keys move between presets.

## Threading and isolation

GitHub Pages cannot set the `Cross-Origin-Opener-Policy` and `Cross-Origin-Embedder-Policy` headers that
`SharedArrayBuffer` needs. The demo therefore always runs the single-threaded engine build, as
[ADR-0037](../adr/0037-wasm-threading-and-cross-origin-isolation.md) specifies for hosts without those headers.
It does not use a service worker to fake isolation, so the page shows the same behaviour that an integrator on
an ordinary site sees. The threaded build is not part of the Pages artefact.

## The engine in the Pages artefact

The page loads `engine/lux_web_bindings.mjs` and its `.wasm` file next to itself. Every deployment from `main`
builds the single-threaded `wasm-release` engine in the `engine` job of the Pages workflow, passes it to
`demo/build.mjs --engine` and publishes it inside the artefact. The job runs only for deployments: pull requests
build the documentation site without the engine, and the WebAssembly CI job publishes a `demo-preview` artefact
with the engine instead, so a reviewer can download and serve it. A build without the engine reports that the
playback engine is not part of it, and presets, permalinks and settings still work. To build a complete copy
locally:

```sh
cmake --workflow --preset wasm-release
node tools/site/demo/build.mjs --output demo-site --engine build/wasm-release/web
```

The build script copies the page, the SDK modules from `web/`, the icons and the design tokens. It finds the SDK
modules by following the relative imports of the import map targets in `index.html`, so a new module that an SDK
module imports is copied without a list to update. An import that does not resolve under `web/` fails the build.
Serve `demo-site` from any static server.

## Servers that hide their range headers

Browsers hide response headers that a cross-origin server does not list in `Access-Control-Expose-Headers`.
Most public media hosts expose neither `Accept-Ranges` nor `Content-Range`. The web port therefore treats a
response with a known length and no visible `Accept-Ranges` as seekable, and trusts a `206` response to a range
request even when `Content-Range` is hidden; see [the web port](../architecture/web-port.md). The progressive
presets depend on this.

## Import rule

The demo is a thin embedder. It imports only the specifiers in the import map of `index.html`
(`lux`, `lux/player-element`, `lux/settings-panel`, `lux/output-selection`, `lux/wasm-loader` and
`lux/fetch-transport`) and its own modules. A unit test fails on any other import, so behaviour the demo needs
belongs in the SDK.

## Checks

| Check | Where it runs | What it covers |
| --- | --- | --- |
| `tools/site/scripts/demo.test.mjs` | Pages workflow, `pnpm test` | Permalinks, address validation, preset schema, build output, import rule, preset probe |
| `tools/site/scripts/demo.browser.test.mjs` | Pages workflow, and the WebAssembly CI job with the built engine | The page in headless Chromium on desktop, iPhone and Android phone profiles, with a fake player and, in CI, the real bindings |
| `tools/site/demo/check-presets.mjs` | Daily `demo-smoke.yml` schedule | Every preset answers a ranged cross-origin request with the expected kind of content |
| `tools/site/demo/smoke.mjs` | Daily schedule and after every Pages deployment | The deployed page opens on all three profiles, fails when the engine is missing (`--require-engine`) and plays the open-codec WebM preset |
