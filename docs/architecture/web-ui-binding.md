# Web binding for the UI projection

`LuxUi` in `web/lux_ui.mjs` is the JavaScript side of the [UI projection](ui-projection.md). It wraps the nine
`lux_ui_*` functions of the C ABI for one `LuxPlayer`. A renderer sends intents and keys to it and reads six JSON
sections from it. It holds no player state and no UI state. The headless machine owns both, as
[ADR-0051](../adr/0051-drive-the-headless-ui-from-one-shared-driver-and-project-it-over-the-c-abi.md) decided.
The [`<lux-player>` element](web-player-element.md) is the renderer: it creates a `LuxUi` for the player it is given.

## Build

The `wasm*` presets build with `LUX_BUILD_UI`, so `umbra::ui` and `umbra::player_ui` are part of both bundles and
`lux_ui_create` returns a handle. The nine functions are listed in `_lux_web_exports` in `web/CMakeLists.txt`. A
module built without the UI still exports them, as stubs that return `LUX_STATUS_UNSUPPORTED`, and
`LuxUi.create` then throws a `LuxBindingError` with status 3. [Web build size checks](web-build.md) records what
the UI module costs.

## Lifetime

```js
const ui = LuxUi.create(player, { layout: "mobile", rtl: false });
ui.addEventListener("effect", handleEffect);
ui.addEventListener("frame", render);
ui.dispose();
```

- `create` takes the layout (`"desktop"`, `"mobile"` or `"tv"`, or a `LuxUiLayout` value) and the direction. The
  machine reads the `ui.*` and `ads.ui.*` settings at this moment. A player has at most one UI, and a second
  `create` throws with status 1.
- `dispose` detaches the UI and keeps the player. Calling it twice is harmless.
- `LuxPlayer.dispose` releases the player's UI first, as the C ABI does. The UI then reports every call as a
  disposed handle (status 2), and its own `dispose` does not throw.
- `create` allocates one block of WASM memory for the intent, frame and effect records, and a text buffer. They are
  reused by every call and freed when the UI is released. The text buffer grows when a section or an effect text is
  larger, and never shrinks.

## Input

| Method | Behaviour |
| --- | --- |
| `dispatch(kind, { argument, value })` | Writes one reused `lux_ui_intent` and calls `lux_ui_dispatch`. `kind` is a `LuxUiIntent` name or value. A name or value that is not an intent, an `argument` that is not a 32-bit integer and a non-numeric `value` throw `TypeError` before the module is called. |
| `dispatchKey(event)` | Maps `KeyboardEvent.key` to the shared key names (`" "` becomes `Space`, Shift with Tab becomes `Shift+Tab`) and returns whether the map handled the key. An event with Control, Alt or Meta held is not passed on and returns `false`, so browser shortcuts keep working. A renderer calls `preventDefault()` when the result is `true`. |
| `notifyPresentation(mode)` | Reports the mode the platform is in, by `LuxUiPresentation` name or value. A renderer calls it for every change, including one the user caused with Escape. |
| `reportAdEvent(event)` | Reports one ad provider event: `type` is `adbreakstart`, `adstart`, `adprogress`, `adskippablestatechange`, `adpause`, `adresume`, `adbreakend` or `alladscompleted`, with `currentTime`, `skipOffset`, `podPosition`, `podSize`, `skippable`, `providerRendersUi` and `providerOwnsSkip`. A module built without `lux_ui_report_ad_event` throws status 3. |
| `reportPresentationAvailable(mode, available)` | Reports whether the host can enter one presentation mode, by `LuxUiPresentation` name (`FULLSCREEN` or `PICTURE_IN_PICTURE`) or value. The `pip` control is shown only after a report of `true`, and the `fullscreen` control is hidden after a report of `false`. A module built without `lux_ui_report_presentation_available` throws status 3. |
| `reportGamut(gamut)` | Reports the widest colour gamut that the display and the renderer show, by `LuxUiGamut` name (`SRGB`, `DISPLAY_P3` or `REC2020`) or value. A renderer calls it again when the display changes. A module built without `lux_ui_report_gamut` throws status 3. |

Every one of them first lets the machine run, then drains the host effects, then schedules a frame.

## Effects

`lux_ui_poll_effect` is drained inside each of those calls, before they return. Each effect is raised as an
`effect` event, synchronously, with `detail` `{ kind, sequence, presentation, enabled, text }`. `kind` is a
`LuxUiEffect` value. A listener that calls `requestFullscreen()` therefore runs inside the user's gesture. An effect
raised by a listener's own dispatch is delivered after that listener returns.

The browser test `tools/site/scripts/ui-binding.browser.test.mjs` shows it in headless Chromium: a click and the
`f` key each reach `requestFullscreen()` from the effect listener, the browser grants it, and the machine's
`presentation` follows once the page reports `fullscreenchange`.

## Frames

The player's notify hook calls `scheduleFrame`, and so does every input. It requests one `requestAnimationFrame`
and ignores further requests until that frame runs. There is no timer and no polling loop. In the frame the UI
calls `takeFrame()`, and when at least one section changed it raises one `frame` event whose `detail` is the
returned `{ changed, versions, now }`.

