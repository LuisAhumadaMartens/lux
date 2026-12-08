# 0055 — Make each seek generation self-describing: a configuration on every sample, a timeline for element ports and a recreate budget refilled by progress

- **Status:** Accepted
- **Date:** 2026-12-08
- **Deciders:** @LuisAhumadaMartens
- **Definition issue:** #1019

## Context

A seek starts a new generation. `PlaybackStateMachine` issues a larger `SeekTicket`, the source restarts at the
resolved position, the `SampleStore` is cleared and the port resets its output. Everything that belonged to the old
ticket is discarded wherever it happens to be: in the source's queues, in a task that has not run yet, in the store,
in the port.

Driving the web demo built from `main` (Playwright Chromium, Big Buck Bunny DASH) shows that a seek does not hold
together, and that three independent assumptions fail at the generation boundary.

1. **A fact carried by one sample is lost with that sample.** The adaptive source attached `config_change` to the
   first sample after a configuration differed from the one it last delivered, and remembered that it had done so.
   That sample can be dropped in four places before the store sees it: while a seek is pending, when it overlaps the
   previous segment, when the queue is reset, and when the state machine discards an old ticket. The announcement
   goes with it. Every later sample of the rendition then reaches the store without a configuration and is labelled
   with the previous one. On the web the port writes the initialisation segment of one rendition in front of the
   media of another, and Chromium stops with `PIPELINE_ERROR_DECODE` (FFmpeg on the captured bytes: `Reference 2 >= 2`).
   A forward seek during an upward switch failed in two runs of three. On the desktop the software decoder conceals
   the damage, which is the slice errors of #994.
   [ADR-0053](0053-replace-buffered-media-at-a-splice-when-a-selection-changes.md) already made the store the owner
   of the comparison and said that the source announces "on every restart without comparing". The source was not
   changed, and an announcement on the first sample of a restart would still be one sample that can be lost.
2. **The browser has no timeline, so it ignores the seek.** The MSE port never sets `MediaSource.duration`. The
   element's `seekable` attribute is then the union of what is buffered. The port empties the buffers and assigns
   `currentTime`; with nothing seekable the browser drops the assignment (before #1002 it was assigned first and
   clamped into the old range). The element stays at the old position, not seeking, with `readyState` 4. The driver
   stamps element snapshots with the new epoch from the moment of the reset, so the player takes the old position
   for the new generation: `currentTime` reports it, `kReady` is evaluated against it and `seeked` can fire there.
   Playback recovers only because the start-of-timeline move later jumps to the first buffered byte, which is the
   start of a segment and not the target (a seek to 65.46 s lands at 64.17 s).
3. **Recovery counts state, not progress.** A port error with `kRecreate` rebuilds the port and replays the store.
   `recreate_attempts_` returns to zero on every `kPresenting`. A deterministic fault, such as the one in point 1,
   presents for 80 ms and fails again, about ten times a second, raising `waiting`, `canplay` and `playing` each
   time and never `error`.

Each fault was found through the next: the endless loop hides the decode error, and the decode error hides the
ignored seek.

## Decision drivers

- A seek is the first thing a visitor of the demo does after pressing play. It has to work on every source and port.
- Loss at a generation boundary is normal. A design is sound only if nothing a generation needs was carried by
  something an earlier generation could have discarded.
- The port contract ([ADR-0016](0016-penumbra-port-contract.md)) should gain as little as possible, and nothing that
  a port which decodes itself has to act on.
- Faults that cannot be recovered must end in one `error` with a catalogue code, not in a loop.

## Considered options

### How a configuration reaches the store

- **A. Announce once per change and compare in the source** (the state before this decision).
- **B. Announce on the first sample of every restart.**
- **C. State the configuration in effect on every sample.**
- **D. Pass the configuration beside each delivery**, as a new parameter of `SampleSink::OnSamples`.

### How an element port learns the timeline

- **A. Nothing; rely on the start-of-timeline move.**
- **B. Let the MSE port derive a duration from what it has appended.**
- **C. Carry the timeline in the port contract**: a field in `PlayerConfig` and a call when it changes.
- **D. Give the web port a side channel to the state machine.**

### What an element snapshot proves

- **A. An epoch stamp at reset time** (the state before this decision).
- **B. The driver stamps the new epoch only after the element accepted the position**, and the player ignores a
  snapshot whose position is not the generation's.

### When the recreate budget is refilled

- **A. On `kPresenting`** (the state before this decision).
- **B. After the playhead has advanced by a fixed amount of media since the last recreation.**
- **C. Never within one load.**

## Decision

Configuration **C**, timeline **C**, snapshot **B** and budget **B**.

### Every sample states its configuration

- Between a source and the sink, `EncodedSample::config_change` is the configuration in effect for that sample and
  the samples after it. A source sets it on every sample it delivers once it knows the stream's configuration. It
  is a level, not an edge: two consecutive samples of one rendition carry the same pointer.
- A source records what its demuxer announced before it decides whether to keep the sample. A sample dropped by a
  pending seek, an overlap trim or a queue reset can no longer take an announcement with it.
- The adaptive source still decides which configuration is in effect: an announcement equal to the one in effect,
  or continuous with it across a period boundary, changes nothing, and the samples keep stating the earlier one.
- The store is unchanged. It records the stated configuration with each sample and `Read` sets `config_change`
  towards the port on the first sample that needs another configuration, and only then (ADR-0053). Between the
  store and the port `config_change` therefore stays an edge, and the port contract does not change.
- A sample that reaches the store before any statement takes the opening description's configuration, as before.

### Contract version 18: the timeline

- `penumbra::Timeline` holds `duration` (`MediaTime`, unknown when the presentation has none) and an optional
  `seekable` range. `PlayerConfig::timeline` gives the port the value at creation, and
  `Player::SetTimeline(const Timeline&)` every later change. The default implementation returns OK and does nothing.
