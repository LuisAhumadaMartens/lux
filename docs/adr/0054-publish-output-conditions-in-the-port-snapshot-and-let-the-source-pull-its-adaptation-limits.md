# 0054 — Publish output conditions in the port snapshot and let the source pull its adaptation limits

- **Status:** Accepted
- **Date:** 2026-12-08
- **Deciders:** @LuisAhumadaMartens
- **Definition issue:** #997

## Context

ADR-0033 removes renditions before any selection rule votes: those above the decoder's capability, above the
viewport in device pixels, above `abr.max_height` and `abr.max_bitrate_bps`, above the data-saver and CMSD limits,
and above the ADR-0029 drop trigger. `umbra::abr::FilterRenditions` implements every one of these caps, and
`FilterPolicy` has a field for each.

Nothing fills the fields that depend on the output.

- `AdaptiveSource::ApplyAutomaticRendition` builds each decision with `abr::ReadFilterPolicy(settings, true, 0)`. The
  viewport height is the literal zero, which means "no cap", and `decode_drop_max_height` is never set.
- The reference player detects the drop trigger as ADR-0029 asks: `DropAttribution` counts decode-late drops over
  tumbling windows and `DecoderChainObserver::OnDropTrigger` fires. The event stops there. The port contract has
  no way to tell Umbra, and ADR-0029 left "that event" to a later issue.
- The live preferences `abr.enabled` and `abr.cap_to_viewport` are read by nobody. The source holds at most a
  settings snapshot taken at load, and `SourceRouter` does not pass even that, so `abr.max_height` and
  `abr.max_bitrate_bps` do nothing either. That last point is a missing assignment, not a design question, and is
  listed with the follow-up work.

The effect is visible. On the web demo built from `main`, in a 1280 by 900 page, the Akamai Big Buck Bunny DASH
stream reaches the 3840 by 2160 rendition after about 20 seconds, because bandwidth is the only input. On a phone
the same choice costs memory and battery for pixels nobody sees, and on a desktop without hardware decoding it drops
frames, which nothing then corrects.

What has to be decided is the data flow, not the policy:

1. Which layer knows how large the video is shown, and how the value reaches Umbra.
2. How the drop trigger crosses the port contract, and what Umbra needs to know to act on it when the frames that
   are being dropped were chosen up to `buffer.forward_goal_ms` (30 s) ago.
3. How the live preferences and the output conditions reach a source that runs behind the `SampleSource` interface.
4. How long each value lives: across seeks, across a recreated port player and across loads.

Facts that constrain the answer:

- The public API has the shape of `HTMLMediaElement`, which has no size input. The element is laid out by its page.
- `Player::SetBounds` carries bounds from Umbra to a punch-out port. Nothing calls it: the web port's element and
  the desktop window's presenter are sized by their owners, not by Umbra.
- Every port in the roadmap owns its output surface: the `<video>` element, the window's presenter, an Android
  `SurfaceView`, an Apple display layer.
- `Player::GetSnapshot` is already read on the control sequence, at every time update and whenever the state
  machine re-evaluates. It returns values, so a port answers from what it has cached.
- The source already pulls from the state machine through `SampleSink`: `PlaybackPosition`, `PlaybackRate` and
  `TakeBufferStarvation` are read at the moment a request or a decision needs them. All of it runs on the control
  sequence.
- A port player can be replaced during a presentation (`RecoveryHint::kRecreate`). The source and its ticket
  survive that.

## Decision drivers

- **No application code.** The demo, `lux-cli` and any embedder get the caps without calling anything.
- **One mechanism.** Display size, decode health and the live preferences travel the same way, with no new thread
  and no new callback.
- **Correct with a long forward buffer.** Acting on a drop report must not depend on guessing which rendition is at
  the decoder.
- **Ports report facts.** A port says what it shows and what it could not decode in time. It does not know the
  rendition ladder and takes no decision about it.
- **Testable on the host.** The whole path runs under GoogleTest with the fake port and the fake source.

## Considered options

- **A. The application pushes the display size.** A public `SetViewport` call (and its C and JavaScript forms) that
  the embedder, or each UI layer on its behalf, calls on every resize.
- **B. The port sends events.** New `PlayerEvent` details, `OutputResized` and `DecodeOverloaded`, delivered through
  `PlayerCallbacks`.
- **C. The port publishes levels in its snapshot, Umbra keeps the presentation's view, and the source pulls its
  limits at each decision.** The chosen option.
- **D. Umbra evaluates the drop trigger itself** from attributed counters in the snapshot, replacing the detector in
  the reference player.

## Decision

Option C.

### Output conditions are levels in the snapshot

`PlaybackSnapshot` gains `OutputConditions output`:

