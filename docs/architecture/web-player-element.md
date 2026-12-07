# The `<lux-player>` element

`<lux-player>` is an autonomous custom element with a Shadow DOM that draws the player controls over a media surface.
It lives in `web/lux_player_element.mjs`, with declarations in `web/lux_player_element.d.mts`, and sits on top of the
core SDK in `web/lux.mjs`. It is a renderer of the headless UI machine, as
[ADR-0051](../adr/0051-drive-the-headless-ui-from-one-shared-driver-and-project-it-over-the-c-abi.md) and
[UI projection](ui-projection.md) describe: it holds no player state and no UI state. When a player is attached it
creates a [`LuxUi`](web-ui-binding.md), draws the six sections that the machine publishes, and sends intents back.
Visibility of the controls, the menu, focus, the spinner, the error panel, the announcements and the ad band are all
decisions of the machine. The element name and export name follow ADR-0012; the final export path of the package
depends on the packaging work in #355.

## Using it

```js
import { defineLuxPlayer } from "lux/lux_player_element.mjs";

defineLuxPlayer();
const element = document.querySelector("lux-player");
element.player = luxPlayer;
```

`defineLuxPlayer(name, registry)` is idempotent and does not run on import. The element needs the generated design
token stylesheet, `antumbra/generated/design-tokens.css`, loaded in the page. The tokens are custom properties on
`:root`, so they inherit into the Shadow DOM and a page can restyle the player at run time by changing a property on
`:root` or on the element. Without the stylesheet the controls work but are unstyled. Density tokens, such as the
larger touch targets for phones, are selected with `data-lux-density` on `:root`, as the token stylesheet defines.

The player is a `LuxPlayer` from the SDK, built with a module that includes the UI (`LUX_BUILD_UI`, which the wasm
presets set). Setting `element.player` applies the pending `src`, `autoplay` and `muted` values, subscribes to the
media events and creates the UI. `detachPlayer()` disposes the UI, removes the listeners and leaves the player
running. The element never creates or disposes a player.

| Attribute or property | Behaviour |
| --- | --- |
| `src` | Assigned to `player.src`, which starts a load. Held until a player is attached. |
| `autoplay`, `muted` | Reflect the boolean attributes onto the player. |
| `controls` | Shows the control bar. Without it the surface is bare, and the machine still runs. |
| `poster` | Shown while the machine's phase is `idle` or `loading`. |
| `lang` | Selects the interface language from the shared UI string catalogue. Right-to-left locales mirror the menu. Changing the direction creates a new UI, because the machine reads it at creation. |
| `cueMarkers` | Times in seconds drawn as markers on the seek bar. |
| `statsExtras` | Extra rows for the statistics overlay, such as the output path and WASM variant. |
| `labels` | Overrides the labels for the three controls that the machine does not own yet (captions, speed and statistics). |
| `videoElement`, `canvasElement` | The media surfaces for an output path to attach to. |
| `uiFactory` | The function that creates the UI from the player and `{ layout, rtl }`. It defaults to `LuxUi.create`. Tests replace it with a fake that serves recorded sections. |
| `ui` | The current UI object, or `null`. |

The player events listed in `FORWARDED_EVENTS` are re-dispatched from the element as `CustomEvent`s with the same
`detail`. Two further events come from the renderer: `uierror` carries `{ error }` when the UI cannot be created or a
call into it fails, and the element keeps working without controls; `uieffect` carries each host effect that the
machine queued, after the element has handled the ones it owns.

## The layout

The element chooses the layout when it creates the UI.

| Layout | When |
| --- | --- |
| `tv` | `ui.spatial_navigation` is `on`, or it is `auto` and no pointing device is detected (`any-pointer: none`). |
| `mobile` | A coarse primary pointer, unless `ui.spatial_navigation` is `on`. |
| `desktop` | Everything else. |

The layout decides what the arrow keys mean inside the machine: on `desktop` and `mobile` they seek and change the
volume while nothing is focused; on `tv` they wake the controls and move focus. The `ui.*` settings are read by the
machine when the UI is created, so a change to them reaches a running element only when it is attached again.

## What the element draws

Each frame the UI reports which sections changed. The element reads only those and updates the matching DOM.