- The state machine fills it from the `SourceDescription` and forwards `OnDurationChanged` and
  `OnSeekableRangeChanged`. A recreated player receives the current value in its configuration.
- The MSE port sets `MediaSource.duration` to the duration before its first append and whenever it changes while
  no buffer is updating. With an unknown duration and a seekable range it sets the duration to infinity and calls
  `setLiveSeekableRange`. With neither it keeps the present behaviour.
- A port that decodes itself ignores the timeline. Umbra clamps seek targets already.

### A snapshot belongs to a generation only when the element is there

- On a reset with a position the driver empties the buffers, assigns `currentTime` and only then adopts the new
  epoch for snapshots. With a timeline the assignment is accepted at once, so the next snapshot shows the element
  seeking at the target.
- The player holds the generation's position. Until it has seen a snapshot at that position (within the gap
  tolerance) or at a position it moved the element to itself, a snapshot updates the frame counters and nothing
  else: not the clock anchor, not readiness, not eviction.
- The start-of-timeline move stays for streams whose first timestamp is not zero. It no longer stands in for a
  seek.

### The recreate budget is refilled by progress

- The state machine records the playhead at each recreation. The count returns to zero when the playhead has moved
  `Config::recreate_progress` (one second of media) past the position of the last recreation, and on `Load`.
  `kPresenting` alone no longer refills it.
- When the budget is spent the error is fatal with the code of the port error's category, as before: a decode
  fault that survives two recreations is `MEDIA_ERR_DECODE` with `kMediaCorrupt`.
- `max_recreate_attempts` stays 2. Both values are internal configuration, not settings.

## Consequences

- A lost sample can no longer mislabel the ones that follow, whatever discards it. The same rule covers a seek, a
  track restart (ADR-0053) and a period change.
- Every sample carries one more shared pointer between the source and the store. The store compared pointers
  before it compared configurations, so the common case costs one pointer comparison per sample read.
- Tests of a source can no longer read `config_change != nullptr` as "a change happens here". A change is a sample
  whose stated configuration differs from the previous sample's.
- The port contract gains one struct, one field and one call, and `kApiVersion` becomes 18. The reference player
  and the desktop port inherit the default.
- A seek on the web lands on the target, and `currentTime`, `seeking` and `seeked` describe the new generation
  from the first snapshot.
- A deterministic fault ends after three attempts, in well under a second, with an error the page can show.
  A stream with a fault every few minutes still recovers each time, because each recovery is followed by progress.
- A fault that recurs within one second of media after each recovery is now fatal on the third occurrence even if
  each recovery presented a few frames.

Not decided here: skipping the damaged access unit or excluding the rendition before giving up (step 3 of the
ladder of [ADR-0018](0018-error-model-and-recovery.md) for decode faults), and rejecting a delivery whose first
sample states no configuration, which needs every test source to state one first.

## Pros and cons of the options

### Configuration A — Once per change, compared in the source

- Good, because it is in place.
- Bad, because four code paths can discard the one sample that carries the fact, and each new path adds a fifth.

### Configuration B — First sample of every restart

- Good, because a restart is where most losses happen.
- Bad, because the first sample of a restart is the one most likely to be trimmed or dropped by a stale ticket.

### Configuration C — On every sample

- Good, because no sample depends on another for its configuration.
- Good, because the store needs no change and the port sees the same edges as before.
- Bad, because the field's meaning differs on the two sides of the store.

### Configuration D — Beside each delivery

- Good, because the type says what the rule is.
- Bad, because a delivery can span a change, so the parameter would be a list of runs, and every sink and fake
  changes signature for the same guarantee.

### Timeline A — Nothing

- Bad, because the browser decides what is seekable and the answer is "nothing" exactly when the port seeks.

### Timeline B — Derived by the port

- Bad, because the port only knows what it has been given, which is never beyond the seek target.

### Timeline C — In the contract

- Good, because the state machine already holds the duration and the seekable range and already hears each change.
- Bad, because the contract version changes for a value most ports ignore.

### Timeline D — A side channel

- Bad, because it would make the web port depend on Umbra, against the layering rule.

### Snapshot A — Stamped at reset time

- Bad, because the stamp says which generation was requested, not which one the element shows.

### Snapshot B — Stamped once the element is there

- Good, because every consumer of a snapshot can trust its position.
- Bad, because without a timeline the element never arrives, so this depends on the timeline decision.

### Budget A — On `kPresenting`

- Bad, because presenting one frame is not recovery.

### Budget B — By progress

- Good, because it separates a fault that was passed from one that will recur.
- Bad, because a fault that recurs just inside the window ends playback that might have limped on.

### Budget C — Never

- Bad, because a long stream with three unrelated transient faults would fail.

## References

- [Seek generations](../architecture/seek-generations.md), [adaptive source](../architecture/adaptive-source.md),
  [playback state machine](../architecture/playback-state-machine.md),
  [web MSE output path](../architecture/web-mse-player.md), [port contract](../architecture/port-contract.md)
- [ADR-0016](0016-penumbra-port-contract.md), [ADR-0018](0018-error-model-and-recovery.md),
  [ADR-0049](0049-report-port-readiness-and-starvation-and-keep-the-forward-buffer-in-umbra.md),
  [ADR-0053](0053-replace-buffered-media-at-a-splice-when-a-selection-changes.md)
- [HTML: seeking](https://html.spec.whatwg.org/multipage/media.html#seeking)
- [MSE: `HTMLMediaElement` extensions (`seekable`)](https://www.w3.org/TR/media-source-2/#htmlmediaelement-extensions)
- [MSE: duration change](https://www.w3.org/TR/media-source-2/#duration-change-algorithm)