- `changed` is the bit mask of `lux_ui_frame.changed_sections`. Bit `LuxUiSection.MODES` is set when the modes
  section changed. The first frame sets the bits of the six view model sections, of the `layout`, `progress` and
  `animation` sections (`LuxUiViewSection`) and of the size section (`LuxUiSizeSection.SIZE`).
- `versions` holds one version for each section number and `now` the machine clock at the take, in microseconds. The
  theme sections (`LuxUiThemeSection`) stay at version zero until a theme is attached. A binding built against fewer
  sections works unchanged: the C ABI writes only the versions that fit.
- `takeFrame()` can also be called directly. It takes the snapshot, so a frame that the app took itself is
  not reported again by the scheduled one.
- Options `requestFrame`, `cancelFrame` and `clock` replace `requestAnimationFrame`, `cancelAnimationFrame` and
  `performance.now()`. A host without `requestAnimationFrame` and no `requestFrame` option takes frames only when
  asked.

`reportContexts({ scheme, contrast, density, motion, dynamicRange })` passes the renderer's contexts to
`lux_ui_report_contexts`. A member that is left out takes its zero value: dark, standard, desktop, full and SDR.

`section(name)` returns the parsed section of the last taken frame, for the six view model names, `layout`,
`progress`, `animation`, `size` and the theme section names, such as `theme_tokens`. The result is cached per version,
so a section that did not change is not read or parsed again, and the same object comes back. Treat it as read-only. A
read before the first `takeFrame` throws with status 1. `section("size")` reads the preferred aspect ratio of the
[size section](ui-projection.md#size-section).

`now()` returns the machine's clock in microseconds without calling the module. The UI reads `lux_ui_get_time` once
at creation and keeps the difference to `performance.now()`, as [UI projection](ui-projection.md#playhead) asks. A
renderer computes the playhead between frames from `section("seek_bar").playhead` and `now()`.

## Types and the constant tables

`web/lux_ui.d.mts` declares those sections, the size section, the frame, the effect detail, and the options. The sections are written
by hand from the section documents in [UI projection](ui-projection.md#section-documents).
Menus use `modes.rtl`. Controls and sliders use `modes.control_bar_rtl`, which is absent from older sections
whose control bars always ran left to right. `modes.video_fit` is absent from older sections too and means `contain`.
The element sets `data-fit` on its root from it, and the stylesheet gives the `video`, the `canvas` and the poster
`object-fit` of `contain`, `cover` or `fill` to match. The element also sets the custom property `--lux-video-fill`
on its root from `modes.video_fill_color`: a token reference becomes the style variable of the token, so
`{player.video.backdrop}` is `var(--lux-player-video-backdrop)`, a hex colour is used as written, and anything else
leaves the property unset, which makes the root fall back to `--lux-player-video-backdrop`. The root paints it behind
the surface, which is what shows where the picture does not cover the box.
`web/lux_ui_schema.mjs` holds the same shapes as run-time schemas. It is a test helper and is not part of the SDK.

`LuxUiIntent`, `LuxUiSection`, `LuxUiLayout`, `LuxUiPresentation`, `LuxUiDirection` and `LuxUiEffect` repeat the
`LUX_UI_*` constants of `abi.h`. A test reads the header and fails when a table differs.

## Tests

| Suite | What it holds |
| --- | --- |
| `web_ui_test` (`web/lux_ui.test.mjs`) | The class against a fake module: creation, argument checks, intent bytes, effect order and text growth, keys, frames and their scheduling, section caching, the clock, both disposal orders, 200 create and dispose cycles, every golden fixture against the section schemas, and negative schema cases |
| `web_bindings_wasm_test` (`web/bindings.wasm.test.mjs`) | The real wasm module under Node (`wasm-release` for the budget, `wasm-debug` with the scoping below): the first frame with its six view model sections that all match their schema and the size section, effects and presentation, 1,000 scrub moves with no growth of the WASM heap and no JavaScript allocation beyond the engine's own 64-bit handle conversion, 500 create and dispose cycles, and disposing the player first |
| `web_type_declarations_test` | A consumer of `LuxUi` that must compile and two misuses that must not |
| `tools/site/scripts/ui-binding.browser.test.mjs` | Fullscreen from the effect listener inside a click and a key press, and scheduled frames in a browser |

A call that passes a 64-bit handle to WebAssembly allocates a small amount in V8 each time, whatever the binding
does. The real-module test therefore compares `dispatch` with the same two calls made directly on the player's guarded
module (the one `LuxUi` uses, so the fault guard costs both sides equally), and requires the difference to stay small:
8 KiB over 1,000 calls.

A `wasm-debug` module is different. Emscripten wraps every export in a function that takes rest arguments and checks
them, and V8 only avoids allocating that array when it inlines the wrapper. It does inside the test's small direct
loop and does not inside `dispatch`, so the wrapper's own cost, about 125 bytes per module call, would count against
the binding. The test recognises wrapped exports because a plain WebAssembly export has a numeric `name` and the
wrapper does not. For those modules only, it turns off V8 inlining for the whole run, so both loops pay the wrapper
equally, and it adds 16 bytes per call to the budget for the one boxed number that crossing a function boundary
costs once nothing is inlined. A binding that allocates an object per call still fails on `wasm-debug`.
The release and threaded builds keep the 8 KiB budget with inlining on.
