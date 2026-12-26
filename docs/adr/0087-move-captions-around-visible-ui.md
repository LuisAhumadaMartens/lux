# 0087 — Move captions around visible UI

- **Status:** Proposed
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

Use option 3. On each layout, the view collects the painted bounds of visible UI from the shared UI state and theme
layout. Count control surfaces, menus, ad controls, badges and decorations. Clip each to the presentation viewport
and express it in the caption layer's logical coordinates. Empty bounds, invisible containers and the video itself
occupy no space. A transparent layout container contributes the bounds of its visible children. Each view owns its
snapshot. A Penumbra port and the caption document need no new state.

First lay out the caption as usual, including authored placement and user preferences. Take its painted rectangle
as its home. Keep lines in a region and rows of a caption window together. If the home intersects an obstacle,
find the smallest translation inside the safe area that clears all obstacles. Touching edges are clear. Candidate
coordinates are the home, safe edges and the near and far edges of each obstacle offset by the cue's extent.
Minimise squared distance, then choose the highest candidate, then the leftmost. If no translation can clear the
UI, keep the caption inside the safe area and preserve its content. Disabling avoidance restores normal layout.

Reserve the homes of groups that already clear the UI first. Preserve intentional overlaps between authored
groups. For groups that were apart, include each settled target when placing the next group.

Track the displacement by cue or region identity. Show a newly observed cue at its first target. Move to a clear target immediately on a new collision. Keep an
already clear target when its replacement differs by at most one logical unit. When the home becomes clear, hold
the displaced target for 100 ms before returning. Use cubic ease-out over 135 ms, retargeting from the current
displayed position. Honour reduced motion by applying the target directly. Discard motion state when its cue ends
or the view is detached.

## Consequences

Renderers can measure native text and UI at their actual size. The numeric layout and timing cases can run without
a display or a media clock. New painted UI must participate in the occupied rectangle snapshot. System-owned
picture-in-picture continues to use its native caption presentation.

## References

- [Text layout and styling](0035-text-cue-model-styling-and-ass-renderer.md)
- [Shared UI driver](0051-drive-the-headless-ui-from-one-shared-driver-and-project-it-over-the-c-abi.md)