| Field | Meaning | Unknown |
|-------|---------|---------|
| `display_width`, `display_height` | A box in device pixels such that fitting the video inside it, keeping its aspect ratio, gives the size at which the port draws the video. A port that letterboxes reports its video area. A port that crops reports the drawn size. | Both zero: the port does not present the video itself (texture output drawn by the application, a headless port), has no video track, or the output is hidden or not laid out. |
| `overload_height` | The smallest coded height of the video that the port was decoding when its ADR-0029 drop trigger fired, over the life of this port player. | Zero: the trigger has not fired. |

Rules for a port:

- The two display values are both zero or both positive, and never negative.
- `overload_height` starts at zero. Once positive it never rises and never returns to zero. Seek and Flush do not
  reset it, unlike the frame counters.
- `GetSnapshot` stays cheap. A port caches the size when its surface tells it (a resize observer, a window event)
  and does not query layout inside the call.

These are levels, not events. A level can be read late or twice and still be right, needs no ticket and no
ordering against state changes, and costs nothing when nobody reads it.

The field is an additive value whose default (unknown, no overload) keeps the behaviour of every existing port, so
`penumbra::kApiVersion` does not change, under the rule in the port contract.

### Why the overload carries a height

ADR-0029 says that when the trigger fires "Umbra asks ABR to cap the resolution below the current rendition". With
the forward buffer of ADR-0049 there are two current renditions: the one being fetched, and the one at the decoder,
which was fetched up to 30 seconds earlier. Capping below the first is wrong in both directions. If ABR has since
moved down, the cap overshoots. If it has moved up, the cap leaves the failing height eligible.

The port knows the height it was decoding, so it reports that. The cap is then "below the height that failed", and
two properties follow without any timer in Umbra:

- **Repeated triggers are harmless.** While the buffered media of the failing height plays out, the port's detector
  may fire again every window. It reports the same height, and the level does not move.
- **A lower cap needs new evidence.** The level drops again only when media of a lower height has reached the
  decoder and has failed there too.

This amends ADR-0029 in two places. Step 1 of the trigger is a cap below the reported height, not below the
rendition being fetched. And the cap lasts for the presentation: a new load starts without it. Steps 2 and 3 (the
next decoder candidate at the lowest rung, then "degraded") are unchanged, and the lowest rung is now a condition
the source can see: the overload height is at or below its lowest rendition.

The detector stays in the port, as ADR-0029 decided. A port without attribution, such as the web port, feeds the
same `DropAttribution` from the element's frame counters.

### Umbra keeps the presentation's view

A port player's levels start again when the player is recreated. The presentation's must not.
`umbra::pipeline::OutputConditionsTracker` holds the view for one presentation:

| Report from the port | Effect |
|----------------------|--------|
| A display with both values positive | Replaces the display. |
| An unknown or malformed display | Ignored: the last known display stays. A hidden tab or a minimised window does not lift the cap, and does not push the selection to the lowest rendition either. |
| An overload below the held one, or the first overload | Replaces the overload. |
| An overload above the held one, or zero | Ignored. |
| A new load | Everything is forgotten. |

Seeks and recreated port players change nothing. The state machine feeds the tracker from every snapshot it reads.

### The source pulls its limits

`SampleSink` gains `AdaptationLimitsFor(ticket)`, next to the three values the source already pulls. It returns
`umbra::pipeline::AdaptationLimits`:

| Field | Source |
|-------|--------|
| `automatic` | `abr.enabled`, read live. False keeps the selected rendition. |
| `cap_to_display` | `abr.cap_to_viewport`, read live. |
| `output` | The tracker's view, after the state machine has read a fresh snapshot for this call. |

The state machine takes the two preferences from a hook in its configuration, which the player sets to read its
settings store, and overwrites `output` itself. A stale ticket, a shut-down machine or a sink without a machine
answers with no value, and the source then decides as it does today.

`abr.max_height` and `abr.max_bitrate_bps` apply at the next load, so they keep travelling in the settings snapshot
that the source receives when it is created.

Pulling at the decision means that a preference changed in a settings panel, a window dragged to another size and a
trigger that fired a moment ago are all in the next decision, with no notification to lose and nothing to
invalidate.

### From limits to the filter

`abr::ApplyOutputCaps(output, cap_to_display, renditions, policy)` writes the three output-dependent fields of
`FilterPolicy` from the limits and the shapes of the candidate renditions. The filter is unchanged, and the ABR
library receives values and does not depend on the pipeline.

- **Viewport height.** `FittedHeight` fits the shape of the tallest candidate into the display box and rounds up:
  `min(display_height, ceil(display_width × content_height / content_width))`. A 1179 by 2556 phone screen in
  portrait shows 16:9 video 664 pixels high, not 2556. Without a display, or with `cap_to_display` false, the
  height is zero and the filter applies no cap. The filter then admits the smallest rendition that covers the height.
- **Overload cap.** `OverloadCap` returns the tallest candidate height strictly below the overload height. When no
  candidate is below it, the cap is the lowest candidate height, so the trigger can never remove every rendition.

### When a change takes effect