| Section | What it draws |
| --- | --- |
| `controls` | One node per control, keyed by name and placed in its slot (`progress`, `leading`, `trailing`). A button gets its label from `label_key`, its icon from `icon_token`, `aria-pressed` from `pressed`, and `aria-haspopup` and `aria-expanded` from `expanded`. A slider gets its range, value and `aria-valuetext`. A control that is not visible is hidden, and one that is not enabled is disabled. A custom control shows its label when the icon token is not in the shared set. |
| `menu` | The open level of the settings menu with `menuitem`, `menuitemradio` and `menuitemcheckbox` rows. A submenu level has a back button above it. The highlighted row has DOM focus. Labels with unknown keys fall back to the key, so a stream's own text shows as given through `menu.literal`. |
| `seek_bar` | Buffered ranges, cue markers, the played fraction and the time text, from the playhead. While the playhead's rate is not zero, the element repaints from `requestAnimationFrame` using the machine clock and does not read a section; it stops when the rate is zero or the controls are hidden. A scrub shows the scrub position. |
| `focus` | DOM focus moves to `focus.target` when the section changes. |
| `announcements` | New sequence numbers are written to a polite or an assertive live region. |
| `modes` | The spinner, the error panel (`error.title` and `error.message` with the category from the catalogue code), chrome visibility, the ad band (`ad.pod_position` and `ad.countdown`), the poster and the layout and phase attributes on the root. While picture-in-picture suspends the interface, the controls and the caption overlay are hidden. |

Captions are not a section. The element creates a [caption layer](web-caption-layer.md) over the `captions` part when
it creates the UI, with a `LuxCaptions` source from `captionsFactory` (a seam like `uiFactory`; a player without the
functions leaves the layer out). Whenever the chrome renders, the element starts the layer if a caption or subtitle
track is showing and no picture-in-picture suspension is active, and stops it otherwise. It passes the top of the
controls to the layer while `modes.chrome_visible` is true. The `captions` slot stays for the application's own
captions.

The element has no timer. The auto-hide, the spinner delay and the value-text sampling are timers inside the
machine, and the element only draws what the next frame says.

## Input

The element translates input into intents and keys and does not decide what they mean.

- A click on a control sends `ACTIVATE` with its `control_id`, or `ACTIVATE_CUSTOM` for a custom control. The volume
  slider sends `SET_VOLUME`.
- A click on the surface sends `TOGGLE_PLAY`, or `TOGGLE_CONTROLS` on the `mobile` layout. While a menu is open it
  sends `BACK` instead.
- The seek bar: a click sends `SEEK_TO_FRACTION`. A drag of more than three pixels sends `SCRUB_BEGIN` from where the
  pointer went down, `SCRUB_MOVE` for each move and `SCRUB_END` on release; a cancelled pointer sends `SCRUB_CANCEL`.
  The fraction is measured on the bar, which does not mirror in right-to-left locales.
- Pointer movement sends `POINTER_ACTIVITY` at most every 100 ms. A mouse entering or leaving the control bar sends
  `POINTER_ENTERED` and `POINTER_LEFT`. Touch pointers send neither.
- Picking a menu row sends `MENU_PICK` with its index, and the back button sends `MENU_BACK`.
- A control that takes focus from the keyboard, with `:focus-visible`, sends `FOCUS_CONTROL` so the machine's focus
  follows. A click does not, so arrow keys keep seeking after a mouse click on a button.

### Keys

When `ui.keyboard_shortcuts.enabled` is on, every key goes to `LuxUi.dispatchKey` and the element calls
`preventDefault()` when the shared map handled it. The exceptions keep native behaviour: Space and Enter on a focused
button press it once, Tab moves focus natively while the controls are visible (and goes to the machine, which wakes
them, while they are hidden), and keys with Control, Alt or Meta held are not passed on. The seek bar also takes
Page Up, Page Down, Home and End, which the shared map does not have.

When the setting is off, native control keys still work: Space and Enter on a button, the arrow keys on the seek bar
as `SEEK_STEPS` and on the volume slider as `VOLUME_STEPS`. On the `tv` layout the arrow keys and Enter still send
`NAVIGATE` and `ACTIVATE_FOCUSED`, so a remote works whatever the setting says.

## Fullscreen

The machine's `REQUEST_PRESENTATION` effect reaches the element inside the user's gesture. Fullscreen calls
`requestFullscreen()` on the element and leaving it calls `document.exitFullscreen()`. The element reports every
`fullscreenchange`, including Escape, with `notifyPresentation`, and a request the browser refuses reports the mode
that is still in force. Picture-in-picture, iOS video fullscreen and a built-in picture-in-picture control are #155.

