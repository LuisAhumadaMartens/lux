# Web caption layer

[ADR-0035](../adr/0035-text-cue-model-styling-and-ass-renderer.md) resolves cue timing, placement and style in Umbra
and leaves shaping and painting to each renderer. The desktop compositor shapes glyphs itself. A browser shapes and
wraps text better than any code of ours, so the web renderer receives the cue model and lets the browser paint it. The
[caption frame](ui-projection.md#caption-frames) is the document that crosses the C ABI. This page describes the two
modules on the web side.

## Pieces

| Module | What it does |
| --- | --- |
| `web/lux_captions.mjs` (`LuxCaptions`) | Binds `lux_player_take_caption_frame` and `lux_player_read_caption_frame`. `take()` returns `{changed, version, showing, cueCount}`. `read()` returns the parsed document and parses once per version. One binding per player, released with it. |
| `web/caption_layer.mjs` (`CaptionLayer`) | Paints a document into a container: one element per cue, placed in the safe rectangle. It owns the per-frame loop that polls a source. |
| `web/caption_mirror.mjs` (`CaptionMirror`) | Copies the showing cues into a native text track while picture-in-picture is active. |

All three are in the package's public exports. `LuxCaptions` is created from a `LuxPlayer`, and `CaptionLayer` takes any
object with `take()` and `read()`, so the layer is tested against recorded documents with no engine.

## The loop

`CaptionLayer.setShowing(true)` starts one `requestAnimationFrame` loop. Each frame calls `source.take()`. When the
version differs from the one painted, it calls `source.read()` and repaints. `setShowing(false)` cancels the pending
frame, removes every cue element and forgets the painted version. While nothing is showing the layer makes no call to
the source and asks for no frame. The element decides what "showing" means: at least one caption or subtitle track in
mode showing, which is what `frame.showing` reports.

## Painting

The layer builds one `safe` element inside its container, inset by `safe_area.inset_percent` on every side. Each cue
is an absolutely positioned child of it:

- The cue element is as wide as its content up to `extent` per cent of the safe rectangle, so the browser wraps lines.
  A cue in vertical writing mode limits its height instead, and takes the CSS writing mode `vertical-rl` or
  `vertical-lr` from the document's `writing_mode`.
- The two axis placements of the document give the box's position. A placement in per cent is a fraction of the safe
  rectangle, and a placement in lines is a number of line heights, measured from the cue's font size. The anchor says
  which point of the box sits at the position.
- The layer measures each box once per layout, keeps it inside the safe rectangle and moves overlapping `flow` cues
  apart along the block axis. A vertical cue tries the direction in which its lines progress first. A
  `ResizeObserver` on the container repeats the step when the container changes size.
- After applying the position offset, the layer checks for overlap with visible UI. A fixed cue moves when UI
  intersects its painted box. Cues sharing a region move together with their painted background.

Colours and sizes come from the design tokens (`--lux-player-captions-font_size`, `--lux-player-captions-text` and
`--lux-player-captions-window`). The author's value for a run (bold, italic, underline, colour, size and family)
replaces the token. A non-null member of `preferences` replaces the author's value for that member and nothing else:

| Member | Effect |
| --- | --- |
| `enabled` false | No cue is painted |
| `font_size_scale` | Scales the base size and every run's own size |
| `font_family` | Replaces the family of the cue and of every run; `small_caps` sets `font-variant` |
| `text_color`, `text_opacity` | Replace the run colour; an opacity alone keeps the author's colour and mixes it with transparent |
| `background_color`, `background_opacity` | Replace the colour behind the text of each run |
| `window_color`, `window_opacity` | Colour of the cue box itself |
| `edge_style` | Sets `text-shadow` from the same tokens |
| `position_offset_percent` | Moves the group of `flow` cues by that fraction of the safe height, within the safe rectangle and above the controls |

## Controls

The element reports the visible bounds of controls, menus, ad bands, theme decorations, status panels, and slotted
overlays in caption-layer CSS pixels. The control bar, and each region of a theme layout, is one rectangle: its own
box when it paints a surface, and otherwise the bounds of its visible controls and decorations. The element reads
the bounds during the active caption frame loop, including while playback is paused. A caller using the standalone
layer can provide an `occupiedRects` callback or submit a snapshot with `setOccupiedRects(rectangles)`. A snapshot
replaces the callback. The existing `setControlsTop(px)` method reserves a full-width strip for flow captions and
releases it when passed `null`.

With `avoid_controls` enabled, the closest clear placement wins. Equally close positions resolve upward and then
leftward. Moves ease out over 135 ms. A clear target tolerates one CSS pixel of drift. A collision moves a cue at
once, and any other move, such as the return home, waits for 100 ms first. Reduced motion applies the target
immediately. The rules and safe-area fallback are specified in
[ADR-0087](../adr/0087-move-captions-around-visible-ui.md).

## Reconciling

Cue elements are keyed by cue identifier. A cue with the same identifier and the same document keeps its element. A
cue that changes under one identifier updates in place. Each line of a cue is its own block element, and a line whose
runs and style did not change is moved to the new cue instead of being created again. A CEA-608 roll-up replaces its
cue with each scroll and keeps the elements of the rows that stay.

A fade-in starts through the Web Animations API when a cue first appears and not when it repaints.

## Tests

| Suite | What it holds |
| --- | --- |
| `web/caption_layer.test.mjs` | Placement, overrides, avoidance, reconciliation and the loop, against a fake DOM and the recorded documents |
| `web/caption_mirror.test.mjs` | The mirror against a fake video: cue times, alignment, escaping, in-place updates, track reuse, stop and dispose |
| `web/lux_captions.test.mjs` | The binding against a fake module |
| `tools/site/scripts/caption-layer.browser.test.mjs` and `player-element.browser.test.mjs` | Real layout in headless Chromium (the element's tests cover its wiring): placement within one CSS pixel of the document at three viewport sizes, wrapping, roll-up reuse, preference overrides, controls avoidance, resizing and the idle loop |
| `CaptionFrameTest` (`test/umbra/player_ui/caption_frame_test.cc`) | The projector, with the golden documents in `test/umbra/player_ui/caption_golden/` made from the real WebVTT parser and CEA-608 decoder. A missing golden is recorded on the first run, so delete a file to record it again. |
| `CApiCaptionTest` (`test/c_api/c_api_caption_test.cc`) | Handles, arguments, the size protocol, versions and release |

## In the element

`<lux-player>` creates the layer when it creates its UI and drives it from the text track modes, as
[the element](web-player-element.md) describes. A `LuxCaptions` binding is created with `LuxCaptions.create(player)`
and is released with the player.

## Picture-in-picture mirror

The inline overlay stays on the page. Browsers that support captions in the
[native picture-in-picture window](web-player-element.md#fullscreen-and-picture-in-picture) draw them from the
video's own text tracks.
`web/caption_mirror.mjs` (`CaptionMirror`) copies the showing cues into one native `captions` track on the `<video>`
while the picture-in-picture state machine asks for it (the `SET_CAPTION_MIRRORING` effect, honouring
`ui.pip.mirror_captions`). It takes the same source as the layer and is in the package's public exports.

- `start()` adds the track on first use, sets its mode to `showing` and polls the source every 100 ms with a timer,
  because a page that is hidden behind the window can stop `requestAnimationFrame`. A poll that sees the version it
  already mirrored reads nothing.
- Each cue becomes a `VTTCue` keyed `track:id` with the document's start and end times, its alignment and its
  writing mode: `vertical` is `rl` for `vertical_rl`, `lr` for `vertical_lr` and empty otherwise. Text is escaped, so the native track never parses markup. A cue that changes under one identifier
  updates in place and a cue that leaves the document is removed.
- No cue is mirrored while `showing` is 0 or the resolved preferences set `enabled` to false.
- `stop()` removes every cue, sets the mode to `disabled` and cancels the timer. A browser cannot remove a track, so
  the track is kept per video and reused, and re-entering picture-in-picture never leaves duplicate cues.
- Styling in the native window is the browser's. Run colours, fonts, regions, fades, ruby and bitmap cues do not cross,
  and the browser places each cue itself.

## Not yet covered

- Bitmap cues appear in the document with their geometry only. Pixels do not cross the ABI.
- Region scroll state has no source in the cue model, so the document carries none.
