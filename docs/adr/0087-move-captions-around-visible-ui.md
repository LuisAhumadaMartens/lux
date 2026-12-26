# 0087 — Move captions around visible UI

- **Status:** Accepted on merge
- **Date:** 2026-12-26
- **Deciders:** Lux maintainers
- **Definition issue:** #2256, extending #140 and decision 56

## Context

A single bottom inset describes a full-width control bar. A floating menu, a badge beside a cue or a centred play
button can have the same top edge and cover different parts of the picture. The headless UI knows which parts are
visible. Each renderer knows where those parts ended up after text measurement, theme layout and clipping.

## Decision drivers

Keep authored placement whenever it fits, respect the safe area and preserve cue identity while the UI changes.
A paused video still needs to respond to menus. Geometry therefore uses the presentation clock.

## Considered options

1. Reserve a strip for each visible part. This displaces captions beside a small control.
2. Send platform rectangles back through the player and republish the cue document. This couples DOM and native
   measurement to media state and gives multiple views of one player conflicting geometry.
3. Resolve collisions in each view from its measured rectangles, with one placement and motion contract.

## Decision

Use option 3. On each layout, the view collects the bounds of visible UI from the shared UI state and theme layout.
Count control surfaces, menus, ad controls, badges and decorations. Clip each to the presentation viewport and
express it in the caption layer's logical coordinates. Empty bounds, invisible containers and the video itself
occupy no space. Each view owns its snapshot. A Penumbra port and the caption document need no new state.

A visible control occupies its whole target, not only the pixels it paints. A control bar or theme region is one
obstacle. It occupies its painted surface when it has one, and otherwise the bounding box of its visible controls,
text and decorations. A caption therefore never rests in a gap between the controls of one bar, and cues of
different widths take the same place above it. A transparent container that only positions unrelated items, such as
the ad band or an app's overlay, contributes each visible item separately.

First lay out the caption as usual, including authored placement and user preferences. Take its painted rectangle
as its home. Keep lines in a region and rows of a caption window together. If the home intersects an obstacle,
find the smallest translation inside the safe area that clears all obstacles. Touching edges are clear. Candidate
coordinates are the home, safe edges and the near and far edges of each obstacle offset by the cue's extent.
Minimise squared distance, then choose the highest candidate, then the leftmost. If no translation can clear the
UI, keep the caption inside the safe area and preserve its content. A home that intersects nothing stays where the
layout put it. Disabling avoidance restores normal layout.

Reserve the homes of groups that already clear the UI first. Preserve intentional overlaps between authored
groups. For groups that were apart, include each settled target when placing the next group.

Track the displacement by cue or region identity. Show a newly observed cue at its first target. A collision at the
current target forces a move, which starts at once. While the current target stays clear and inside the safe area,
a closer target is only an improvement. Ignore it when it differs by at most one logical unit and is not the home.
Otherwise hold the current target for 100 ms before moving. The hold covers the return home and a partial return,
such as a menu closing above a control bar that stays. Once the hold has elapsed, follow further improvements
without a new hold until the target settles, so a caption tracks UI that slides away. Use cubic ease-out over
135 ms, retargeting from the current displayed position. Honour reduced motion by applying the target directly.
Discard motion state when its cue ends or the view is detached.

The contract adds no setting, no player API and no Penumbra state. `text.layout.avoid_controls` keeps its meaning
and switches the whole behaviour. Each renderer gains only what a host needs to report UI that the SDK cannot see,
or to place captions that the host paints:

- Web: `CaptionLayer` takes an `occupiedRects` callback, or a snapshot through `setOccupiedRects()`, in caption-layer
  CSS pixels. `setControlsTop()` keeps its meaning for existing callers. `<lux-player>` measures its own parts and
  its `overlay` slot and needs no call.
- Apple: `luxCaptionObstacle()` marks a SwiftUI view in the player's overlay. `LuxVideoView` takes view-local
  rectangles through `avoidingCaptionObstacles(_:)`, and `LuxVideoUIView` through `captionObstacles`, for hosts that
  build their own controls.
- Android: `LuxPlayerView` has an overload with a `captions` slot that receives the view's `LuxCaptionLayoutState`.
  `LuxPlayerChrome` accepts that state, `Modifier.luxCaptionObstacle()` registers host UI, and
  `rememberLuxCaptionOffsets()` applies the placement and motion to rectangles that the host measured. The slot
  exists because the SDK does not paint captions on Android yet (#192). The built-in painter will use the same state.
- Desktop: nothing. The compositor paints every element itself.

## Consequences

Renderers can measure native text and UI at their actual size. The numeric layout and timing cases can run without
a display or a media clock. New painted UI must participate in the occupied rectangle snapshot. System-owned
picture-in-picture continues to use its native caption presentation.

Four renderers implement the same placement and timing in their own language. Each keeps the same numeric cases in
its tests, and a change to this contract changes all four. A caption beside a sparse region, such as a single
centred play button, still keeps its place, because the region occupies only the bounds of what it shows.

## References

- [Text layout and styling](0035-text-cue-model-styling-and-ass-renderer.md)
- [Shared UI driver](0051-drive-the-headless-ui-from-one-shared-driver-and-project-it-over-the-c-abi.md)
