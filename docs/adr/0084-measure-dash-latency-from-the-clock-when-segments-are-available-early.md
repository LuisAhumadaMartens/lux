# 0084 — Measure DASH latency from the clock when segments are available early

- **Status:** Accepted
- **Date:** 2026-12-25
- **Deciders:** @LuisAhumadaMartens
- **Definition issue:** #2221

## Context

[ADR-0046](0046-hold-live-latency-with-one-controller-and-a-narrow-catch-up-rate-band.md) says that DASH uses
`UTCTiming` for latency and that HLS measures against the playlist's edge.
[ADR-0060](0060-publish-one-live-timeline-from-the-source-and-decide-live-state-in-the-state-machine.md) then gave both
protocols one definition: the live position is the edge minus the target, `liveLatency` is the edge minus the playhead,
and the controller adds the time since the edge last moved, capped at one edge step.

That sum is an estimate of where the wall clock is on the media timeline. It is right while the edge steps when the
clock reaches it, which holds for HLS and for DASH whose segments become available when they are complete. A DASH
segment with a positive `availabilityTimeOffset` may be requested that long before it is complete, so the edge leads the
clock by up to the offset and the estimate counts the offset as latency.

Issue 2221 measured the result with frame stamps on a local low-latency origin: 2 s segments in 200 ms chunks with an
offset of 1.8 s. A target of 3 s settled 1.43 s behind the encoder and a target of 4 s settled 2.32 s behind it, so
playback had about 1.6 s less margin against stalls than the app or the `ServiceDescription` asked for. The join and the
seek to live carry the same bias, because they use the same edge.

DASH-IF defines latency as the synchronised wall clock minus the presentation time of the frame on screen, and #219
adopts that definition. The edge itself is right for what it is used for: it bounds what may be requested and it is the
end of `seekable`.

## Decision drivers

- The latency that the controller holds at the target is the wall-clock latency, so a `ServiceDescription` target
  means what its author measured.
- The join, the seek to live, the LIVE badge and the controller keep one definition of the distance, as ADR-0060
  requires.
- The edge keeps its meaning. Requests still reach segments that are being written, and `seekable` does not change.
- A device clock that is wrong must not make the controller chase a target that no media can satisfy, which is the
  concern ADR-0046 raises.
- The state machine reads no wall clock and no manifest.
- HLS and DASH at regular latency keep their behaviour.

## Considered options

1. **Publish an edge without the offset.** The DASH source ends the published edge at the last complete segment and
   keeps the early segments for the fetcher alone.
2. **Publish the clock position beside the edge.** The source adds the position of its synchronised clock to the live
   timeline when the edge is not a measure of it, and the rules measure the distance from that position.
3. **Give the state machine the wall clock.** The machine receives the clock and the mapping to the media timeline and
   computes the position itself.

A second question is which DASH streams carry the clock position: every dynamic MPD, or only those whose segments are
available early.

## Decision

Chosen option: **2, for streams whose segments are available early.**

### The clock position

`LiveTimeline` gains one optional field, `clock_position`: the position on the media timeline that the source's
synchronised clock had when the timeline was published. It is the corrected time minus `availabilityStartTime`.

The DASH source fills it when a resolved track has a positive or unbounded `availabilityTimeOffset`. It is absent for
HLS, for DASH without an offset and when `dash.ll.enabled` is false, because the parser then removes the offsets.

The source holds the position between `window_start` and one edge step past the edge. A healthy stream never reaches
the upper bound: the edge is the end of the last segment that the clock plus the offset has reached, so the clock trails
it by less than one segment. A clock beyond the bound means that the edge stopped moving or that the device clock is
ahead of the server, and neither is latency that playing faster can remove. With the bound, the largest reading equals
the largest reading of the edge estimate of ADR-0060.

The clock is the one that already computes the edge: `UTCTiming` under `live.clock_sync.source`, then the device clock.
The position is published whether or not the synchronisation succeeded. An edge from a wrong clock is equally wrong, so
withholding the position would not make the latency more trustworthy.

### One origin for the distance

The **latency origin** of a timeline is `clock_position` when it is present and `edge` otherwise. The rules of ADR-0060
keep their form and read the origin where they read the edge as a measure of now:

