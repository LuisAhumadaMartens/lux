# The `<lux-player>` element

`<lux-player>` is an autonomous custom element with a Shadow DOM that draws the player controls over a media surface.
It lives in `web/lux_player_element.mjs`, with declarations in `web/lux_player_element.d.mts`, and sits on top of the
core SDK in `web/lux.mjs`. It holds no playback state: every render reads the attached player and every control
writes back to it. The element name and export name follow ADR-0012; the final export path of the package depends on
the packaging work in #355.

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

The player is any object with the `LuxPlayerLike` shape: a `LuxPlayer` from the SDK satisfies it. Setting
`element.player` applies the pending `src`, `autoplay` and `muted` values and subscribes to the media events;
`detachPlayer()` removes the listeners and leaves the player running. The element never creates or disposes a player.

| Attribute or property | Behaviour |
| --- | --- |
| `src` | Assigned to `player.src`, which starts a load. Held until a player is attached. |
| `autoplay`, `muted` | Reflect the boolean attributes onto the player. |
| `controls` | Shows the control bar. Without it the surface is bare. |
| `poster` | Shown until the first playback. |
| `lang` | Selects the interface language from the shared UI string catalogue. Right-to-left locales mirror the layout. |
| `cueMarkers` | Times in seconds drawn as markers on the seek bar. |
| `statsExtras` | Extra rows for the statistics overlay, such as the output path and WASM variant. |
| `labels` | Overrides the labels for controls that the shared catalogue does not yet cover. |
| `videoElement`, `canvasElement` | The media surfaces for an output path to attach to. |

The player events listed in `FORWARDED_EVENTS` are re-dispatched from the element as `CustomEvent`s with the same
`detail`. A rejected `play()` from the control bar raises `playrejected`.

## Surface and slots

The surface holds a `<video>` that always has `playsinline`, so the first `play()` on an iPhone does not enter native
fullscreen and hide the custom controls. The browser's own controls are off. A `<canvas>` for the WebCodecs path is
hidden until an output path needs it. The `captions` slot sits above the surface and the `overlay` slot above the
controls' layer, for page-supplied badges and panels. Layering uses the `--lux-layer-*` tokens.

Parts are exposed for `::part()` styling: `root`, `surface`, `video`, `canvas`, `poster`, `captions`, `overlay`,
`spinner`, `error`, `stats`, `controls`, `bar`, `button`, `play-button`, `mute-button`, `volume`, `time`,
`captions-button`, `speed-button`, `stats-button`, `seekbar`, `seekbar-track`, `seekbar-played`,
`seekbar-buffered`, `seekbar-marker`, `seek`, and `menu`.

## Controls

- Play and pause, mute, a volume slider, the elapsed and total time, a seek bar, a captions menu, a speed menu and a
  statistics toggle.
- The seek bar draws buffered ranges and the played fraction. It commits a seek when the slider is released or a key
  is pressed. For a live stream it uses the seekable range and shows the live label.
- The captions button appears only when the player has subtitle or caption tracks. Choosing an entry shows that track
  and disables the others.
- The statistics overlay shows the position, dropped frames, bitrate and rendition switches from
  `getStatistics()`, plus `statsExtras`.
- Quality and audio menus, fullscreen and Picture-in-Picture are not present: the SDK has no rendition or audio track
  API yet, and fullscreen is blocked on #155.

Controls hide after `ui.controls.auto_hide_ms` of inactivity while playing. They stay visible while paused, while the
pointer is over the player, while focus is inside the controls, while a menu is open and while the seek bar is being
dragged. Any pointer, touch or key input shows them again. On a coarse pointer a tap on the surface toggles them and
does not play or pause; with a fine pointer a click on the surface toggles playback.

## Input

Keyboard shortcuts work while the player has focus and are controlled by `ui.keyboard_shortcuts.enabled`: Space or `k`
toggles playback, Left and Right seek by `ui.controls.seek_step_ms`, Up and Down change the volume by
`ui.controls.volume_step`, `m` mutes and `c` toggles captions. A focused button or slider keeps its native keys
whatever the setting, so Space and Enter still press a focused button.

Spatial navigation is controlled by `ui.spatial_navigation`. When it is active, the arrow keys move focus between the
controls by geometry and Enter presses the focused control, which is what a TV remote delivers. With `auto` it is
active when no fine pointer is detected. On the seek bar, Left and Right seek and Up and Down move focus. The volume
slider is not a stop in this mode; the mute button stands for it, and a slider reached by Tab still takes Left and
Right. When the controls are hidden, the first arrow key shows them and focuses the play button.

Every control is a native button or range input with an accessible name from the shared catalogue
(`control.play`, `control.pause`, `control.mute`, `control.volume`, `control.seek`) or from `labels`. The seek bar's
`aria-valuetext` uses `value.time_of_total` or `value.live`. Playback state changes, seeks and errors are announced
in a polite live region using the `announce.*` messages. Menus use `menu` and `menuitemradio` roles, move focus into
the menu, support Up, Down, Home, End, Enter and Escape, and return focus to the button that opened them. Motion is
removed under `prefers-reduced-motion`.

## Interface strings

`web/ui_format.mjs` formats the shared catalogue's ICU subset (`plural` and `select`, with `#`) with `Intl.PluralRules`.
`tools/ui/generate_catalogue.py` writes the catalogue to `web/generated/ui_strings.mjs`, beside the other platform
outputs. The element chooses the locale from `lang`, then the browser language, and falls back to English.

## Tests

- `web/lux_player_element.test.mjs` (CTest `web_player_element_test`) checks that the stylesheet holds no literal
  colour or length, that every `var(--lux-…)` it uses is a generated token, that the icons are the shared icons and
  that every setting it reads is in the schema. This is the check that no hard-coded values remain.
- `web/ui_format.test.mjs` (CTest `web_ui_format_test`) covers the formatter, locale resolution and every catalogue
  message in every locale.
- `tools/site/scripts/player-element.browser.test.mjs` drives the element in headless Chromium against a fake player:
  attribute reflection, `playsinline`, events, the seek bar, live streams, shortcuts and their setting, run-time token
  restyling, `::part()` styling, slots, accessible names and the ARIA snapshot, announcements, menus, statistics,
  errors and buffering, auto-hide with a fake clock, spatial navigation, touch, localisation and detaching. The CI
  web job runs it. `LUX_BROWSER` selects Firefox or WebKit locally.
- `tools/web/types` compiles a consumer of the declarations.

## Not yet covered

- Playback of the conformance streams in each browser: the web output path (#146 to #149) is not present, so the
  element is tested against a fake player.
- An axe-core scan: the dependency is not in the licence policy yet.
- Rendering the headless machine: the element still projects player state directly.
  [ADR-0051](../adr/0051-drive-the-headless-ui-from-one-shared-driver-and-project-it-over-the-c-abi.md) projects the
  machine through the C ABI, #926 adds the web binding and #927 makes the element render its sections and replay the
  golden scenarios.
- Visual snapshots, a style linter for the stylesheet beyond the token test, the buffering spinner delay
  (`ui.spinner.delay_ms`), the quality and audio menus, fullscreen and Picture-in-Picture, and cue markers from loaded
  caption tracks.
