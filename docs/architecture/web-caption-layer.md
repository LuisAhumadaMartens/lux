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

Both are in the package's public exports. `LuxCaptions` is created from a `LuxPlayer`, and `CaptionLayer` takes any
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
  A cue in vertical writing mode limits its height instead.
- The two axis placements of the document give the box's position. A placement in per cent is a fraction of the safe
  rectangle, and a placement in lines is a number of line heights, measured from the cue's font size. The anchor says
  which point of the box sits at the position.
- The layer measures each box once per repaint, keeps it inside the safe rectangle, moves it above the controls, then
  moves overlapping `flow` cues apart along the block axis. A cue whose placement is `fixed` is not moved by the
  controls or by other cues. Boxes are written as pixel offsets, so a `ResizeObserver` on the container repeats the
  step when the container changes size.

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

The element reports where the controls begin with `setControlsTop(px)` in the container's coordinates, and `null`
when the chrome is hidden (`modes.chrome_visible` is false). While a number is set and the document's
`avoid_controls` is true, no `flow` cue extends below it, and a cue returns to its own place when the value is `null`.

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
| `web/lux_captions.test.mjs` | The binding against a fake module |
| `tools/site/scripts/caption-layer.browser.test.mjs` and `player-element.browser.test.mjs` | Real layout in headless Chromium (the element's tests cover its wiring): placement within one CSS pixel of the document at three viewport sizes, wrapping, roll-up reuse, preference overrides, controls avoidance, resizing and the idle loop |
| `CaptionFrameTest` (`test/umbra/player_ui/caption_frame_test.cc`) | The projector, with the golden documents in `test/umbra/player_ui/caption_golden/` made from the real WebVTT parser and CEA-608 decoder. A missing golden is recorded on the first run, so delete a file to record it again. |
| `CApiCaptionTest` (`test/c_api/c_api_caption_test.cc`) | Handles, arguments, the size protocol, versions and release |

## In the element

`<lux-player>` creates the layer when it creates its UI and drives it from the text track modes, as
[the element](web-player-element.md) describes. A `LuxCaptions` binding is created with `LuxCaptions.create(player)`
and is released with the player.

## Not yet covered

- Bitmap cues appear in the document with their geometry only. Pixels do not cross the ABI.
- Region scroll state has no source in the cue model, so the document carries none.
- Mirroring captions to native text tracks during picture-in-picture stays with #354.