- The source decides after each video transfer, so a new limit applies from the next segment it requests.
- The first segment of a presentation is chosen before a port player exists, from `abr.default_bandwidth_bps`. It is
  not capped by the display. The first decision after it is.
- Media already buffered plays out. A larger display therefore sharpens after the forward buffer, as an ordinary
  up-switch does. That is deliberate: replacing buffered media to gain resolution would spend the network twice.
- An overload is different, because the buffered media is the media that fails. Once ADR-0053's track restart is
  in the state machine, a lowered overload cap replaces the forward buffer of the video track the way a manual
  choice does. Until then it applies to the next fetch.

### What each port reports

- **Web.** The controller observes the element's content box in device pixels (`devicePixelContentBoxSize` where
  the browser has it, the content rectangle times `devicePixelRatio` elsewhere), uses the picture-in-picture
  window's size while the video is shown there, and reports unknown while the element has no box or the page is
  hidden. The MSE player runs `DropAttribution` over the element's total and dropped frame counters and records the
  element's `videoHeight` when it fires.
- **Desktop.** The presenter's video area in pixels reaches the reference player through the video sink. The
  decoder chain's observer records the coded height of the configuration in force when the trigger fires.
- **A port that does not present** (texture output drawn by the application, a headless port) reports unknown.
  Such an application limits the selection with `abr.max_height`.

`Player::SetBounds` keeps its meaning: bounds that Umbra's embedder imposes on a punch-out surface. The display
box is what the port ended up showing, whoever decided it.

## Consequences

Good:

- The three inputs of ADR-0033 that had no source get one: the viewport, the drop trigger and the live preferences.
- An embedder writes no code for it, and a new port gets the caps by filling one struct.
- The drop trigger needs no state in Umbra beyond one integer, and is right with any buffer length.
- The contract version does not move, so ports in open pull requests are unaffected.
- Every rule is a pure function or a small class with host tests, and the conformance kit rejects a malformed report.

Bad:

- The cap is as fresh as the port's cache. A port that forgets to observe a resize keeps an old size, and nothing
  in Umbra can tell.
- The display box assumes a contain fit. A page that crops the video with `object-fit: cover` and reports the
  element's box gets a cap slightly below what it draws, unless the port reports the drawn size.
- A device that drops frames for a passing reason (a thermal throttle, another process) keeps its cap until the
  next load.
- The first segment can be above the display cap when the application raises `abr.default_bandwidth_bps`.

## Pros and cons of the options

### A. The application pushes the display size

- Good: no change to the port contract, and it also serves an application that draws texture frames itself.
- Bad: every embedder has to observe its own layout and call in, on every platform, and the default when it does not
  is the behaviour seen today. hls.js and Shaka Player read the element themselves for that reason.
- Bad: it says nothing about decode health, which only the port observes, so a second mechanism is still needed.
- Bad: fullscreen and picture-in-picture change the size from inside the UI layer or the browser, so the "one call
  on resize" becomes several observers in every SDK.

### B. The port sends events

- Good: Umbra hears of a change at once.
- Bad: an event needs a ticket rule (does a resize from before a seek still count?), an ordering against state
  changes, and a way to recover the value after a recreated player, none of which a level needs.
- Bad: a resize during a window drag is a burst of events on the control sequence for a value read once per
  segment.
- Bad: two new variants on every port's callback path, where the snapshot is one struct.

### C. Levels in the snapshot, a tracker, and a pull

- Good and bad as listed under the consequences.

### D. Umbra evaluates the drop trigger

- Good: one detector for all ports.
- Bad: it moves a decision ADR-0029 already made and code that already exists and is tested, to solve a problem the
  port can solve by reporting one number.
- Bad: the window restarts on events only the port sees (a decoder switch), and "frames due" is not a counter every
  port has.

## References

- [Adaptation limits](../architecture/adaptation-limits.md), [port contract](../architecture/port-contract.md) and
  [rendition filter](../architecture/abr-filter.md).
- [ADR-0029](0029-decoder-selection-and-fallback.md), "Dropped frames and the drop trigger";
  [ADR-0033](0033-abr-algorithm-and-bandwidth-estimation.md), "Caps before rules";
  [ADR-0049](0049-report-port-readiness-and-starvation-and-keep-the-forward-buffer-in-umbra.md).
- [hls.js: `capLevelToPlayerSize` and `capLevelOnFPSDrop`](https://github.com/video-dev/hls.js/blob/master/docs/API.md)
- [Shaka Player: `restrictToElementSize`](https://shaka-player-demo.appspot.com/docs/api/shaka.extern.html#.AbrConfiguration)
- [MDN: `ResizeObserverEntry.devicePixelContentBoxSize`](https://developer.mozilla.org/en-US/docs/Web/API/ResizeObserverEntry/devicePixelContentBoxSize)
- [MDN: `HTMLVideoElement.getVideoPlaybackQuality`](https://developer.mozilla.org/en-US/docs/Web/API/HTMLVideoElement/getVideoPlaybackQuality)
