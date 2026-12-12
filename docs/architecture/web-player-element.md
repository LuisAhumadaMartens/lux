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
| `labels` | Overrides the shared menu labels for captions, captions off and speed, as well as the statistics and picture-in-picture controls and the rotate hint. |
| `fullscreenMode`, `requestFullscreen()`, `exitFullscreen()` | The fullscreen mode in use or about to be used, and the calls that enter and leave it. See Fullscreen and picture-in-picture below. |
| `videoElement`, `canvasElement` | The media surfaces for an output path to attach to. |
| `uiFactory` | The function that creates the UI from the player and `{ layout, rtl }`. It defaults to `LuxUi.create`. Tests replace it with a fake that serves recorded sections. |
| `ui` | The current UI object, or `null`. |

The player events listed in `FORWARDED_EVENTS` are re-dispatched from the element as `CustomEvent`s with the same
`detail`. Two further events come from the renderer: `uierror` carries `{ error }` when the UI cannot be created or a
call into it fails, and the element keeps working without controls; `uieffect` carries each host effect that the
machine queued, after the element has handled the ones it owns. `presentationresize` follows each fullscreen transition.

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

On `mobile` and `tv`, the control bar wraps so the buttons and sliders fit inside the player. An inline TV player
grows in height when the wrapped controls need more space. Long settings menus scroll within the player on both
layouts. As focus moves, the menu scrolls to keep the highlighted entry in view.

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
- Clicking a menu row or pressing Space or Enter on it sends `MENU_PICK` with its index. The back button sends
  `MENU_BACK`.
- A control that takes focus from the keyboard, with `:focus-visible`, sends `FOCUS_CONTROL` so the machine's focus
  follows. A click does not, so arrow keys keep seeking after a mouse click on a button.

### Keys

When `ui.keyboard_shortcuts.enabled` is on, the element sends shortcuts to `LuxUi.dispatchKey` and calls
`preventDefault()` when the shared map handles them. Either `c` or `C` sends the caption shortcut. Space and Enter
activate focused buttons and menu rows. Tab moves focus natively while the controls are visible and goes to the
machine to wake hidden controls. The element leaves keys with Control, Alt or Meta held to the browser. The seek bar
also handles Page Up, Page Down, Home and End.

When the setting is off, Space and Enter still activate buttons. The arrow keys send `SEEK_STEPS` on the seek bar
and `VOLUME_STEPS` on the volume slider. Use the arrow keys to navigate inside the settings menu. Escape returns to the
parent level or closes the menu at its root. Closing a menu opened from the keyboard restores focus to the settings
control. Tab and Shift+Tab dismiss the entire menu and continue in the browser's tab order from the settings control.
On the `tv` layout the arrow keys and Enter still send `NAVIGATE` and `ACTIVATE_FOCUSED`, so a remote works whatever
the setting says.

## Fullscreen and picture-in-picture

`web/presentation.mjs` (`PresentationController`) carries out the machine's `REQUEST_PRESENTATION` effect, which
reaches the element inside the user's gesture, and reports what the browser did with `notifyPresentation`. ADR-0040
chooses the modes. The element owns no mode logic of its own.

### Fullscreen modes

`ui.fullscreen.mode` selects the mode and the browser's capabilities decide whether it is possible. A preference that
the browser cannot honour falls back to `auto`.

| Mode (`fullscreenMode`) | Used when | How |
|-------------------------|-----------|-----|
| `element` | `auto` and `document.fullscreenEnabled` (or the `webkit` prefix) is true; `element` | `requestFullscreen()` on the `<lux-player>` element, so the controls, captions and ad container stay in the fullscreen subtree |
| `pseudo` | `auto` where there is no element fullscreen but `<video>` has `webkitEnterFullscreen`, which is iPhone Safari; `pseudo` | The player frame, a `<dialog>` that wraps the player root, opens with `showModal()` and so enters the top layer. The video element is not moved, so playback is not interrupted |
| `native-video` | `native_video`, never during an ad break | `webkitEnterFullscreen()` on the video. The page's own controls and captions are not visible in this mode |
| `null` | No mode is possible, as on a TV browser with no fullscreen | The fullscreen control is hidden and `requestFullscreen()` rejects with `NotSupportedError` |

