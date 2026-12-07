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

## Not yet covered

The packaged-tarball smoke test in headless Chromium and the published TypeDoc reference remain open under #153.