| Rule | With a clock position |
|---|---|
| Live position | The origin minus `target_latency`, never before `window_start` and never past `edge` |
| `liveLatency` | The origin minus the playhead |
| `targetLatency` | The origin minus the live position |
| Controller sample | The origin plus the time since it last moved, capped at one edge step and at `edge` plus one step, minus the playhead |
| At the live edge, the range without DVR, the recovery destinations | Unchanged, through the live position |

`seekable` still ends at `edge`, and a seek is still clamped into it. `dash.live.start_delay_ms` keeps its meaning: it
is a distance behind the edge for the join alone, so on a stream with an offset it starts up to the offset closer to
the clock than the same number given as a target.

The state machine restarts its elapsed time whenever the origin moves. A timeline with a clock position differs at
every publication, so the estimate restarts at each one and never drifts from the source's clock by more than the
interval between two publications.

### The early wake publishes

The DASH source wakes 50 ms after the next segment of a track with an offset becomes available, so that the request
reaches a segment that is still being written. Until now that wake extended the segment index without publishing the
timeline, because an edge that moved early read as drift. The clock position removes that reason, so the wake now
publishes. The published edge is then about that margin old, `seekable` ends where requests can reach, and the upper
bound of the clock position is not met on a healthy stream.

### Regular-latency DASH stays on the edge

A dynamic MPD without an offset keeps the edge as its origin. Its edge never leads the clock, so the estimate of
ADR-0060 errs only by the delay of the once-per-segment timer, and it errs towards more buffer. Moving those streams to
the clock would start them up to two segments closer to the edge than today, which a stream with a short
`suggestedPresentationDelay` cannot afford until the timer follows segment availability. That change is a follow-up and
not part of this decision.

## Consequences

**Positive**
- A low-latency DASH stream plays at its target behind the encoder, and the join, the seek to live and the controller
  agree.
- `liveLatency` and `live_latency_ms` of such a stream are the wall-clock latency that DASH-IF defines.
- `seekable` of such a stream follows the segments that can be requested without waiting for the segment timer.
- The state machine still reads only its tick clock, and every rule has a fake-clock test.

**Negative / costs**
- The live timeline has one more field, and a DASH timeline with it is published on every timer tick and early wake
  even when the edge did not move.
- A low-latency DASH stream now plays further behind the edge than before, by up to the offset. An app that tuned
  `live.target_latency_ms` against the old behaviour sees more latency for the same number.
- A low-latency stream described by a `SegmentTimeline` has no early wake, so its edge can be one refresh old and the
  upper bound can hold the clock position back by up to one segment minus the offset.
- The two DASH modes measure from different origins until regular-latency DASH follows.

**Follow-ups**
- Shift the `ll-dash` scenarios of `live_convergence.py`, whose start is measured from the edge, and check the absolute
  frame latency against the target.
- Align the DASH timeline timer with segment availability and then give every dynamic MPD a clock position.
- Compare the clock position with the producer reference time of `prft` boxes in the latency harness.

## Pros and cons of the options

### Option 1 — Publish an edge without the offset
- Good, because the timeline keeps its shape.
- Bad, because a playhead at a low target is past such an edge, so `currentTime` leaves `seekable` and seeks are
  clamped behind the playhead.
- Bad, because the edge estimate still errs by the delay of the timer.

### Option 2 — Publish the clock position beside the edge
- Good, because the edge and `seekable` keep their meaning and the latency becomes exact.
- Good, because the clock stays with the source that owns UTC timing.
- Bad, because every rule that measures a distance must name its origin.

### Option 3 — Give the state machine the wall clock
- Good, because the position is continuous without a publication.
- Bad, because ADR-0060 rejected it: the machine would need the wall clock, the UTC offset and
  `availabilityStartTime`, and its tests would stop being plain values.

### Every dynamic MPD or only early availability
- Every MPD is good because DASH has one origin, and bad because it moves the join of regular streams before the timer
  can support it.
- Early availability alone is good because it changes only the streams that are wrong today, and bad because the two
  modes differ until the follow-up.

## References

- [DASH-IF: Low-latency Modes for DASH](https://dashif.org/DASH-IF-IOP/l3d/)
- [DASH-IF: Timing Model guidelines](https://dashif.org/Guidelines-TimingModel/)
- [dash.js: CatchupController.js](https://github.com/Dash-Industry-Forum/dash.js/blob/development/src/streaming/controllers/CatchupController.js)
- [Live DASH](../architecture/dash-live.md), [live timeline](../architecture/live-timeline.md) and
  [live latency controller](../architecture/live-latency.md)