`fullscreenMode` reports the active mode while the player is fullscreen, and otherwise the mode the next request
would use. `requestFullscreen(options)` and `exitFullscreen()` apply the same selection. A `fullscreenchange` event
bubbles from the element in every mode, including `pseudo` and `native-video`.

Pseudo-fullscreen fixes the frame to the viewport with `100dvh` (and `100vh` as the fallback) and pads it with
`env(safe-area-inset-*)`. The host page needs `viewport-fit=cover` in its viewport meta tag for the insets to be
non-zero, and the demo sets it. The player locks scrolling on the document element and restores the previous
`overflow` and `overscroll-behavior` on both axes, including inline declaration priorities. Closing the dialog
with Escape or removing the player releases the scroll lock and reports `INLINE` to the UI machine.

`ui.fullscreen.lock_orientation` set to `landscape` calls `screen.orientation.lock("landscape")` after entering
element or pseudo-fullscreen and `unlock()` on exit, where the API exists. Where it is absent or refused, as in
Safari, and the player is in pseudo-fullscreen in portrait with a landscape video, the `rotate-hint` part shows the
`rotateHint` label until the device turns. Chrome for Android lets only fullscreen pages lock the orientation.

After every fullscreen transition the element raises one `presentationresize` event on the element, two animation
frames after the change so the layout is final. Its `detail` has `presentation`, `fullscreenMode`, `width` and
`height`, measured on the fullscreen surface (the frame in pseudo-fullscreen, the element otherwise). The ad
container of M5 subscribes to it to call `adsManager.resize`. A newer transition supersedes a pending event.

### Picture-in-picture

The picture-in-picture button, `pip-button`, is custom chrome that sends `TOGGLE_PIP`. It is shown when
`ui.pip.enabled` is on, `document.pictureInPictureEnabled` is true and the `<video>` element is the output, which is
the MSE path. The WebCodecs canvas path needs Document Picture-in-Picture and is not wired. The video element's
`disablePictureInPicture` follows the same test, so the browser's own button is available only when the setting is on.

`RequestPresentation{picture_in_picture}` calls `requestPictureInPicture()`. The `enterpictureinpicture` and
`leavepictureinpicture` events report `PICTURE_IN_PICTURE` and `INLINE`, so the machine also learns of entries and exits
that the browser makes itself. A request for `INLINE` or `FULLSCREEN` leaves picture-in-picture first. While in
picture-in-picture the element ignores `fullscreenchange`, because browsers can leave fullscreen as they enter it and
the machine restores the earlier mode itself. A refused request reports the mode still in force.

The machine hides the controls and the caption overlay while it is suspended in picture-in-picture, and holds a
request made during an ad break until the break ends. Mirroring captions to native text tracks, the
`SET_CAPTION_MIRRORING` effect, is #354: the element forwards the effect as `uieffect` and does nothing more, so
captions are not visible in the picture-in-picture window until then.

With `ui.pip.auto_enter` on, the element sets `autoPictureInPicture` on the video (Safari), registers the Media
Session `enterpictureinpicture` action, which sends `ENTER_PIP` (Chromium), and sends `APP_BACKGROUNDED` and
`APP_FOREGROUNDED` on `visibilitychange`, which lets the machine hold and drop an automatic request. Browsers that
accept a request only from a gesture reject the one the machine makes on `visibilitychange`, and the element then
reports the unchanged mode.

| Browser | Automatic entry |
|---------|-----------------|
| Chromium | Media Session `enterpictureinpicture` action (a recent Chrome calls it when the tab is hidden while playing) |
| Safari | `autoPictureInPicture` on the video element |
| Firefox | None, because its picture-in-picture is a browser feature with no page API |

The matrix records what the code relies on. A real-device check belongs to the checklist in #22.

## Custom chrome

The shared Settings menu provides the Captions and Speed submenus. Captions appears when a subtitle or caption track
is present. The shared keyboard map handles `c`, so turning captions back on restores the last selected track.
The statistics and picture-in-picture buttons sit before the machine's trailing controls. Tab reaches those buttons
when they are visible.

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
- `web/presentation.test.mjs` (CTest `web_presentation_test`) drives `PresentationController` against a fake document,
  frame and video: mode selection, scroll lock and restore, the orientation lock, the rotate hint, picture-in-picture
  and automatic entry, and the one resize event per transition.
