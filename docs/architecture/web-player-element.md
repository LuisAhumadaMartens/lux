# The `<lux-player>` element

`<lux-player>` is an autonomous custom element with a Shadow DOM that draws the player controls over a media surface.
It lives in `web/lux_player_element.mjs`, with declarations in `web/lux_player_element.d.mts`, and sits on top of the
core SDK in `web/lux.mjs`. It is a renderer of the headless UI machine, as
[ADR-0051](../adr/0051-drive-the-headless-ui-from-one-shared-driver-and-project-it-over-the-c-abi.md) and
[UI projection](ui-projection.md) describe: it holds no player state and no UI state. When a player is attached it
creates a [`LuxUi`](web-ui-binding.md), draws the sections that the machine publishes, and sends intents back.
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

`defineLuxPlayer(name, registry)` is idempotent and does not run on import. Load the generated design token
stylesheet, `antumbra/generated/design-tokens.css`, in the page as well: it styles the element before a player is
attached and when the UI supplies no theme. See [Themes](#themes) for how a theme and the page share the tokens.

The player is a `LuxPlayer` from the SDK, built with a module that includes the UI (`LUX_BUILD_UI`, which the wasm
presets set). Setting `element.player` applies the pending `src`, `autoplay` and `muted` values, subscribes to the
media events and creates the UI. `detachPlayer()` disposes the UI, removes the listeners and leaves the player
running. The element never creates or disposes a player.

| Attribute or property | Behaviour |
| --- | --- |
| `src` | Assigned to `player.src`, which starts a load. Held until a player is attached. |
| `autoplay`, `muted` | Reflect the boolean attributes onto the player. |
| `controls` | Shows the control bar. Without it the surface is bare, and the machine still runs. |
| `page-tokens` | Leaves the `--lux-*` properties to the page, so that values set on `:root` reach the player. |
| `poster` | Shown while the machine's phase is `idle` or `loading`. |
| `lang` | Selects the interface language from the shared UI string catalogue. The requested locale determines direction even when strings fall back to English. Right-to-left locales mirror menus and the control bar. Set `ui.controls.rtl_layout` to `menus-only` to keep the bar left to right. Changing the locale direction creates a new UI. |
| `cueMarkers` | Times in seconds drawn as markers on the seek bar. |
| `statsExtras` | Extra rows for the statistics overlay, such as the output path and WASM variant. |
| `labels` | Overrides the shared menu labels for captions, captions off and speed, as well as the statistics and picture-in-picture controls and the rotate hint. |
| `fullscreenMode`, `requestFullscreen()`, `exitFullscreen()` | The fullscreen mode in use or about to be used, and the calls that enter and leave it. See Fullscreen and picture-in-picture below. |
| `videoElement`, `canvasElement` | The media surfaces for an output path to attach to. |
| `adContainer` | The element an ad SDK draws in, above the controls. It takes pointer events only while it has the `data-active` attribute, and while an ad break is active it ends above the ad band and the control bar. See [IMA client-side ads on the web](../guides/ima-ads-web.md). |
| `uiFactory` | The function that creates the UI from the player and `{ layout, rtl, drawsThemeLayout }`. It defaults to `LuxUi.create`. Tests replace it with a fake that serves recorded sections. |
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

On `mobile` and `tv`, the control bar wraps so the buttons and sliders fit inside the player. The inline player
grows in height when the wrapped controls need more space. The mobile player leaves an exposed area of the
playback surface at least as tall as a control button. Tap it to hide or show the controls. Long settings menus
scroll within the player on both layouts. As focus moves, the menu scrolls to keep the highlighted entry in view.

A themed row that is too narrow for its items gives way in a fixed order, and no control is removed:

1. The volume slider narrows, down to one target, and the time takes only the width of its text.
2. The progress bar moves to a row of its own above the others. It is never narrower than three targets.
3. The other items wrap onto further rows, in focus order.

The `centre` region is centred horizontally and vertically. When the player is too short to keep it there with room
for a line of captions between it and the other regions, its controls move to the start of the bottom row. When the
regions are too tall for the player, their padding and gaps shrink. The `edge` seek bar sits just above the bottom of
the player, so that its thumb is centred on the track and stays inside the player.

The rows still overflow a phone player smaller than 384 by 216 pixels. At that size, a live `edge` stream also needs
four rows, so captions cover its top row.

## Preferred aspect ratio

The element applies the `size` section of the UI, which carries the ratio that
[Preferred aspect ratio](ui.md#preferred-aspect-ratio) computes: `ui.size.aspect_ratio` in `fixed` mode, and in
`dynamic` mode the same value until the first picture and the picture's ratio, within the two bounds, afterwards.

It writes `aspect-ratio` into a `:host` rule of its Shadow DOM, never into the `style` attribute, so every page rule
for `<lux-player>` wins:

- A page `aspect-ratio` replaces the preferred one.
- A page that gives both `width` and `height` gets that box, because CSS ignores a ratio there.
- A page that gives one of them gets the other from the ratio. A height alone therefore sets the width, instead of the
  player filling its container.

Before the UI exists the player is 16:9. Once a ratio applies, the element drops that built-in box from its root, so
the ratio is kept on the host alone. While the height comes from the ratio, the player still grows to its contents: it
is never lower than four minimum targets, and on `mobile` and `tv` never lower than its wrapped controls. For that
growth the host clips with `clip-path` and layout containment while a ratio applies, not with paint containment, under
which WebKit drops the content minimum. Inside the host, the frame is a flex column at least as high as the host and the
root stretches in it, because Firefox does not carry a content minimum up through percentage heights.

A new ratio is one transition of `motion.duration.medium`. It applies at once the first time, on the way back from
fullscreen or picture-in-picture, and under reduced motion: `ui.motion.reduce` of `always`, or `platform` with
`prefers-reduced-motion`. With `never`, the duration still follows the page's motion context, as
[Accessibility](#accessibility) describes.

While the section is not `active`, in fullscreen and picture-in-picture, the element ignores it and keeps the last
ratio, so the page does not reflow behind the player. A browser sizes a fullscreen element to the screen whatever its
ratio is.

## What the element draws

Each frame the UI reports which sections changed. The element reads only those and updates the matching DOM.

| Section | What it draws |
| --- | --- |
| `controls` | One node per control, keyed by name and placed by the theme's layout, or without one in its slot (`progress`, `leading`, `trailing`). A button gets its label from `label_key`, its icon from `icon_token`, `aria-pressed` from `pressed`, and `aria-haspopup` and `aria-expanded` from `expanded`. A slider gets its range, value and `aria-valuetext`. A control that is not visible is hidden, and one that is not enabled is disabled. A custom control shows its label when the icon token is not in the shared set. |
| `size` | The `aspect-ratio` of the host, as [Preferred aspect ratio](#preferred-aspect-ratio) describes. |
| `menu` | The open level of the settings menu with `menuitem`, `menuitemradio` and `menuitemcheckbox` rows. A submenu level has a back button above it. The highlighted row has DOM focus. Labels with unknown keys fall back to the key, so a stream's own text shows as given through `menu.literal`. |
| `seek_bar` | Buffered ranges, cue markers, the played fraction and the time text, from the playhead. While the playhead's rate is not zero, the element repaints from `requestAnimationFrame` using the machine clock and does not read a section; it stops when the rate is zero or the controls are hidden. A scrub shows the scrub position. |
| `focus` | DOM focus follows `focus.target` when the section changes. On the TV layout, focus stays on Statistics or Picture-in-Picture while toolbar navigation is active. |
| `announcements` | New sequence numbers are written to a polite or an assertive live region. |
| `modes` | The spinner, the error panel (`error.title` and `error.message` with the category from the catalogue code), chrome visibility, the ad band (`ad.pod_position` and `ad.countdown`), the poster and the layout and phase attributes on the root. While picture-in-picture suspends the interface, the controls and the caption overlay are hidden. |

What the element draws over the video stays readable in the light scheme. It reads each colour there from a
`--lux-on-media-*` property before the token itself, for example
`var(--lux-on-media-color-text-primary, var(--lux-color-text-primary))`. That covers the text of the control bar, ad
band, statistics, rotation hint and captions, the time, the buffered range and markers, the seek bar and volume tracks,
the spinner, the seek feedback, the text of the top and centre regions and the focus ring. The settings menu and the
error panel have their own opaque surface and follow the scheme. So does a region whose theme surface is a panel of its
own colour, such as the `edge` dock: a surface of any kind but `scrim` carries `data-panel`, and such a region takes the
selected scheme's surface and tokens.

Without a theme, [`design-tokens.css`](../../antumbra/generated/design-tokens.css) sets those properties to the dark
scheme's values in the light scheme and leaves them unset in the dark one. With a theme, the element sets them from the
`media` member of the [theme sections](ui-projection.md#media), so the theme's own dark values are drawn, with or without
the stylesheet, and `scrim` surfaces use them for every colour, shadow and surface that differs. Spacing, radii and type
keep the selected scheme's values. A token that does not differ, and every token of a theme without a dark scheme, leaves
its property unset. The element sets these on itself, so a page overrides them with a rule on `lux-player`, not on an
ancestor: in the dark scheme it overrides the token, and in the light scheme the `--lux-on-media-*` property.

A button has its own fill, so its label follows the selected scheme with that fill and does not read the
`--lux-on-media-*` value of the secondary text colour. The live button shows that colour only at rest, while playback is
behind the live edge. Hovered and pressed, it takes the button foreground of that state.

The playback error panel uses the selected scheme's primary text and opaque overlay surface.
In inline playback, the panel hides the control rows, menus, and statistics while it displays an error.

It also reads the theme sections that the next part describes, and the `layout` and `progress` sections.

## Themes

The machine resolves the theme, as [UI projection](ui-projection.md) describes, and the element draws the result. It
builds everything through the DOM and CSSOM APIs, with no `innerHTML`, no `<style>` element and no `style` attribute
written as text, so a page can use `style-src 'self'`. A page that runs the Wasm engine also needs
`'wasm-unsafe-eval'` in `script-src`, with or without a theme.

| Section | What it draws |
| --- | --- |
| `theme_tokens` | One `--lux-*` custom property per token, in a constructed style sheet adopted by the shadow root, under `:host`. |
| `theme_icons` | SVG elements built from the drawing. Only listed element and attribute names are copied, and token paints become `var(--lux-…)` references. An icon the theme does not draw keeps the shared image. |
| `theme_surfaces` | The background of each region that names a surface. A glass surface is drawn as [Glass surfaces](#glass-surfaces) describes. A decoration that the surface names is stretched along the top of the region, at the height of its view box. |
| `layout` | A `.region` per region and a flex row per row, with one growing item. Controls go into the slots the layout lists them in. |
| `progress` | The time mode. A layout with both time items splits the two clocks. |

Custom properties that a page sets on the `lux-player` element outrank the theme, because an outer rule wins over
`:host`. A value the player only inherits, such as one set on `:root`, does not. The `page-tokens` attribute removes
the theme's properties, so a page that restyles from `:root` with the token stylesheet keeps doing that. Layouts and
icons still come from the theme.

The element reports the context the theme is resolved for when the UI is created and when it changes. Colour scheme,
contrast and motion follow the media queries, and the `data-lux-scheme`, `data-lux-theme`, `data-lux-contrast` and
`data-lux-motion` attributes on the element or on `:root` outrank them. Density is `desktop` unless
`data-lux-density` says otherwise, and dynamic range is standard unless `data-lux-dynamic-range` is `hdr`. The gamut
is the widest that the screen matches and `CSS.supports` accepts, so colours arrive as `rgb()`,
`color(display-p3 …)` or `color(rec2020 …)`.

The `title` item of a layout is a `title` slot for the application's own content. The statistics and
picture-in-picture buttons sit before the last `trailing` slot, or at the end of the last row when the layout has
none. A control that the layout does not place is kept out of sight.

The time display has no click that changes the time mode.

Captions are not a section. The element creates a [caption layer](web-caption-layer.md) over the `captions` part when
it creates the UI, with a `LuxCaptions` source from `captionsFactory` (a seam like `uiFactory`; a player without the
functions leaves the layer out). Whenever the chrome renders, the element starts the layer if a caption or subtitle
track is showing and no picture-in-picture suspension is active, and stops it otherwise. It passes the top of the
controls to the layer while `modes.chrome_visible` is true. The `captions` slot stays for the application's own
captions.

The element has no timer. The auto-hide, the spinner delay and the value-text sampling are timers inside the
machine, and the element only draws what the next frame says.

### Switching themes

Setting `ui.theme.id` or `ui.theme.options` on the player is a live change. The next frame marks the theme sections
and the layout that differ, and the element applies them to the controls it already has. It does not create a new UI,
so focus and custom controls stay, and playback is not touched. A live switch draws what a new element would draw
with the same settings.

## Theme animations

The element plays the animations of the `theme_animations` section when the `animation` section says that a slot
starts or loops. It decides nothing about timing: `umbra::ui` publishes the starts, and under reduced motion the theme
section holds only the reduced variants. A slot plays with the Web Animations API, which needs no style sheet or
`style` attribute and so works under `style-src 'self'`.

- `theme_motion.mjs` holds the arithmetic of the resolved form: easing, keyframe values and outlines. A sampled spring
  becomes linear keyframes, and every path is written as cubic segments so that two outlines interpolate.
- `theme_animator.mjs` turns tracks into animations. Where the engine has no CSS `d` property, which is WebKit, it
  morphs outlines in script on each frame. It reads the progress from an animation on the same element, so delay,
  stagger, direction and looping behave as they do elsewhere. A gradient stop offset is scripted in every engine.
- `theme_stage.mjs` finds what a target names in the element.

In a `path` track, `from` and `to` are the slot's first and last icons, so a reversible slot draws the right outline in
both directions. For `volume` they are the icons the control changes between, and for `seek` both are the icon on show.

The element skips the starts it did not show while it was disconnected, and stops a `controls.hide` animation as soon
as the controls are visible again. When the animation definitions change, the element stops the previous animations
and applies the new definitions to subsequent starts and active loops.

A transition never moves a hit target or a focus ring. For `translate`, `scale` and `rotate` on a region, the element
moves what the region draws: its surface, its decoration and the icons, labels and tracks of its items. The surface is
drawn by a temporary layer while the animation runs. The buttons, the seek input and the volume slider stay where they
are.

| Slot | What the element animates |
|------|---------------------------|
| `controls.show`, `controls.hide` | The layout regions and their items. A theme with either slot replaces the element's own fade for it, and hiding controls stay visible until the animation ends. |
| `loading`, `buffering` | The spinner icon, with any decoration of the slot behind it |
| `playPause`, `volume`, `fullscreenToggle` | The icon of the play, mute or full screen button |
| `seek` | A `seek_back` or `seek_forward` icon and the slot's decorations, shown over the left or right of the picture for the length of the animation |
| `scrub` | The `track` target. The element draws no knob or time preview of its own, so those targets have nothing to move. |
| `error` | An `error` icon above the error text, and `region.<name>` targets. The icon shows for as long as the error does, whether or not the animation plays. |
| `captionsToggle` | Nothing: the element has no captions button |

## Ambient fill

With `ui.video.fill.mode` set to `ambient`, the element draws a copy of the picture that covers the box, behind the
picture ([ADR-0070](../adr/0070-size-the-player-from-a-preferred-aspect-ratio-and-fill-the-frame-through-bounded-filter-stacks.md),
"Fill"). `web/ambient_fill.mjs` owns it. The default mode is `solid`, and then nothing is created and nothing runs.

- The copy is a WebGL 2 canvas, the `ambient` part, whose longer side is at most 256 pixels. CSS scales it to the box.
  Every intermediate texture fits in that working image.
- The canvas has the standard sRGB range, so the copy is never brighter than SDR reference white, also for HDR
  pictures.
- A new sample is taken at most every 100 ms and cross-fades from the last one over 100 ms. The first sample fades in
  from the fill colour over 200 ms. A paused picture is not sampled again.
- On the native and MSE paths the source is the `<video>` element. On the WebCodecs path it is each decoded frame,
  which the canvas presenter announces with a `luxframedrawn` event, and the presenter leaves the area around the
  picture transparent while the copy shows.
- The pass is skipped when the picture covers the box.
- The `ui.video.fill.filter` stack is applied in the working image: first a `blur` with `radius_percent`, then every
  other operation in list order in one final pass, with the rules of the
  [port contract](port-contract.md#filter-stacks). The vignette and the noise are measured on the working image, and the
  noise is a tile the element uploads once. A tint from a wider palette is converted to sRGB and clipped. A stack that
  names a [registered effect](#registered-effects) draws the effect when the application registered it on this
  element, and its built-in fallback otherwise. A stack that is missing from the theme, has a blur in pixels or after
  another operation, or holds an unknown operation draws the fill colour.
- A new stack filters the last sample again and cross-fades to it, also while the picture is paused. So does a newly
  registered effect.

The fill colour shows instead, from the next presentation and with every sample discarded, when any of these holds:

- the media is protected: the video has media keys or has reported `encrypted` since it was last emptied;
- the browser asks for reduced motion, reduced transparency, more contrast or forced colours, or
  `ui.motion.reduce` is `always`;
- the profile is `low_memory`, or it is `auto` and the device reports 1 GiB of memory or less;
- the Compute Pressure API, where the browser has it, reports `serious` or `critical` processor pressure;
- WebGL 2 is missing or its context is lost.

A failed sample, such as a cross-origin picture, keeps the load solid. So does a dropped frame while the copy runs.
Frames dropped within a second of the start, a seek or a change of page visibility are not counted.

### Registered effects

`registerVideoEffect(effect)` is `experimental`: its shape may change in any release before 1.0. It gives the element a
WebGL fragment shader for a named effect, the extension point of
[ADR-0070](../adr/0070-size-the-player-from-a-preferred-aspect-ratio-and-fill-the-frame-through-bounded-filter-stacks.md)
("Filters") with the interface of
[ADR-0083](../adr/0083-register-native-video-effects-per-renderer-and-draw-them-as-the-final-pass.md). A theme refers to the effect by name and never carries the code. The registration belongs to the one
element, lasts as long as the element does, and a later registration of the same name replaces the earlier one. It
can be made before or after the element is connected.

| Member | Type and default | Meaning |
|--------|------------------|---------|
| `name` | string, required | The name a theme uses: three to eight lower-case segments separated by dots, at most 128 characters |
| `fragment` | string, required | The source of a GLSL ES 3.00 fragment shader, starting with `#version 300 es` |
| `parameters` | list of `{name, value}`, empty | Up to 16 numbers in slot order. `value` is the default and is 0 when left out. A name is `[a-z][a-z0-9_]{0,31}` and appears once |
| `blur` | boolean, `false` | Whether the shader samples the picture after the leading blur of the stack |
| `passes` | number, 1 | The passes the effect needs after the blur. Only 1 can be drawn |

The method returns one of these strings and never throws for a refused effect:

| Result | Meaning |
|--------|---------|
| `registered` | The element keeps the effect |
| `invalid_name` | The descriptor is not an object, or the name does not have the form above |
| `invalid_parameters` | More than 16 parameters, a repeated or malformed name, a value that is not a finite number, or a `blur` that is not a boolean |
| `unsupported_passes` | `passes` is not 1. The effect is not kept, so its stacks draw their fallback |
| `missing_shader` | `fragment` is not a string with content |

The element links the shader with its own vertex shader and draws it as the single final pass of the stack, in place
of the built-in operations, into the working image. The shader may declare any of these, and what it leaves out is
not set:

| Declaration | Value |
|-------------|-------|
| `uniform sampler2D image` | The working image, with linear filtering and clamped edges |
| `uniform vec2 extent` | The size of the working image in pixels |
| `uniform vec4 parameters[4]` | The 16 slots. Slot `i` is `parameters[i / 4][i % 4]`. The theme's values replace the defaults by name |
| `in vec2 position` | The place of the pixel in the working image, from 0 to 1 on each axis |
| one `out vec4` | The result as non-linear sRGB with straight alpha |

The names `crop` and `flipped` belong to the vertex shader. Where the result's alpha is below 1, the fill colour shows
through, as it does for a built-in stack. With `blur` set, the input is the picture after the `blur` at the head of the
stack's fallback, so a stack has one leading blur whichever of the two draws the final pass. Without it the shader
receives the unblurred copy.

The fallback of the stack draws instead whenever the effect cannot: no effect of that name is registered on the
element, the theme passes a parameter that the registration does not declare, the shader does not compile or link, or
it declares one of the uniforms above with another type or a longer array. A shader that fails is not compiled again
until the effect is registered again or the WebGL context is restored.

```js
const status = document.querySelector("lux-player").registerVideoEffect({
  name: "com.example.effect.warmth",
  parameters: [{ name: "amount", value: 0.2 }],
  blur: true,
  fragment: `#version 300 es
precision highp float;
uniform sampler2D image;
uniform vec4 parameters[4];
in vec2 position;
out vec4 colour;
void main() {
  vec4 pixel = texture(image, position);
  colour = vec4(pixel.r + parameters[0].x, pixel.g, pixel.b - parameters[0].x, pixel.a);
}`,
});
```

A theme then names it as
`{"op": "effect", "name": "com.example.effect.warmth", "parameters": {"amount": 0.3}, "fallback": [...]}`.

## Glass surfaces

A region whose surface is `glass` blurs and colours what is behind it, which on the player is the picture
([ADR-0070](../adr/0070-size-the-player-from-a-preferred-aspect-ratio-and-fill-the-frame-through-bounded-filter-stacks.md),
"Filters"). `web/glass_surface.mjs` owns it. The layer is the first child of the region, behind its controls and its
decoration, and needs no WebGL, script for each frame or copy of the picture.

- `blur`, `brightness`, `contrast`, `saturate` and `opacity` are written as one `backdrop-filter`, in list order. A
  percentage blur is a share of the shorter side of the region and follows its size.
- `tint`, `vignette` and `noise` are layers over the filtered backdrop, in list order, followed by the `tint` of the
  surface. A stack with one of the five functions after a layer cannot keep its order in CSS, so the region takes the
  fallback colour.
- Noise is the tile of the [port contract](port-contract.md#filter-stacks), drawn into a canvas. CSS can only composite
  it over the backdrop, so each pixel is made lighter or darker by `2 |2n - 1|` times the amount as coverage. That adds
  exactly `k (2n - 1)` at mid grey and is off by at most the amount elsewhere.
- A stack with a registered effect draws its built-in fallback. A stack that the theme does not define, or one with an
  unknown operation, takes the fallback colour.

`ui.surface.glass.enabled` is `false` by default. The web player does not yet apply the `settings` block of a theme, so
until it does ([#1764](https://github.com/LuisAhumadaMartens/lux/issues/1764)) an app turns glass on itself.

The fallback colour shows instead when any of these holds:

- the media is protected: the video has media keys or has reported `encrypted` or `webkitneedkey` since it was last
  emptied;
- `ui.surface.glass.enabled` is `false`;
- the profile is `low_memory`, or it is `auto` and the device reports 1 GiB of memory or less;
- the browser asks for reduced transparency, more contrast or forced colours, or the `contrast` context is `high`;
- the browser has no `backdrop-filter`.

Media queries, the contrast attribute and the video's events switch at once. A change of setting applies at the
element's next update, such as the next player event. `page-tokens` leaves glass off, because the page
then owns the surface colours.

The browser takes the backdrop from the nearest ancestor that is composited as one picture. While the controls fade in
or out, their opacity makes them that ancestor, so the blur appears when the fade ends.

## Fonts and the time display

For a theme with no bundled font the element sets no `font-family`, so its text uses the font of the host page,
which is the inherited font of
[ADR-0069](../adr/0069-load-every-look-from-a-theme-folder-through-one-resolver-in-umbra.md); characters the page font lacks fall through to the browser's
system fonts. The time display always requests tabular figures. A hidden probe made of the ten digits sits in the
shadow root and a `ResizeObserver` watches it, so a change of font, whether the page font loads late or the page
changes it, measures the digits again. When their widths differ with tabular figures on, the font has none, and
`web/timecode.mjs` writes each digit of the time into an inline box as wide as the widest digit, in `em`. The time
display then keeps its width from `0:00` to `9:59` and from `10:00` to `59:59`.

### Bundled theme fonts

`web/theme_fonts.mjs` turns the [`theme_fonts` section](ui-projection.md#theme_fonts) into one `FontFace` for each
face, built from the bytes in memory, so no request is made and a policy of `default-src 'none'` needs no `font-src`.
The bytes are the sanitiser's output, and the element hands them to the browser unchanged. Each element names its
families `lux-theme-font-…`, so that a theme's font cannot collide with a font of the page or of another player. The
name holds a random part that each loaded copy of the module draws once, then a count of that copy's registrations
and the position of the family. Two copies of the SDK in one document, or an element that a document adopts from an
inline frame with its own copy, therefore never share a name. When a document adopts the element, the element builds
its faces again with that document's `FontFace` and registers them in that document's `document.fonts`.

A `fontFamily` token is written as the bundled families it names, the host element's computed `font-family` for
`inherit`, and `system-ui` for `system`. A key with no accepted font is left out, so it can never select an installed
font of the same name. While a font is bundled, the controls, title, menu, statistics, error, ad band, spinner and
rotate hint take `--lux-typography-font_family-ui`. Captions, the `overlay` slot and the ad container keep the page
font.

CSS cannot write `inherit` inside a list of families, so the element copies the host's computed `font-family` into
the token and has to copy it again whenever the page changes it. A second hidden probe in the shadow root keeps the
page font and tells the element when to do so, in two ways:

- The probe has a discrete transition on `font-family` that lasts one millisecond. Its `transitionrun` event reports
  every change of the inherited list, including one that leaves the first font alone and changes a later one, or
  that swaps a font for another with the same metrics.
- In browsers without discrete transitions (`transition-behavior: allow-discrete`), the element checks the host's
  computed font when attributes on the host or its ancestors change, or when the probe changes size. It rewrites
  the tokens only when the host's font list changes.

The faces are in `document.fonts` only while the element is connected and has a player. A face the browser cannot
read is removed and its text falls to the next font. With `page-tokens` the element writes no token and applies no
bundled font by itself.

## Input

The element translates input into intents and keys and does not decide what they mean.

- A click on a control sends `ACTIVATE` with its `control_id`, or `ACTIVATE_CUSTOM` for a custom control. The volume
  slider sends `SET_VOLUME`.
- A click on the surface sends `TOGGLE_PLAY`, or `TOGGLE_CONTROLS` on the `mobile` layout. While a menu is open it
  sends `BACK` instead.
- A seek bar click sends `SEEK_TO_FRACTION`. A drag of at least three pixels sends `SCRUB_BEGIN` from where
  the pointer went down, followed by `SCRUB_MOVE` for each move and `SCRUB_END` on release. The first pointer
  keeps control of the gesture until release, cancellation, loss of capture, or player disconnection.
  An interrupted drag sends `SCRUB_CANCEL`. A fraction of zero is at the right edge of a mirrored bar and at
  the left edge otherwise.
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
parent level or closes the menu at its root. Closing a menu opened from the keyboard returns focus to the control
that had it when the menu opened, normally the settings control. Tab and Shift+Tab dismiss the entire menu and
continue in the browser's tab order from the settings control.
On the `tv` layout the arrow keys and Enter still send `NAVIGATE` and `ACTIVATE_FOCUSED`, so a remote works whatever
the setting says. When fullscreen is unavailable, arrow navigation follows the shared focus edges past its hidden
button. At the end of the row, focus stays on the current control.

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

### Fullscreen orientation

`ui.fullscreen.lock_orientation` defaults to `landscape`, as YouTube does, and takes `none`, `landscape` or `content`.
The lock is requested on phones only. A phone is a device whose primary pointer is coarse and whose shorter screen
side is under 600 CSS pixels (`isPhone` in `web/presentation.mjs`). Tablets, desktops and televisions are never
locked, so an integrator who wants a tablet locked has to do it from the host page.

| Value | Request after entering element or pseudo-fullscreen |
|-------|------------------------------------------------------|
| `none` | No request. |
| `landscape` | `screen.orientation.lock("landscape")`, whatever the video shape. |
| `content` | `"landscape"` for a landscape or square video and `"portrait"` for a portrait video. |

Under `content` the controller asks again when the video raises `resize` while the player is fullscreen, so a
stream whose size is unknown at entry, or one that changes shape, ends up in the right orientation. A portrait
video therefore stays portrait. `unlock()` runs on exit.

Platform limits:

- **iOS Safari and every iOS browser.** `screen.orientation.lock` does not exist, so nothing is locked. The player is
  in pseudo-fullscreen, and when the device is in portrait with a landscape video the `rotate-hint` part shows the
  `rotateHint` label until the device turns.
- **Chrome for Android.** Only a page that is fullscreen may lock the orientation, so the lock follows entry into
  element fullscreen and is dropped on exit. In pseudo-fullscreen the request is refused and the hint shows.
- **Firefox for Android** and other browsers without the API behave like iOS Safari.
- **Apple SDK.** The native full screen controller declares its supported orientations and requests the geometry
  update from the same setting (ADR-0069). tvOS does not rotate.

### Swipe to enter and leave fullscreen

`ui.fullscreen.swipe_gesture` is off by default. When it is on, a touch drag on the video surface that moves at least
64 CSS pixels vertically, at least twice as far vertically as horizontally and finishes within one second sends
`TOGGLE_FULLSCREEN` on release: an upward swipe while inline enters fullscreen, and a downward swipe while fullscreen
leaves it. The request runs on `pointerup`, so the browser still sees a user activation. The matching logic is
`SwipeGesture` in `web/swipe_gesture.mjs`.

Conflicts and how they are handled:

- **Page scrolling.** A browser cancels the pointer stream as soon as it starts a scroll, so the surface sets
  `touch-action: pan-x pinch-zoom` while the setting is on. A page therefore cannot scroll vertically by dragging on
  the video. This is the reason the gesture is opt-in. The controls, the seek bar and the menu keep their own
  touch actions, and the surface is the only element that changes.
- **System gestures.** A drag that starts within 24 CSS pixels of the top or bottom of the viewport is ignored, which
  leaves the home indicator swipe, Control Centre and the notification shade to the system. A second finger, a
  `pointercancel` or an open menu abandons the gesture.
- **Taps.** A recognised swipe suppresses the click that follows it, so it does not also toggle the controls or play.
- **Mouse and pen.** Only touch pointers take part.

After every fullscreen transition the element raises one `presentationresize` event on the element, two animation
frames after the change so the layout is final. Its `detail` has `presentation`, `fullscreenMode`, `width` and
`height`, measured on the fullscreen surface (the frame in pseudo-fullscreen, the element otherwise). The IMA
session subscribes to it to call `adsManager.resize` with the matching view mode. A newer transition supersedes a pending event.

### Ad geometry

While `modes.ad.active` is true the root carries `data-ad`. The element measures how far the control bar reaches up from
the bottom of the root and publishes it as `--lux-ad-controls-inset`, updated by a `ResizeObserver` on the root and the
control bar. The ad container then ends above that inset plus one touch target, and the ad band fills that touch-target
strip between the container and the control bar, as ADR-0042 requires. Captions are hidden while `data-ad` is set. The
inset is removed when the break ends.

The seek bar, the content time, settings, the statistics button and the picture-in-picture button are hidden during a
break, as [ADR-0042](../adr/0042-keep-player-chrome-off-the-ad-and-reduce-it-to-an-ad-band.md) requires. On the mobile
and TV layouts in the inline presentation, shrinking the ad inside a 16:9 box would leave it a strip, so the band and the
controls move below that box and the player grows for the length of the break.

The element enters ad mode from the events passed to `reportAdEvent`, which `attachImaAds` calls during a real break. It
keeps the state of the current break, so a UI rebuilt for a new language direction or factory returns to ad mode. A new
player forgets it. A page with its own ad provider calls the same method for linear breaks, and applies the `uieffect`
requests `SKIP_AD`, `AD_PAUSE` and `AD_RESUME` to that provider.

### Picture-in-picture

The picture-in-picture button, `pip-button`, is custom chrome that sends `TOGGLE_PIP`. On the MSE path, where the
`<video>` element is the output, it is shown when `ui.pip.enabled` is on and `document.pictureInPictureEnabled` is
true. The video element's `disablePictureInPicture` follows the same test, so the browser's own button is available
only when the setting is on. On the WebCodecs path, where the canvas is the output, it is shown when `ui.pip.enabled`
is on and the browser has
[Document Picture-in-Picture](https://wicg.github.io/document-picture-in-picture/), as
[ADR-0040](../adr/0040-fullscreen-and-picture-in-picture.md) decides.

On the MSE path, `RequestPresentation{picture_in_picture}` calls `requestPictureInPicture()`. The
`enterpictureinpicture` and `leavepictureinpicture` events report `PICTURE_IN_PICTURE` and `INLINE`, so the machine also
learns of entries and exits that the browser makes itself. A request for `INLINE` or `FULLSCREEN` leaves
picture-in-picture first. While in picture-in-picture the element ignores `fullscreenchange`, because browsers can leave
fullscreen as they enter it and the machine restores the earlier mode itself. A refused request reports the mode still
in force.

On the WebCodecs path, `RequestPresentation{picture_in_picture}` calls
`documentPictureInPicture.requestWindow()` with the canvas size, moves the canvas into the new window and stretches it
to the window with its aspect ratio kept. Leaving picture-in-picture, closing the window and detaching the player move
the canvas back to its place and restore its inline style. The controls and the caption overlay stay in the page, so
captions do not show in the window on this path.

The machine hides the controls and the caption overlay while it is suspended in picture-in-picture, and holds a
request made during an ad break until the break ends.

The `SET_CAPTION_MIRRORING` effect, which the machine emits on entry and exit only while `ui.pip.mirror_captions` is
on, starts and stops a [caption mirror](web-caption-layer.md#picture-in-picture-mirror) over the `<video>`. The
browser controls whether those cues appear in the floating window and how they are styled. Chromium's native video
window has an [upstream limitation for closed captions](https://github.com/w3c/picture-in-picture/blob/main/implementation-status.md#notes).
The element still forwards every effect as `uieffect`. A mirror needs
a caption source, so an element without `captionsFactory` output mirrors nothing. Detaching the player, replacing the
caption source and disconnecting the element stop the mirror, and detaching also forgets that mirroring was
requested, so a new UI never mirrors before the machine asks for it.

With `ui.pip.auto_enter` on, the connected element uses the automatic entry hooks its browser exposes. The
Media Session action sends `APP_BACKGROUNDED` for an automatic request and `ENTER_PIP` for a user action.
The element also sends `APP_BACKGROUNDED` and `APP_FOREGROUNDED` on `visibilitychange`. If an ad break holds an
automatic request, returning to the tab cancels it. If the browser refuses a request, the element reports its
current presentation mode.

Disconnecting the element or detaching its player clears its native video opt-in. Among Lux elements, only
the last one to register the Media Session action clears it. Each successful registration replaces any
previous registration for that action in the same document.

| Browser | Automatic entry hook | Browser test evidence |
|---------|----------------------|-----------------------|
| Chromium | Desktop Chrome can deliver the Media Session action on a tab switch when the media and site meet its eligibility rules. [Chrome eligibility rules](https://developer.chrome.com/blog/automatic-picture-in-picture-media-playback) | Chromium 159 accepts the registration. The test delivers the action from a trusted click while paused and while playing, then observes native PiP entry and exit. |
| WebKit | Where supported, the video reflects `autoPictureInPicture` as an HTML attribute. [WebKit property implementation](https://github.com/WebKit/WebKit/commit/396f000caabcc215d7cce0ffc5f5663352812a38) | WebKit 27.2 on macOS sets, clears and restores the native opt-in as the player connects and disconnects. |
| Firefox | Firefox also offers browser-managed PiP controls. [Firefox PiP settings](https://support.mozilla.org/en-US/kb/turn-picture-picture-mode) | Lux automatic entry remains unverified. |

Native entry on tab or app switch still needs a browser or device run that can drive the platform trigger.
The real-device check belongs to the checklist in #22.

## Custom chrome

The shared Settings menu provides the Captions and Speed submenus. Captions appears when a subtitle or caption track
is present. The shared keyboard map handles `c`, so turning captions back on restores the last selected track.
The statistics and picture-in-picture buttons sit before the machine's trailing controls. Tab reaches those buttons
when they are visible. On the TV layout, Left and Right include the visible buttons in the toolbar's focus order,
Up moves from either button to the enabled seek bar, and Enter activates the focused button. The statistics button
has its own Lux drawing, which a theme cannot replace.

The volume slider draws its own track in the colours of the seek bar, filled up to the set level from the side that
the control bar starts on.

An application adds its own buttons with `registerControl({name, labelKey, iconToken, slot})`, which returns the
control identifier, and changes them with `updateControl(name, {visible, enabled, pressed})`. The machine draws each
one as a custom control in the slot it names and hides it during an ad break. Content placed in the element's
`control-<name>` slot replaces the button's icon and label, and activating the button raises a `uieffect` event with
the name. The element keeps its registrations and their latest changes, and replays them on every UI it creates, so a
control outlives `detachPlayer()` and a new `attachPlayer()`. The names of the built-in controls are taken, and a UI
holds at most 64 custom controls ([custom controls](ui-projection.md#custom-controls)). With a UI attached,
`registerControl` throws when the UI refuses the control and the element does not keep it. Without one the element
keeps the registration and returns `null`, and a refusal arrives as a `uierror` event when the next UI is created.

The statistics overlay shows the position, dropped frames, bitrate and rendition switches from `getStatistics()`,
plus `statsExtras`. It refreshes on `timeupdate` while it is visible. It is the one place that reads playback state
from the player.

## Accessibility

Every control is a native button or range input with an accessible name from the shared catalogue. The seek bar and
volume slider use the machine's value text as `aria-valuetext`. The announcements the machine queues are spoken once
each, in a polite region (`announce.play`, `announce.pause`, `announce.seeked`, `announce.ad_started`) or an
assertive one (`announce.error`). Menus use the roles above and focus follows the highlighted row. Motion follows
[`ui.motion.reduce`](../reference/settings/ui.md#ui.motion.reduce). With `platform`, the default, the controls stop
fading under `prefers-reduced-motion`. With `always`, the element marks its root `data-motion="reduced"`, sets the
short, medium and long motion durations to the instant token inside its Shadow DOM and stops the fade, whatever the
system preference. With `never`, it marks the root `data-motion="full"` and keeps the fade. The token stylesheet still
follows the page's own motion context, so a page that wants motion under a reduced-motion system preference also sets
`data-lux-motion="full"` on `:root`. The element reads the setting each time the machine's modes change, which
includes every time the controls show or hide.

The player frame is a `<dialog>` in every mode, so that pseudo-fullscreen can open it without moving the video. While
the player is inline the frame carries `role="presentation"`, so assistive technology does not report the page's
player as a dialog. In pseudo-fullscreen it is a modal dialog named by the player root, whose label comes from the
shared catalogue, and both the name and `aria-modal` are removed on exit. ARIA in HTML does not list `presentation`
among the roles a `<dialog>` may take, so axe reports `aria-allowed-role`, a best-practice finding of minor impact.
The audit accepts that rule on that element alone: without the role the inline player would be announced as an unnamed
dialog, and replacing the `<dialog>` would give up the browser's modality in pseudo-fullscreen.

## Interface strings

`web/ui_format.mjs` formats the shared catalogue's ICU subset (`plural` and `select`, with `#`) with `Intl.PluralRules`.
`tools/ui/generate_catalogue.py` writes the catalogue to `web/generated/ui_strings.mjs`, beside the other platform
outputs. The element chooses the locale from `lang`, then the browser language, and falls back to English.

## Tests

- `web/lux_player_element.test.mjs` (CTest `web_player_element_test`) checks that the stylesheet holds no literal
  colour or length, that every `var(--lux-…)` it uses is a generated token, that the icons are the shared icons, that
  every setting it reads is in the schema, that the element creates no timer and that it reads playback state only for
  the statistics overlay and its public getters.
- `web/theme_motion.test.mjs` (CTest `web_theme_motion_test`) checks easing, keyframe values, outlines and the CSS
  written for each property.
- `tools/site/scripts/theme-animation.browser.test.mjs` samples every primitive at fixed times in Chromium and WebKit
  under a strict content security policy, against values computed from the resolved form. It also measures twelve
  icons animating over a redrawn 1920 by 1080 canvas and the cost of the script morph, and plays the Edge theme on
  the built engine.
- `web/ambient_fill.test.mjs` (CTest `web_ambient_fill_test`) covers the working size and blur radius, the reading of
  a filter stack, the sampling and fading schedule, every fallback condition and a protected load between clear ones,
  with a fake clock and a fake renderer. It also covers each result of an effect registration, the parameter slots,
  and, against a recording WebGL context, the single blended pass of an effect, its program cache and the fallback for
  a shader that does not build or declares the uniforms differently.
- `tools/site/scripts/ambient-fill.browser.test.mjs` draws the fill with real WebGL over both outputs under
  `default-src 'self'` and reads the composited pixels, in Chromium and WebKit in CI. `LUX_BROWSER` selects the engine.
  It runs the colour pass against `test/fixtures/video_filter_vectors.json`, and it draws the letterbox of every
  operation against `test/fixtures/video_filter_parity.json`, which the desktop presenters are held to as well
  (`AmbientFilterParityTest`). The box in that file equals the working image, so the vignette and the noise land on the
  same pixels in both. For registered effects it reads the letterbox with the effect registered, with a translucent
  result, and with the fallback drawn because the effect is unregistered, asks for a second pass, lacks a theme
  parameter or does not compile. It also checks that registering an effect filters a paused picture again.
- `web/glass_surface.test.mjs` (CTest `web_glass_surface_test`) covers the reading of a glass stack, the blur radius,
  the noise layer and every reason to be solid, with a fake document.
- `tools/site/scripts/glass-surface.browser.test.mjs` draws every case of `test/fixtures/video_filter_parity.json` as
  glass in Chromium and reads the pixels, so glass and the desktop presenters are held to the same values. `opacity`
  is the exception: on glass it lets the unfiltered backdrop through.
- `web/presentation.test.mjs` (CTest `web_presentation_test`) drives `PresentationController` against a fake document,
  frame and video: mode selection, scroll lock and restore, the orientation lock for each value and for phones and
  other devices, the rotate hint, picture-in-picture and automatic entry, and the one resize event per transition.
- `web/theme_values.test.mjs` (CTest `web_theme_values_test`) covers the colour and token values, the context and
  gamut choice, the clock texts, the growing item of a row and the elements an icon may contain.
- `tools/site/scripts/player-element-theme.browser.test.mjs` runs the element on the real `wasm-release` module. It
  compares the rows of each official layout, the default theme's colours with the generated token stylesheet, a strict
  content security policy, a Display P3 screen, page overrides and `page-tokens`. It checks that the edge theme's
  glass dock blurs the picture and turns solid for high contrast, reduced transparency and protected media. It
  checks that controls fit at desktop, phone and TV sizes and that the centre controls move as the player resizes.
  It also switches an idle player between every ordered pair of official themes, compares each result with a newly
  loaded player, and times a switch of 400 properties with 200 elements. The limit is 8 ms on a shared runner, and
  `LUX_THEME_SWITCH_STRICT=1` applies the budget of 1 ms on a reference machine. For bundled fonts it
  replaces the `theme_fonts` section with a real font and checks, under `default-src 'none'`, that Chromium draws
  the time with it. It changes a later family of the page font, which leaves the probe's size alone, and moves the
  element into an inline frame's document and back.
- The `switching themes during WebCodecs playback` case of
  `tools/site/scripts/player-element-engine.browser.test.mjs` switches three times while a stamped clip plays and
  gives the [evidence log](playback-evidence.md) to the checker: no seek, no restart of the source, no waiting or
  stall, and `currentTime` never goes back. `LUX_THEME_SWITCH_STRICT=1` also requires all 50 frames once and in order
  with none dropped.
- `tools/site/scripts/player-element-theme-a11y.browser.test.mjs` audits every official theme and every layout of each
  class on the real `wasm-release` module while it plays a stream with two audio and two subtitle tracks: desktop,
  phones 360 and 412 CSS pixels wide, and TV. In the dark and light schemes axe finds no violation of any impact
  while playing, in the settings menu and its submenus, with the statistics shown, in and after pseudo-fullscreen and
  after a load error. It accepts one finding, `aria-allowed-role` on the inline frame, as
  [Accessibility](#accessibility) explains. Every control and settings entry has a name, is at least `target.minimum`
  wide and high for the density, stays inside the player and is not covered. `Tab` reaches every enabled control and
  shows a focus outline, and on TV the arrow keys reach every control. Live streams and ad breaks are not part of this
  audit.
- `web/theme_fonts.test.mjs` (CTest `web_theme_fonts_test`) covers the registration, release and rejection of bundled
  font faces, and the different names that two copies of the module give.
- `web/timecode.test.mjs` (CTest `web_timecode_test`) covers the digit measurement, the segments and the width of the
  time with and without cells.
- `web/swipe_gesture.test.mjs` (CTest `web_swipe_gesture_test`) covers the swipe recogniser: distance, direction,
  dominance, duration, the edge guard, second fingers and cancellation.
- `web/ui_format.test.mjs` (CTest `web_ui_format_test`) covers the formatter, locale resolution and every catalogue
  message in every locale.
- `tools/site/scripts/player-element.browser.test.mjs` drives the element in headless Chromium against a fake player
  and a fake UI (`tools/site/scripts/fake-ui.mjs`) that serves sections and records the intents and keys it receives:
  attribute reflection, layout choice, controls, the seek bar and its drags, the frame loop with no section reads,
  keys with the setting on and off, focus in both directions, the settings menu, announcements, the modes, fullscreen
  in all three modes, an iPhone profile with the rotate hint, the orientation lock, picture-in-picture and its
  automatic entry,
  the host page font and the constant width of the time display from `0:00` to `59:59` with a font that has tabular
  figures and with one whose `GSUB` table is stripped, token restyling, `::part()` styling, slots, registered controls and their replay, localisation and detaching. `LUX_BROWSER` selects Firefox or WebKit
  locally. Chromium compares screenshots of Arabic and Hebrew track menus and the controls in both direction
  modes against `test/web/ui_rtl/`. Run the element tests with `LUX_UPDATE_RTL_GOLDENS=1` to record them.
- `tools/site/scripts/player-element-golden.browser.test.mjs` feeds the `view_model` of every file in
  `test/umbra/ui/golden/` to the element and compares its ARIA snapshot with the recorded one in
  `test/web/ui_aria/`, so every machine state has a web rendering under test. `LUX_UPDATE_ARIA=1` records the
  snapshots again after an intended change.
- `tools/site/scripts/player-element-axe.browser.test.mjs` injects axe-core 4.14.1, a pinned test-only dependency of
  `tools/site` (decision 90), and scans the element's shadow tree for every golden scenario on the desktop layout,
  and for the menu, error, ad and focus scenarios on the mobile and `tv` layouts. Reduced motion is on so no
  transition colours are measured. A violation of serious or critical impact fails the test, and a control case
  strips a button's name to show that the scan reaches the shadow tree. Keyboard and remote operation stay with
  the element tests above, because axe checks markup, not behaviour. `LUX_BROWSER` selects Firefox or WebKit
  locally; CI runs it in Chromium.
- `tools/site/scripts/player-element-engine.browser.test.mjs` runs the element on the real `wasm-release` module and
  an HLS stream with two audio tracks and two renditions (`test/fixtures/web/hls_menu/`): the settings menu lists audio
  and quality and a choice changes the selection, clicks and keys play, pause, mute and seek, the seek bar follows,
  arrow keys reach the six shared playback controls on the `tv` layout, a failing stream shows the error panel,
  and a long spinner delay keeps the spinner away. The desktop browser cases also check that a compact player with TV
  density keeps the toolbar inside the player and the focused Speed option visible as remote navigation wraps through
  the menu. With keyboard shortcuts and picture-in-picture off, the remote cases use Enter for play, pause, mute,
  Statistics, and element fullscreen. They check that the seek and volume sliders respond to arrows and retain
  focus, including when the volume returns to its starting level. The tests choose an alternate audio track and
  a manual video quality in a 140 px player using a TV remote or phone taps. They reopen each submenu and check
  the new selection.
  The H.264/AAC fixture for these cases lives in `test/fixtures/web/hls_controls/`. Run its `generate.sh` script
  with the fixture directory as its argument to regenerate the media. Other cases confirm that focus follows
  the browser's tab order when leaving Settings in either direction.
  Two more cases run on `test/fixtures/web/hls_switch` (one-second
  segments) and judge a quality or language chosen in the menu while playing by what the element shows and plays, see
  [the web port tests](web-port.md#tests). It needs `LUX_TEST_WASM_BINDINGS=1`.
  When the Chromium quality-switch case fails, `LUX_MSE_TRACE_DIR` receives `chromium-quality-switch.json`.
  Compare consecutive samples around the width change. A jump in the presented-frame counter shows callbacks
  the page missed. An increase in the dropped-frame counter shows that the browser reported drops in that
  interval. Dropped frames have no individual timestamp in the report.
- The Web MSE conformance matrix starts with a `<lux-player>` with `src` and `controls` before custom element
  registration. Attaching the SDK player starts the load. The cases play progressive MP4, HLS TS, HLS fMP4, and DASH
  in Chromium, Firefox, WebKit, and Chrome on Android. They check playback from the visible Play button and require
  the element to forward the SDK's `playing` and `ended` events.
- The same engine suite compares screenshots of the fullscreen button and a WebVTT cue against captures with each
  overlay made transparent. On Android, it taps to enter element fullscreen, verifies the landscape lock, and taps
  Play/Pause before checking that exit restores portrait. The Chromium picture-in-picture case uses the TV arrows and
  Enter to enter the browser's picture-in-picture window, where the MSE video keeps playing. The inline controls
  return on exit. A separate case checks that entering PiP with an active WebVTT cue populates one native track and
  hides the inline caption. On exit Lux turns off the native track and restores one inline caption. The case
  checks the track and page overlay. Issue #354 tracks visual verification of the floating window.
- The WebKit engine suite taps the fullscreen control in an iPhone emulation profile and checks the modal frame
  against the viewport. The fixture supplies non-zero values for the four safe-area inputs because the emulator
  reports zero. It then checks the player and control geometry, and verifies that exit restores the inline
  presentation, scroll position, and scroll declarations.
- In 140 px phone embeds, Chromium and WebKit tests tap to turn a sidecar WebVTT track on and off, and check that
  the caption appears and disappears. A Chromium test taps to enter native picture-in-picture, checks that playback
  continues there, and uses the restored inline Pause button after exit.
- `player-element.browser.test.mjs` also covers the caption layer in the element: cues are painted only while a track
  shows, sit above the controls while the chrome is visible, and stop with picture-in-picture suspension and detaching.
  The layer itself is tested in `caption-layer.browser.test.mjs`.
- `player-element.browser.test.mjs` also covers the video fit: `modes.video_fit` sets `data-fit` on the root and the
  `object-fit` of the video, the canvas and the poster. The canvas path is tested in `video-fit.browser.test.mjs`.
- `player-element.browser.test.mjs` also covers the video fill: `modes.video_fill_color` sets `--lux-video-fill` on the
  root, which paints the box behind the picture, and a value that is neither a token reference nor a hex colour leaves
  it unset. The canvas path is tested in `video-fill.browser.test.mjs`.
- `tools/web/types` compiles a consumer of the declarations.

## Not yet covered

- Theme animations of a captions button, a seek knob and a time preview, none of which the element draws.
- Visual snapshots and a style linter for the stylesheet beyond the token test.
- Document Picture-in-Picture for the WebCodecs path, and real-device checks of pseudo-fullscreen and automatic picture-in-picture.
- Cue markers from loaded caption tracks.