## Custom chrome

Three buttons are not machine controls yet: captions, speed and statistics. They sit before the machine's trailing
controls. Captions and speed open a small menu with `menuitemradio` rows and read the text tracks and the playback
rate from the player; statistics toggles the overlay. They are reachable with Tab and not with the arrow keys of the
`tv` layout, because the machine's focus graph does not know them. The captions and speed menus move into the
machine's menu with #929, and these buttons go away with them. The `c` shortcut toggles the first caption track while
the machine does not map it.

The statistics overlay shows the position, dropped frames, bitrate and rendition switches from `getStatistics()`,
plus `statsExtras`. It refreshes on `timeupdate` while it is visible. It is the one place that reads playback state
from the player.

## Accessibility

Every control is a native button or range input with an accessible name from the shared catalogue. The seek bar and
volume slider use the machine's value text as `aria-valuetext`. The announcements the machine queues are spoken once
each, in a polite region (`announce.play`, `announce.pause`, `announce.seeked`, `announce.ad_started`) or an
assertive one (`announce.error`). Menus use the roles above and focus follows the highlighted row. Motion is removed
under `prefers-reduced-motion`.

## Interface strings

`web/ui_format.mjs` formats the shared catalogue's ICU subset (`plural` and `select`, with `#`) with `Intl.PluralRules`.
`tools/ui/generate_catalogue.py` writes the catalogue to `web/generated/ui_strings.mjs`, beside the other platform
outputs. The element chooses the locale from `lang`, then the browser language, and falls back to English.

## Tests

- `web/lux_player_element.test.mjs` (CTest `web_player_element_test`) checks that the stylesheet holds no literal
  colour or length, that every `var(--lux-…)` it uses is a generated token, that the icons are the shared icons, that
  every setting it reads is in the schema, that the element creates no timer and that it reads playback state only for
  the statistics overlay and its public getters.
- `web/ui_format.test.mjs` (CTest `web_ui_format_test`) covers the formatter, locale resolution and every catalogue
  message in every locale.
- `tools/site/scripts/player-element.browser.test.mjs` drives the element in headless Chromium against a fake player
  and a fake UI (`tools/site/scripts/fake-ui.mjs`) that serves sections and records the intents and keys it receives:
  attribute reflection, layout choice, controls, the seek bar and its drags, the frame loop with no section reads,
  keys with the setting on and off, focus in both directions, the settings menu, announcements, the modes, fullscreen,
  token restyling, `::part()` styling, slots, localisation and detaching. `LUX_BROWSER` selects Firefox or WebKit
  locally.
- `tools/site/scripts/player-element-golden.browser.test.mjs` feeds the `view_model` of every file in
  `test/umbra/ui/golden/` to the element and compares its ARIA snapshot with the recorded one in
  `test/web/ui_aria/`, so every machine state has a web rendering under test. `LUX_UPDATE_ARIA=1` records the
  snapshots again after an intended change.
- `tools/site/scripts/player-element-engine.browser.test.mjs` runs the element on the real `wasm-release` module and
  an HLS stream with two audio tracks and two renditions (`test/fixtures/web/hls_menu/`): the settings menu lists audio
  and quality and a choice changes the selection, clicks and keys play, pause, mute and seek, the seek bar follows,
  every control is reachable with the arrow keys and Enter on the `tv` layout, a failing stream shows the error panel,
  and a long spinner delay keeps the spinner away. It needs `LUX_TEST_WASM_BINDINGS=1`.
- `player-element.browser.test.mjs` also covers the caption layer in the element: cues are painted only while a track
  shows, sit above the controls while the chrome is visible, and stop with picture-in-picture suspension and detaching.
  The layer itself is tested in `caption-layer.browser.test.mjs`.
- `tools/web/types` compiles a consumer of the declarations.

## Not yet covered

- Playback of the conformance streams in each browser and an axe-core scan: the dependency is not in the licence
  policy yet.
- Visual snapshots and a style linter for the stylesheet beyond the token test.
- Picture-in-picture and iOS video fullscreen (#155), and live changes of the `ui.*` settings (#930).
- Cue markers from loaded caption tracks.