- `web/ui_format.test.mjs` (CTest `web_ui_format_test`) covers the formatter, locale resolution and every catalogue
  message in every locale.
- `tools/site/scripts/player-element.browser.test.mjs` drives the element in headless Chromium against a fake player
  and a fake UI (`tools/site/scripts/fake-ui.mjs`) that serves sections and records the intents and keys it receives:
  attribute reflection, layout choice, controls, the seek bar and its drags, the frame loop with no section reads,
  keys with the setting on and off, focus in both directions, the settings menu, announcements, the modes, fullscreen
  in all three modes, an iPhone profile with the rotate hint, the orientation lock, picture-in-picture and its
  automatic entry,
  token restyling, `::part()` styling, slots, localisation and detaching. `LUX_BROWSER` selects Firefox or WebKit
  locally.
- `tools/site/scripts/player-element-golden.browser.test.mjs` feeds the `view_model` of every file in
  `test/umbra/ui/golden/` to the element and compares its ARIA snapshot with the recorded one in
  `test/web/ui_aria/`, so every machine state has a web rendering under test. `LUX_UPDATE_ARIA=1` records the
  snapshots again after an intended change.
- `tools/site/scripts/player-element-engine.browser.test.mjs` runs the element on the real `wasm-release` module and
  an HLS stream with two audio tracks and two renditions (`test/fixtures/web/hls_menu/`): the settings menu lists audio
  and quality and a choice changes the selection, clicks and keys play, pause, mute and seek, the seek bar follows,
  arrow keys reach the six shared playback controls on the `tv` layout, a failing stream shows the error panel,
  and a long spinner delay keeps the spinner away. The desktop browser cases also check that a compact player with TV
  density keeps the toolbar inside the player and the focused Speed option visible as remote navigation wraps through
  the menu. They test both directions of tabbing out of settings against the browser's native focus order.
  Two more cases run on `test/fixtures/web/hls_switch` (one-second
  segments) and judge a quality or language chosen in the menu while playing by what the element shows and plays, see
  [the web port tests](web-port.md#tests). It needs `LUX_TEST_WASM_BINDINGS=1`.
- The Web MSE conformance matrix starts with a `<lux-player>` with `src` and `controls` before custom element
  registration. Attaching the SDK player starts the load. The cases play progressive MP4, HLS TS, HLS fMP4, and DASH
  in Chromium, Firefox, WebKit, and Chrome on Android. They check playback from the visible Play button and require
  the element to forward the SDK's `playing` and `ended` events.
- The same engine suite compares screenshots of the fullscreen button and a WebVTT cue against captures with each
  overlay made transparent. On Android, it taps to enter element fullscreen, verifies the landscape lock, and taps
  Play/Pause before checking that exit restores portrait. The Chromium picture-in-picture case checks that the MSE
  video keeps playing in the browser's picture-in-picture window and that the inline controls return on exit.
- The WebKit engine suite taps the fullscreen control in an iPhone emulation profile and checks the modal frame
  against the viewport. The fixture supplies non-zero values for the four safe-area inputs because the emulator
  reports zero. It then checks the player and control geometry, and verifies that exit restores the inline
  presentation, scroll position, and scroll declarations.
- `player-element.browser.test.mjs` also covers the caption layer in the element: cues are painted only while a track
  shows, sit above the controls while the chrome is visible, and stop with picture-in-picture suspension and detaching.
  The layer itself is tested in `caption-layer.browser.test.mjs`.
- `tools/web/types` compiles a consumer of the declarations.

## Not yet covered

- An axe-core scan. The dependency is not in the licence policy yet.
- Visual snapshots and a style linter for the stylesheet beyond the token test.
- Caption mirroring to native text tracks during picture-in-picture (#354), Document Picture-in-Picture for the
  WebCodecs path, and real-device checks of pseudo-fullscreen and automatic picture-in-picture.
- Cue markers from loaded caption tracks.
