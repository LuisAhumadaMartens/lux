# 0049 — Report port readiness and starvation, pace decoding by decoded output and keep the forward buffer in Umbra

- **Status:** Accepted
- **Date:** 2026-12-06
- **Deciders:** @LuisAhumadaMartens
- **Definition issue:** #893

## Context

Desktop playback does not advance (#886). Three gaps cause it, and each one sits on a boundary that no accepted
decision describes precisely.

1. **Readiness is undefined.** `PlayerState` has `kReady`, `kPresenting` and `kEndOfStream`, and the
   [port contract](../architecture/port-contract.md) defines only the last. The
   [playback state machine](../architecture/playback-state-machine.md) lists its own readings as assumptions that
   the conformance kit "should confirm": `kReady` after a start or a seek, and an underflow inferred from a `kReady`
   that arrives while presenting with no rate command in between. The reference player implements neither. It
   reports `kReady` only when the rate drops to zero, so the element stays at `HAVE_METADATA`, the rate stays zero
   and the playhead never moves.
2. **Decoded output has no backpressure.** The reference player forwards every decoder grant while preroll is
   allowed. Its frame queue holds 16 frames and its audio ring six seconds, and both drop what does not fit
   ([media clock](../architecture/media-clock.md) records this as a known gap). A paused player therefore decodes
   and discards the whole file, which is why a run "ends" in a fraction of a second.
3. **The forward buffer has no owner.** [ADR-0034](0034-buffer-model-and-memory-budgets.md) says that Umbra's goals
   bound "its loader and sample queue" and that the port owns decoder-queue pacing. The state machine has no sample
   queue: it forwards each port grant to the source and measures `readyState` against what it has written to the
   port. Once a port paces its grants by its decoded output, as gap 2 requires, at most about a second of media is
   ever written ahead, so the four-second rebuffer threshold cannot be reached and the 30-second forward goal means
   nothing. A grant that the forward goal refused was dropped, the first cause found in #886; #891 now retries
   such grants on a timer, which keeps a stream alive but leaves the buffer where it was.

The gaps cannot be closed one at a time. Emitting `kReady` without backpressure plays a file whose frames were
already dropped, and adding backpressure without a sample queue makes `HAVE_FUTURE_DATA` unreachable.

Settled elsewhere and not reopened here:

- **Pull flow and tickets** ([ADR-0016](0016-penumbra-port-contract.md)). One grant permits one write, and the
  port owns decode, pacing, presentation and synchronisation.
- **Clock and synchronisation** ([ADR-0024](0024-media-clock-and-av-sync.md)). Audio is the master when present,
  an audio underrun holds the clock, and audio is never dropped or paused to let video catch up.
- **Buffer goals** ([ADR-0034](0034-buffer-model-and-memory-budgets.md)). Time goals clamped by byte budgets, with
  the `buffer.*` settings.
- **Ready states** ([ADR-0023](0023-public-api-surface-and-media-error.md)). `readyState` is the minimum over the
  selected tracks.

## Decision drivers

- A player people can watch: `lux-cli` must play a file in real time before anything else in M1 matters.
- One owner for each queue, so no layer guesses another's state.
- A contract a port author can implement from its text and the conformance kit can check.
- The same Umbra code for a port that decodes itself (desktop, Android, Apple) and a port that hands samples to a
  platform buffer (MSE).
- State machines that can be tested without threads, decoders or sleeps.

## Considered options

### How a port reports readiness and starvation

1. **A — Keep three states and infer underflow in Umbra.** Write down the state machine's assumptions as the
   contract.
2. **B — Explicit presentation states with a starvation event.** Add `PlayerState::kStarved` and define every
   transition.
3. **C — Expose buffered levels in the snapshot** and let Umbra decide readiness by polling.

### How decoded output is bounded

1. **A — Drop what does not fit**, as today.
2. **B — Withhold grants above a decoded-output watermark.**
3. **C — Let Umbra pace its writes by the clock.**

### Where the forward buffer lives

1. **A — In the port.** Umbra writes up to the forward goal and the port stores encoded samples.
2. **B — In an Umbra sample store** between the source and the port.

## Decision

Chosen options: **B, B and B.** The full model, with every transition and invariant, is in
[presentation flow](../architecture/presentation-flow.md). The rules that other documents depend on are these.

### Port presentation states (contract version 16)

A player is in one of four phases per ticket generation: **prerolling**, **ready**, **presenting** or **ended**.

- A new player, and every accepted `Seek` or `Flush`, starts in prerolling with the clock held.
- `kReady` means every stream is prerolled: it holds its preroll amount of decoded output at or after the clock
  position, or it has drained, or it is full. The clock is held. A port reports it when prerolling completes and
  when the rate returns to zero while presenting.
- `kPresenting` means the clock advances. It only follows `kReady`. A positive rate set while prerolling is
  remembered and applied when the preroll completes, as `kReady` then `kPresenting`.
- `kStarved` is new. The port held the clock because the **clock master** ran out of decoded output before its
  input ended. The port is prerolling again, keeps asking for data and reports `kReady` when it has recovered.
  The master is the audio stream while one is still playing, otherwise the video stream.
- A stream that is not the master never starves playback. Late video is dropped and counted, as ADR-0024 decided.
- `kEndOfStream` for a track means its decoder drained and its last output reached its presentation time. The
  track-less event follows the last track and ends the generation.

`kStarved` is appended to the enumeration, so existing values keep their meaning, and `kApiVersion` becomes 16
because the meaning of `kReady` is now normative.

### Decoded-output backpressure

- A port grants a stream only while its decoded output is below a high watermark, in media time and in units.
  A stream that has reached its watermark counts as prerolled, so preroll and backpressure can never deadlock.
- A port never drops decoded output that has not reached its presentation time. Output that arrives while a queue
  is full waits on the control sequence until the queue has room.
- The reference player's starting limits are 200 ms of audio to preroll, one video frame to preroll, and a high
  watermark of one second or eight video frames. They are constants of the reference player, not settings.

### Forward buffer and ready state

- `umbra::pipeline::SampleStore` holds demuxed samples per track in decode order, with a read cursor per track.
  Samples stay in the store after the port has read them, until back-buffer eviction removes them.
- **Fill loop.** Umbra requests samples from the source while a track is below the forward goal and inside the byte
  budget, with one request outstanding per track. Port grants do not start or stop fetching.
- **Drain loop.** A port grant is recorded and never dropped. It is served from the store as soon as the store has
  unread samples, and with end of stream when the store is at its end.
- **Ready state.** `HAVE_METADATA` until the port reports `kReady` for the generation. From then, the amount ahead
  is the store's buffered end minus the position, the minimum over the tracks that have not ended.
  `HAVE_FUTURE_DATA` needs the start threshold before the first start and the rebuffer threshold afterwards. After
  `kStarved` the element stays at `HAVE_CURRENT_DATA` until the next `kReady`.
- **Seeking inside the store.** A seek whose target every track can restart from a retained keyframe rewinds the
  read cursors and seeks the port, without asking the source again. The store therefore belongs to a source
  generation that changes only when the source itself seeks, while the port ticket advances on every seek, flush
  and recreation.

## Consequences

**Positive**
- The start, stall and end of playback are defined by events, not by inference, and each has a test.
- `buffer.forward_goal_ms`, `buffer.rebuffer_threshold_ms` and the byte budgets act on a real queue with real
  bytes, so the ledger in `BufferManager` no longer estimates what a port holds.
- An MSE port grants as fast as its quota allows, so the store drains into the `SourceBuffer` and the same Umbra
  code serves both kinds of port.
- A seek inside buffered media no longer refetches.
- The port-side machine and the store are pure classes, tested without threads.

**Negative / costs**
- A contract version bump: every port and fake rebuilds, and a port that reported `kReady` loosely must follow the
  new meaning.
- The reference player and the state machine each need a substantial change before `lux-cli` plays.
- Umbra holds the back buffer's bytes for real. On memory-constrained ports the back goal now costs memory, which
  the byte budgets already cap.
- Forward eviction under memory pressure is not available, because removing unread samples would require the
  source to rewind. Pressure evicts the back buffer and stops fetching.

**Follow-ups**
- Wire `PresentationController` and no-drop output staging into the reference player.
- Move the state machine to the sample store: fill loop, drain loop and the ready-state rule. This replaces the
  refill timer that #891 added for held grants.
- Add the presentation cases to the conformance kit and run them on the desktop port.
- Use `SampleStore::Rewind` for seeks inside buffered media (#91).
- A `lux-cli` regression that plays a clip longer than the forward goal in real time (#886, #99).
- Map `<video>` events to the same states in the MSE port (#147).

## Pros and cons of the options

### Readiness A — Infer underflow in Umbra
- Good, because the contract version does not change.
- Bad, because `kReady` would mean both "holds presentable data" and "ran out of data", so a pause that coincides
  with an underrun reports a ready player that has nothing to present.
- Bad, because the inference depends on the order of rate commands and events across two layers.

### Readiness B — Explicit states with a starvation event
- Good, because each event has one meaning and the conformance kit can check the grammar.
- Good, because Umbra decides when to resume from its own buffer, as the state machine already intends.
- Bad, because the contract version changes.

### Readiness C — Levels in the snapshot
- Good, because Umbra would see exact queue depths.
- Bad, because it moves a port-owned decision into Umbra, needs polling, and has no answer for MSE, where the
  browser decides.

### Output A — Drop what does not fit
- Good, because it is what exists.
- Bad, because it discards media that was never late, and playback cannot work with it.

### Output B — Withhold grants above a watermark
- Good, because it keeps ADR-0016's single owner of pacing and bounds decoded memory.
- Good, because the watermark rule also guarantees that preroll completes.
- Bad, because output that arrives after the watermark is reached needs a small staging list beside the lock-free
  queues.

### Output C — Umbra paces writes by the clock
- Bad, because Umbra would need each port's decoder delay and queue depth, which ADR-0016 keeps in the port.

### Buffer A — In the port
- Good, because Umbra stays a pass-through.
- Bad, because every decoding port would need its own encoded queue, eviction and byte accounting, and `readyState`
  would depend on each port's capacity.
- Bad, because a seek inside buffered media would need a contract for rewinding a port.

### Buffer B — In an Umbra sample store
- Good, because it is what ADR-0034 already describes, and it makes the buffer settings mean what they say.
- Good, because the store is one implementation, shared by every port.
- Bad, because samples written to a port are briefly referenced by both the store and the port. They share bytes,
  so the cost is bookkeeping, not copies.

## References

- [Presentation flow](../architecture/presentation-flow.md), [port contract](../architecture/port-contract.md),
  [playback state machine](../architecture/playback-state-machine.md), [buffering](../architecture/buffering.md)
- [ADR-0016](0016-penumbra-port-contract.md), [ADR-0023](0023-public-api-surface-and-media-error.md),
  [ADR-0024](0024-media-clock-and-av-sync.md), [ADR-0034](0034-buffer-model-and-memory-budgets.md)
- [HTML: ready states](https://html.spec.whatwg.org/multipage/media.html#ready-states)
- [Media Source Extensions: coded frame eviction](https://www.w3.org/TR/media-source-2/#sourcebuffer-coded-frame-eviction)
- [Starboard `player.h` (27.lts)](https://github.com/youtube/cobalt/blob/27.lts/starboard/player.h), for the
  needs-data model the contract follows
- [Research: Cobalt and Starboard](../research/cobalt-and-starboard.md)
