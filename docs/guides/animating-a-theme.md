# Animating a theme

**Status:** `lux-theme check` validates animations, the resolver in `umbra::theme` resolves them and
`lux-theme import-lottie` converts them from Lottie files. The [web element](../architecture/web-player-element.md#theme-animations)
and the [desktop player](../architecture/desktop-ui.md#theme-animations) play them and document which slots they
animate. Playback is tracked for [Apple](https://github.com/LuisAhumadaMartens/Lux/issues/1767) and
[Android](https://github.com/LuisAhumadaMartens/Lux/issues/1768).

A Lux theme animates through data in `theme.json`. You describe keyframes over vector properties, and the player
plays them. There is no script, no expression and no ready-made effect: Lux gives you slots and primitives, and
the animation is yours to design. The official themes are made from the same primitives, in their own folders.

## Slots

A slot is a moment the player can animate. The player decides when a slot plays, and your theme decides what
plays. Each entry of the `animations` member names a slot. Give a slot one animation, or leave it out and nothing
animates there.

| Slot | Kind | Direction | Plays when | What you can target |
|------|------|-----------|------------|---------------------|
| `controls.show` | transition | forwards | The controls appear | `region.<name>`, `items` |
| `controls.hide` | transition | forwards | The controls hide | `region.<name>`, `items` |
| `loading` | loop | loop | A source is loading before its first frame | `icon` (the `spinner` icon), `icon.<part>`, `decoration.<name>` |
| `buffering` | loop | loop | Playback has stalled | `icon` (the `spinner` icon), `icon.<part>`, `decoration.<name>` |
| `playPause` | transition | reversible | The play control changes between `play` and `pause` | `icon`, `icon.<part>` |
| `volume` | transition | forwards | The volume control changes among `volume_on`, `volume_low` and `volume_off` | `icon`, `icon.<part>` |
| `captionsToggle` | transition | reversible | Captions are turned on or off | `icon` (the `captions` icon), `icon.<part>` |
| `fullscreenToggle` | transition | reversible | The player enters or leaves full screen | `icon`, `icon.<part>` |
| `seek` | transition | mirrored | A step seek by key, button or double tap | `icon` (the `seek_back` or `seek_forward` feedback icon), `icon.<part>`, `decoration.<name>` |
| `scrub` | transition | reversible | Scrubbing starts or ends | `knob`, `track`, `preview` |
| `error` | transition | forwards | An error message appears | `icon` (the `error` icon), `icon.<part>`, `region.<name>` |

A **transition** plays once, and a **loop** repeats for as long as its state lasts. The direction says how a
transition handles the opposite change:

- **forwards**: it always plays from its first keyframe to its last. `controls.show` and `controls.hide` are two
  separate animations.
- **reversible**: it plays forwards for the first change (play to pause, entering full screen, captions on,
  scrubbing starts) and backwards for the opposite one.
- **mirrored**: it plays forwards each time, and for a seek backwards the player mirrors horizontal offsets and
  origins.

The regions are `top`, `centre`, `bottom` and `edge`, so a target is `region.bottom`, for example. `items` stands
for the items inside the controls. Animate `region.centre` in the `error` slot.

A **part** is a shape in an icon's SVG file that has an `id`. `icon.arc` targets the shape with `id="arc"`. A
**decoration** is an SVG file of your own, listed in the `decorations` member of `theme.json`. AirPlay and Cast draw
their own connection states. Their glyphs expose no parts to tracks, and `airplay` and `cast` cannot supply path or
clip geometry.

### End at rest

A transition must leave behind the same picture as no animation at all, so that a player can skip it. In the state it
arrives at, anything on screen has full opacity, no offset, a scale of 1, a rotation that is a multiple of 360
degrees, the outline of that state's icon, an untrimmed stroke, a dash offset of 0 and its own token colours.
Something that is not on screen in that state, such as the hidden controls, can end anywhere.

`lux-theme check` reports a track that breaks this:

| Slots | Keyframes checked |
|-------|-------------------|
| `playPause`, `fullscreenToggle`, `captionsToggle` | First and last, because they also play backwards |
| `scrub` | First and last, except the first of a `preview` track |
| `controls.show`, `volume`, `error` | Last |
| `controls.hide`, `seek` | None, because the target is gone afterwards |

The check does not cover everything. Make these come to rest yourself: colour tracks, `stop_offset` and `clip` tracks,
a `path` track on a decoration, and the first keyframe of a `reduced` variant that plays backwards.

## Primitives

A **track** animates one property of one target through 2 to 16 keyframes.

| Property | Value of a keyframe | Bound |
|----------|---------------------|-------|
| `opacity` | A number | 0 to 1 |
| `translate` | `[x, y]`, as fractions of the target's box | −2 to 2 |
| `scale` | `[x, y]` factors | 0 to 4 |
| `rotate` | Degrees | −1080 to 1080 |
| `path` | The name of an icon or decoration whose outline the target takes | See [Morphing](#morphing-between-two-icons) |
| `trim` | `[start, end]`, as fractions of a stroke's length | 0 to 1 |
| `dash_offset` | An offset along a dashed stroke, in view box units | −1000 to 1000 |
| `clip` | The name of a decoration to clip the target with | Matching topology |
| `fill`, `stroke` | A colour token such as `{color.accent.played}` | Interpolated in OKLCH |
| `stop_color` | A colour token, for one gradient stop | Interpolated in OKLCH |
| `stop_offset` | The position of one gradient stop | 0 to 1 |

`opacity`, `translate`, `scale` and `rotate` work on every target. The others change vector artwork, so they work
only on `icon`, `icon.<part>` and `decoration.<name>`.

A track has these members:

- `target`, `property` and `keyframes`, which every track needs.
- `origin`, two fractions of the target's box from 0 to 1. `scale` and `rotate` turn about the centre of the box
  unless the track sets it.
- `stop`, the number of a gradient stop from 0 to 7. A `stop_color` or `stop_offset` track needs it, and no other
  track can have it.
- `stagger_ms`, which [delays the targets one after another](#a-spring-with-a-stagger).

An animation can have only one track for a property of a target (and, for a gradient, of a stop).

Every primitive acts on vector artwork. There is no blur, no channel offset and no other pixel effect in an
animation. A colour is always a token, never a literal value, so it follows the scheme.

## Timing

`duration_ms` is the length of a transition, or of one pass of a loop. A transition can set `delay_ms` to wait before
it starts. A loop can set `direction` to `alternate` to run one pass forwards and the next backwards; the default is
`normal`. All times are whole numbers of milliseconds.

| Time | Allowed |
|------|---------|
| `duration_ms` of a transition | 1 to 2000 |
| `delay_ms` of a transition | 0 to 1000 |
| `delay_ms` and `duration_ms` together | At most 2000 |
| `duration_ms` of a loop | 250 to 10000 |
| `duration_ms` of a reduced transition | 1 to 200 |
| `duration_ms` of a reduced loop | 1000 to 10000 |
| `stagger_ms` | 0 to 200 |

Each keyframe has an `at`, a `value` and an optional `easing`. The `at` values start at 0, end at 1 and rise in
between. An easing shapes the segment from its keyframe to the next one, and a segment without one is linear.

| Easing | How to write it | Bounds |
|--------|-----------------|--------|
| Linear | `"linear"` | |
| Cubic Bézier curve | `[x1, y1, x2, y2]` | `x1` and `x2` from 0 to 1, `y1` and `y2` from −1 to 2 |
| Motion token | `"{motion.easing.standard}"` | A `cubicBezier` token of the theme |
| Spring | `{"spring": {"stiffness": 320, "damping": 24, "mass": 1}}` | `stiffness` 1 to 1000, `damping` 1 to 100, `mass` 0.1 to 10 |

A spring needs `stiffness` and `damping`, and its `mass` is 1 when you leave it out. The resolver turns a spring into
samples of its response over the segment, so every player draws the same curve.

## Worked examples

These are small on purpose. They show how the primitives fit together, not what your theme should look like. Each JSON
file holds an `animations` member to merge into `theme.json`, and each SVG file replaces the icon of the same name in
the theme's `icons` folder. They work on top of a copy of the [classic theme](../../themes/classic/theme.json), and the
tests run `lux-theme check` on each of them in that way.

### Showing the controls

The bottom region fades in and rises by a quarter of its height. Under reduced motion it only fades.

```json title="test/fixtures/theme_animation/controls-show.json"
{
  "animations": {
    "controls.show": {
      "duration_ms": 180,
      "tracks": [
        { "target": "region.bottom", "property": "opacity",
          "keyframes": [{ "at": 0, "value": 0 }, { "at": 1, "value": 1 }] },
        { "target": "region.bottom", "property": "translate",
          "keyframes": [{ "at": 0, "value": [0, 0.25], "easing": "{motion.easing.standard}" },
                        { "at": 1, "value": [0, 0] }] }
      ],
      "reduced": {
        "duration_ms": 120,
        "tracks": [
          { "target": "region.bottom", "property": "opacity",
            "keyframes": [{ "at": 0, "value": 0 }, { "at": 1, "value": 1 }] }
        ]
      }
    }
  }
}
```

### Morphing between two icons

The play icon becomes the pause icon, and the player runs the same track backwards for pause to play.

```json title="test/fixtures/theme_animation/play-pause.json"
{
  "animations": {
    "playPause": {
      "duration_ms": 200,
      "tracks": [
        { "target": "icon", "property": "path",
          "keyframes": [{ "at": 0, "value": "play", "easing": [0.2, 0, 0, 1] },
                        { "at": 1, "value": "pause" }] }
      ]
    }
  }
}
```

A morph needs two icons with **matching topology**: the same parts by `id` (shapes without one are matched in order),
and in each pair of parts the same number of subpaths, each with the same number of segments, open or closed alike.
A play triangle and two pause bars do not match as drawn. Draw the triangle as two shapes that meet, each with four
corners, and they do.

```xml title="test/fixtures/theme_animation/icons/play.svg"
<svg viewBox="0 0 24 24">
  <path d="M 7 4 L 13.5 8 L 13.5 16 L 7 20 Z M 13.5 8 L 20 12 L 20 12 L 13.5 16 Z"/>
</svg>
```

```xml title="test/fixtures/theme_animation/icons/pause.svg"
<svg viewBox="0 0 24 24">
  <path d="M 6 4 L 10 4 L 10 20 L 6 20 Z M 14 4 L 18 4 L 18 20 L 14 20 Z"/>
</svg>
```

`lux-theme check` names the first part that differs. A morphing part can have up to 256 segments.

A `path` keyframe names an icon that your theme may replace, or one of its decorations. A `clip` keyframe names a
decoration. In a `path` track of a slot that has icons, `from` and `to` stand for those icons. The `volume` slot has
three icons, so it accepts only these two names:

```json title="test/fixtures/theme_animation/volume.json"
{
  "animations": {
    "volume": {
      "duration_ms": 180,
      "tracks": [
        { "target": "icon", "property": "path",
          "keyframes": [{ "at": 0, "value": "from" }, { "at": 1, "value": "to" }] }
      ]
    }
  }
}
```

The three icons need matching topology. Here each has a speaker and two shapes beside it, which shrink or cross as
the volume changes:

```xml title="test/fixtures/theme_animation/icons/volume-on.svg"
<svg viewBox="0 0 24 24">
  <path d="M 3 9 L 7 9 L 12 4 L 12 20 L 7 15 L 3 15 Z"/>
  <path id="near" d="M 14 9 L 16 9 L 16 15 L 14 15 Z"/>
  <path id="far" d="M 18 6 L 20 6 L 20 18 L 18 18 Z"/>
</svg>
```

```xml title="test/fixtures/theme_animation/icons/volume-low.svg"
<svg viewBox="0 0 24 24">
  <path d="M 3 9 L 7 9 L 12 4 L 12 20 L 7 15 L 3 15 Z"/>
  <path id="near" d="M 14 9 L 16 9 L 16 15 L 14 15 Z"/>
  <path id="far" d="M 16 12 L 16 12 L 16 12 L 16 12 Z"/>
</svg>
```

```xml title="test/fixtures/theme_animation/icons/volume-off.svg"
<svg viewBox="0 0 24 24">
  <path d="M 3 9 L 7 9 L 12 4 L 12 20 L 7 15 L 3 15 Z"/>
  <path id="near" d="M 14 9.5 L 15.5 8 L 22 14.5 L 20.5 16 Z"/>
  <path id="far" d="M 20.5 8 L 22 9.5 L 15.5 16 L 14 14.5 Z"/>
</svg>
```

### Drawing a stroke in a loop

A spinner turns, and its arc grows and shrinks as it goes. Under reduced motion it fades in and out instead.

```json title="test/fixtures/theme_animation/loading.json"
{
  "animations": {
    "loading": {
      "duration_ms": 1200,
      "tracks": [
        { "target": "icon", "property": "rotate",
          "keyframes": [{ "at": 0, "value": 0, "easing": "linear" }, { "at": 1, "value": 360 }] },
        { "target": "icon.arc", "property": "trim",
          "keyframes": [{ "at": 0, "value": [0, 0.1] }, { "at": 0.5, "value": [0, 0.75] },
                        { "at": 1, "value": [0, 0.1] }] }
      ],
      "reduced": {
        "duration_ms": 1600,
        "direction": "alternate",
        "tracks": [
          { "target": "icon", "property": "opacity",
            "keyframes": [{ "at": 0, "value": 1 }, { "at": 1, "value": 0.4 }] }
        ]
      }
    }
  }
}
```

The track on `icon.arc` needs a part with that `id`:

```xml title="test/fixtures/theme_animation/icons/spinner.svg"
<svg viewBox="0 0 24 24">
  <path id="arc" fill="none" stroke="currentColor" stroke-width="2.5" stroke-linecap="round"
        d="M 12 3 C 17 3 21 7 21 12 C 21 17 17 21 12 21 C 7 21 3 17 3 12 C 3 7 7 3 12 3 Z"/>
</svg>
```

### A spring with a stagger

The items of the controls grow into place one after another, each on a spring. A track over several targets starts
each target `stagger_ms` after the one before, up to 400 ms after the first.

```json title="test/fixtures/theme_animation/stagger.json"
{
  "animations": {
    "controls.show": {
      "duration_ms": 260,
      "tracks": [
        { "target": "items", "property": "scale", "stagger_ms": 24,
          "keyframes": [{ "at": 0, "value": [0.8, 0.8],
                          "easing": { "spring": { "stiffness": 320, "damping": 24, "mass": 1 } } },
                        { "at": 1, "value": [1, 1] }] }
      ]
    }
  }
}
```

### Changing a colour

The underline of the captions icon takes the accent colour and returns to its own. It starts and ends at rest, so it
is right in both directions. Colours move along a path in OKLCH, so a change between two hues does not pass through
grey.

```json title="test/fixtures/theme_animation/captions-toggle.json"
{
  "animations": {
    "captionsToggle": {
      "duration_ms": 320,
      "tracks": [
        { "target": "icon.underline", "property": "stroke",
          "keyframes": [{ "at": 0, "value": "{color.control.foreground}" },
                        { "at": 0.5, "value": "{color.accent.played}" },
                        { "at": 1, "value": "{color.control.foreground}" }] }
      ]
    }
  }
}
```

```xml title="test/fixtures/theme_animation/icons/captions.svg"
<svg viewBox="0 0 24 24">
  <path d="M 3 4 L 21 4 L 21 17 L 3 17 Z M 5 6 L 5 15 L 19 15 L 19 6 Z"/>
  <path id="underline" data-token="color.control.foreground" fill="none" stroke="currentColor" stroke-width="2"
        d="M 6 21 L 18 21"/>
</svg>
```

An easing between two colours that bends so sharply that samples cannot follow it is rejected.

## Reduced motion

When a person asks their device for less motion, a slot plays its `reduced` variant if you wrote one, and
nothing otherwise: a transition jumps to its end, and a loop shows the still icon. You cannot switch this off.

A `reduced` variant has its own `tracks` and `duration_ms`, and a reduced loop can set `direction`. It cannot set
`delay_ms`, and its tracks can only animate `opacity`, `fill`, `stroke` and `stop_color`. Write one for `loading` and
`buffering`, so that waiting still looks different from a stopped player.

## Limits

| Limit | Value |
|-------|-------|
| Animations in a slot | 1 |
| Tracks in an animation | 1 to 16 |
| Keyframes in a track | 2 to 16 |
| Stagger across all targets of a track | 400 ms |
| Flashes of a track in any second | 3 |
| Segments in a morphing part | 256 |

`lux-theme check` bounds each `stagger_ms` step at 200 ms, and players cap the total at 400 ms.

A flash is a pair of opposing changes of at least 0.1 in opacity or in the lightness (relative luminance) of a
colour. `lux-theme check` rejects a track that flashes more often.

A loop has no end state to rest on, so every colour in a loop must reach a contrast of 3:1 against
`color.surface.base` in every palette.

Three more rules keep an animation from getting in a person's way. Players have to follow them, whatever a theme says:

- Animation moves what is drawn. The control's place in the layout, its hit target and its focus ring stay where
  they are, so a control works from the first frame of its animation.
- Drawing is clipped to the player.
- On a device that is short of memory, saving power or running hot, and whenever a video frame arrives late
  during an animation, the player skips to the end of transitions and shows still icons for loops.

## From Lottie

If you draw in a tool that exports Lottie, `lux-theme import-lottie` turns one export into the animation of one slot.
It runs on your machine. The player never contains a Lottie runtime.

```sh
lux-theme import-lottie --slot playPause -o my-theme play-pause.json
```

The command writes `my-theme/animation.json`, and any decorations the animation needs under `my-theme/decorations/`.
Copy the `animation` member into `animations.playPause` of `theme.json`, and the entries of `decorations` into the
`decorations` member, then run `lux-theme check` on the theme. The converter does not edit your manifest.

What it reads:

- Shape layers with a transform (opacity, rotation, scale and position), path keyframes, trim paths, fills,
  strokes and gradients, and their easing curves.
- The composition's frame rate and in and out points set `duration_ms`. A keyframe's time becomes `at`.
- Name a layer for what it animates: `icon`, `items`, `knob`, `track`, `preview`, `region.<name>`,
  `decoration.<name>`, or the `id` of a part of the icon. Two layers cannot animate the same target.
- Name each path of a morphing layer with the `id` of its part.
- Position keyframes become `translate` as fractions of the composition, measured from the layer's resting position.
  A layer turns about its position, which becomes `origin` when it is not the centre.

A path animation becomes a `path` track. The first and last keyframe refer to the icons of the slot (`play` and
`pause` for `playPause`, `from` and `to` for `volume`), so your theme must draw those icons with the same outline as
the Lottie file. Every other keyframe becomes a decoration called `morph_<layer>_<n>`. A closed Lottie path with *n*
points has *n* segments, because its last segment returns to the first point. Draw the matching icon with that
closing segment written out.

A Lottie colour is a literal value, and a theme colour is always a token. Map each colour with `--colour`:

```sh
lux-theme import-lottie --slot loading --colour '#ff3b30={color.accent.played}' \
  --colour '#ffffff={color.text.primary}' -o my-theme loading.json
```

A colour with no mapping is an error that names the colour.

The converter refuses what a theme cannot play, and each error names the feature and where it is in the file:

| Feature | Rule |
|---------|------|
| Expressions | `lottie.expression` |
| Image, text, solid, null, audio, camera and precomposition layers, and image assets | `lottie.layer.type`, `lottie.assets` |
| Effects | `lottie.effects` |
| Mattes and masks | `lottie.matte`, `lottie.mask` |
| Time remapping, layer start times and time stretch | `lottie.time_remap`, `lottie.layer.timing` |
| Layer parenting and separate position dimensions | `lottie.parent`, `lottie.position.split` |
| Hold keyframes | `lottie.keyframe.hold` |
| Animated group transforms, rectangles, ellipses and stars | `lottie.group.transform`, `lottie.shape.geometry` |

The converter does not write a `reduced` variant. Add one by hand, as described in
[Reduced motion](#reduced-motion).

## See also

- [ADR-0069](../adr/0069-load-every-look-from-a-theme-folder-through-one-resolver-in-umbra.md), which defines
  the theme folder and the rules above
- [Theme format reference](../reference/theme-format.md), which is generated from the contract
- [Theme contract, schema and examples](../../design/contract/README.md)
- [Accessibility](accessibility.md), for how reduced motion reaches the player on each platform
