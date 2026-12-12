# Typed web SDK declarations

`web/lux.d.ts` is generated from `web/bindings.json` by `tools/web/generate_bindings.py`. Two parts of it are typed
from other sources of truth, so a misspelt name or a wrongly typed value fails at compile time instead of at run
time.

## Events

`LuxPlayerEventMap` maps every event name to a `CustomEvent` whose `detail` is `LuxEventData` with the event name as
its `type`. The `events` list in `web/bindings.json` must equal the `LuxEventType` values in
`tools/settings/abi/schema.toml` and the `eventNames` table in `web/lux.mjs`; a generator test enforces both.
`addEventListener` and `removeEventListener` on `LuxPlayer` accept only keys of that map, so there is no
string-typed fallback overload.

## Settings

The settings generator has a `typescript` emitter. It writes `web/generated/settings.d.mts` and
`web/generated/settings.mjs` for the settings available on the `web` platform, from `settings/schema/`. It also writes
the descriptors that drive the [settings panel](web-settings-panel.md). Run
`python3 tools/settings/generate.py` after a schema change and commit the result.

| Schema type | TypeScript type |
| --- | --- |
| `boolean` | `boolean` |
| `integer`, `duration`, `byte_size` | `number`, a safe integer; durations are milliseconds and sizes are bytes |
| `double` | `number`, finite |
| `string` | `string` |
| `enum` | the union of the documented values |
| `string_list` | `readonly string[]`, with no element containing a comma |

`getSetting` and `setSetting` take the key as a type parameter, so the value type follows the key. At run time the
SDK encodes the value to the text form of the C ABI and decodes the result by the kind in `settingKinds`. A value of
the wrong type throws `TypeError` before the module is called. A key outside the generated table is passed through
as text for the native registry to accept or reject, so a newer module can still be driven by an older SDK.

## Type tests

`tools/web/types` holds a consumer that must compile and one fixture per misuse that must not compile. The test
`check.test.mjs` runs the pinned TypeScript compiler on each fixture and requires exactly one diagnostic of the
expected code in that fixture. Run `npm ci --ignore-scripts` in that directory first; without it the compiler tests
are skipped. The CI web job runs them when `web/`, `tools/web/` or the settings schema change.

## Installed package

The WebAssembly CI job creates the `web-sdk` artefact with `npm pack`. The tarball uses the provisional
`@lux.cat/player` name and takes its version from the Lux CMake project. The root export provides the
headless SDK. The `/ui` and `/settings-panel` subpaths provide the optional UI modules. Applications
can use `/design-tokens.css` with the player element.

The `/engine/single` and `/engine/threaded` subpaths provide the Emscripten module factories. Serve
each factory with its neighbouring `.wasm` file. The threaded build requires cross-origin isolation.
CI installs the tarball in an empty npm project, compiles a strict TypeScript consumer, and plays the
progressive MP4 conformance fixture in Chromium with each engine.

Each packaged engine has a neighbouring `lux_web_bindings.wasm.map`. The Wasm module stores the
relative URL so developer tools can fetch the map on demand. The map includes Lux source text for
offline inspection and uses virtual paths for external headers. The SDK's JavaScript modules ship
as authored.

After building `lux_web_bindings` with both `wasm-release` and `wasm-threaded`, create the tarball with
`node tools/web/pack-sdk.mjs build <output directory>`. To rerun the smoke test, install the locked
TypeScript and Playwright dependencies and set `LUX_WEB_SDK_TARBALL` to the path printed by the pack command:

```sh
node --test tools/site/scripts/web-sdk-package.browser.test.mjs
```

The published TypeDoc reference remains open under #153.
