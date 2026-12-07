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
- **Presets.** Public test streams from `tools/site/demo/presets.json`. Each preset records its source page and
  its terms, and both appear next to the preset in the page.
- **Permalinks.** The address bar always holds the current stream and the settings that differ from their
  defaults. A preset is stored as `?preset=<id>`, any other stream as `?src=<url>`, and settings as
  `#set.<key>=<value>`, the format that the settings panel already reads. Opening a permalink selects the stream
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

The page loads `engine/lux_web_bindings.mjs` and its `.wasm` file next to itself. The Pages workflow does not
build WebAssembly yet. Until it does, the published page reports that the playback engine is not part of the
build, and presets, permalinks and settings still work. To build a complete copy locally:

```sh
cmake --workflow --preset wasm-release
node tools/site/demo/build.mjs --output demo-site --engine build/wasm-release/web
```

The build script copies the page, the public SDK modules from `web/`, the generated settings and strings, the
icons and the design tokens. Serve `demo-site` from any static server.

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
| `tools/site/demo/smoke.mjs` | Daily schedule and after a manual Pages deployment | The deployed page opens on all three profiles and, when the engine is present, plays a preset |
