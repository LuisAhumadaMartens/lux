# 0053 — Replace buffered media at a splice when a selection changes, and stall only when the port starves

- **Status:** Accepted
- **Date:** 2026-12-07
- **Deciders:** @LuisAhumadaMartens
- **Definition issue:** #971

## Context

The audio and quality menus now reach the player on the desktop window and in `<lux-player>`
([ADR-0051](0051-drive-the-headless-ui-from-one-shared-driver-and-project-it-over-the-c-abi.md)). A choice made
there calls `SelectAudioTrack` or `SelectVideoTrack`, and the [adaptive source](../architecture/adaptive-source.md)
applies it to "the first segment requested after the request that is in flight". Everything fetched before that
plays first.

[ADR-0049](0049-report-port-readiness-and-starvation-and-keep-the-forward-buffer-in-umbra.md) made that amount
large on purpose. The forward buffer holds up to `buffer.forward_goal_ms`, 30 seconds by default: in Umbra's
`SampleStore` on a port that decodes itself, and in the browser's `SourceBuffer` on the web, because the MSE port
grants until its quota is full. A viewer who picks another language hears the old one for up to half a minute, and
a viewer who picks 1080p keeps watching 360p for as long. Nobody would call that working. The open criteria of #125
(an audio change that does not interrupt video) and #104 (switches without stalls) cannot be judged either, because
a switch has no defined moment at which it reaches the screen.

Three further gaps sit on the same path, and each one would defeat a fix made in isolation.

1. **Nobody knows which configuration a stored sample needs.** The source attaches `config_change` when a
   configuration differs from the one it last delivered. The store keeps samples for the back buffer, and a seek
   inside buffered media (#904) restarts every track at a retained keyframe. If an adaptive switch lies between that
   keyframe and the read position, the decoder is still configured for the later rendition and receives samples of
   the earlier one. A player recreated from the store has the same problem. Removing part of a run has it in
   reverse: the configuration "last delivered" may be the one that was just removed.
2. **A port with a deep buffer cannot give media back.** The contract has `Seek` and `Flush`, which reset every
   track and the presentation state. There is no way to tell the MSE port to drop one track's media from a position
   onwards.
3. **The ready-state rule stalls on a short buffer.** When this decision was taken, the state machine compared
   `SampleStore::Ahead` with the rebuffer threshold on every evaluation. After the first start, a buffer that dipped
   below four seconds lowered `readyState` to `HAVE_CURRENT_DATA`, fired `waiting` and set the rate to zero,
   although the port still held media. `buffer.rebuffer_threshold_ms` is documented as the amount "required before playback resumes after a
   stall", not as a level below which playback stops. A replaced run starts short, so every switch would have
   stalled; a connection whose throughput is close to the bitrate stalled and resumed around the threshold for the
   same reason.

Settled elsewhere and not reopened here:

- **Pull flow, tickets and the sample store** ([ADR-0016](0016-penumbra-port-contract.md),
  [ADR-0049](0049-report-port-readiness-and-starvation-and-keep-the-forward-buffer-in-umbra.md)).
- **Selection rules**: which track is chosen first and which combinations are allowed
  ([ADR-0032](0032-unified-presentation-model.md), #125).
- **Adaptive selection** ([ADR-0033](0033-abr-algorithm-and-bandwidth-estimation.md)). An automatic switch still
  applies to the next segment.
- **Clock and synchronisation** ([ADR-0024](0024-media-clock-and-av-sync.md)). Audio is the master, and late video
  is dropped.

## Decision drivers

- A choice in a menu must be seen or heard within a moment, on desktop and in the web demo.
- A switch must not interrupt the track that did not change, and must not cause a stall that the network did not
  cause.
- One Umbra mechanism for a port that decodes itself and a port that hands samples to a platform buffer.
- Correct by construction where possible: the rule that decides the splice should not depend on an estimate of how
  long a fetch takes.
- State that can be tested without threads, decoders or a network.

## Considered options

### What a manual selection does to buffered media

1. **A — Nothing.** The selection applies to the next fetch, as today.
2. **B — Flush and seek in place.** Clear every track, seek the source and the port to the current position. This
   is hls.js `currentLevel` and Shaka's `clearBuffer` with no safe margin.
3. **C — Replace the forward buffer of that track from a splice point.** Everything else stays. This is hls.js
   `nextLevel` and Shaka's `safeMargin`.
4. **D — Keep the forward buffer short** so that A is fast enough.

### When the splice is decided

1. **A — Before the fetch.** Choose a cut time, remove the old media after it at once, fetch from it.
2. **B — When the replacement arrives.** The old run stays until an access point of the replacement is in hand that
   is not behind what the port already holds.

### Who knows the configuration in effect

1. **A — The source**, by comparing with what it last delivered, as today.
2. **B — The store**, which records the configuration in effect for every sample and announces it when what it
   hands out changes.

### How a port with a deep buffer takes part

1. **A — Make it shallow.** The MSE port grants only a few seconds ahead.
2. **B — A truncation call.** `Player::TruncateTrack` removes one track's media from a position, outside a guard
   that the port declares.
3. **C — Append over it.** Rely on the overlap rules of the MSE coded frame processing algorithm.
4. **D — Flush the whole player** on such a port.

### When playback stalls

1. **A — Whenever the buffered amount is below the threshold**, as today.
2. **B — Only when the port starves.** The thresholds gate the way up; `kStarved` is the only way down.
3. **C — Keep A and delay the splice** until the replacement holds the rebuffer threshold.

## Decision

Chosen options: **C, B, B, B and B.** The full model, with every state, transition and invariant, is in
[track switching](../architecture/track-switching.md). The rules that other documents depend on are these.

### A manual selection replaces the forward buffer of its track

- `SelectAudioTrack` and `SelectVideoTrack` replace buffered media. `ClearVideoTrackSelection` and every automatic
  switch do not: they keep applying to the next fetch.
- The source gains `SampleSource::RestartTrack(ticket, track_id, window)`. It abandons what it has not delivered
  for that one track and resumes with the current selection at an access point inside the window. The first sample
  after a restart is an access point and carries the complete configuration. The other tracks, and the source
  ticket, do not change. A source that cannot restart one track returns false, and the selection applies to the
  next fetch as before.
- The window starts at the **commit point**: the end of what the port holds for the track. For a port that cannot
  truncate, that is the latest end of any sample read from the store. Video adds a lead of one second of media, so
  that an access point is still ahead when the replacement arrives. The window ends where the old run ends, so a
  switch never opens a hole.
- The public API does not change. One `change` event is fired when the selection is made, as HTML specifies, and no
  `seeking`, `seeked` or `waiting` event is caused by the switch.

### The splice is decided on arrival

- The old run is not touched when the selection is made. `SampleStore::BeginReplacement` marks the track, and
  `AppendReplacement` examines each batch of the restarted stream.
- A replacement **joins** at its first access point `S` for which the cut is not behind the commit point. The cut is
  the first old sample, in decode order, that presents at or after `S`; it and everything after it are removed, and
  the replacement continues from `S`. Samples of the replacement before `S` are dropped.
- Until a replacement joins, playback continues from the old run. A fetch that is slower than the lead costs one
  more access-point interval of latency. It cannot cost a stall, and no estimate of the fetch time is needed for
  correctness.
- A replacement that has joined is final for seeking: a rewind never serves media from before the splice, and no
  rewind is served while a track is replacing. Such a seek goes to the source, which fetches the new selection.
- A replacement whose stream ends before it joins leaves an ended run as it is. For a run that had not ended, the
  store reports the loss and the state machine recovers by refetching at the current position.

### The store knows the configuration in effect

- Every stored sample records the configuration in effect for it: the track's initial configuration, or the latest
  `config_change` the source announced before it.
- `Read` compares that configuration with the one the port holds for the track and sets `config_change` on the
  first sample that needs another, and only then. This holds after a splice, after a rewind and, with
  `ResetDeliveredConfigurations`, after the player was recreated.
- The source therefore announces on every restart without comparing, and the store removes an announcement that
  changes nothing.

### Contract version 17: truncation

- `PortLimits::truncation_guard` is unset for a port that cannot give media back, which is every reference player.
  A port that sets it promises to accept `Player::TruncateTrack(ticket, track_id, from)` for any `from` at or after
  the media time plus the guard.
- `TruncateTrack` discards, for one track, the first sample in write order that presents at or after `from` and
  every sample written after it. It withdraws the track's outstanding grant and an end of stream that has not been
  reported. It reports no state, and it changes neither the ticket, the clock nor any other track.
- For such a port the commit point is the media time plus the guard, so the splice may recall samples that were
  already read. The first sample written after a truncation always carries its configuration. The MSE port
  implements the call with `SourceBuffer.remove`.

### Playback stalls only when the port starves

This amends the ready-state table of ADR-0049.

- `HAVE_FUTURE_DATA` is **entered** when the port is ready or presenting and the amount ahead reaches the entry
  threshold: `buffer.start_threshold_ms` after a load or a seek, `buffer.rebuffer_threshold_ms` after a stall.
- Once entered, it is **left** only by `kStarved`, by a seek or by a new source. A smaller amount ahead lowers
  `HAVE_ENOUGH_DATA` to `HAVE_FUTURE_DATA` and nothing more.
- A splice therefore cannot lower `readyState` below `HAVE_FUTURE_DATA`, and a buffer that hovers around the
  threshold no longer stops and starts.

### Bounds

On a port that cannot truncate, an audio choice is heard after the port's queue (at most one second on the
reference player) plus the fetch of one segment. A video choice is seen at the first access point of the new
rendition after the commit point plus the lead, or one access-point interval later when the fetch takes longer than
the lead. On a port that truncates, the port's queue is replaced by the guard.

## Consequences

**Positive**
- The menus do what they say within about a second on a good connection, on every port.
- A switch cannot stall playback by itself, and cannot lose media that was already buffered.
- Rewinds and recreated players decode with the right configuration, which the buffered seek (#904) needs.
- A single track can be repositioned without a seek. Forward eviction under memory pressure, which ADR-0049 ruled
  out because it "would require the source to rewind", becomes possible on the same call.
- The store, the restart window and the truncation rule are pure and are tested without threads.

**Negative / costs**
- A contract version bump. `TruncateTrack` has a default that returns `kUnimplemented`, so ports that leave the
  guard unset need no code.
- The adaptive source and the segment fetcher must restart one stream kind, which today only a whole seek does.
- Media fetched for the old selection after the splice point is discarded, and the replacement's lead-in up to its
  access point is fetched and dropped.
- The stall rule changes observable behaviour: `waiting` now follows the port's starvation, about a port queue
  later than a store-level estimate would fire it, and tests that stalled the machine by holding the source must
  report `kStarved` instead.
- The first sample after a splice may overlap the last old audio frame by less than one frame, which the port's
  audio continuity handling absorbs.

**Deferred**
- Replacing buffered media on an automatic up-switch (dash.js "fast switch").
- Forward eviction under memory pressure.
- A lead derived from the bandwidth estimate instead of a constant.
- Text tracks, whose cues do not pass through the sample store.

**Follow-ups**
- Apply the stall rule in the state machine (#975, which landed while this record was in review).
- Wire manual selections to `RestartTrack` and the splice in the state machine, and reset the delivered
  configurations when a player is recreated (#978).
- `RestartTrack` in the adaptive source and the segment fetcher, for HLS and DASH (#976).
- Truncation cases in the conformance kit (#977), and `TruncateTrack` in the MSE port with a browser test (#979).
- Evidence tests for the latency and continuity of a manual switch (#980), on the playback evidence of
  [ADR-0052](0052-record-what-a-player-presents-in-one-log-and-check-it-with-one-tool.md).

## Pros and cons of the options

### Selection A — Nothing
- Good, because it is what exists and it never discards media.
- Bad, because the latency is the forward goal, which makes the menus look broken.

### Selection B — Flush and seek in place
- Good, because it needs no new mechanism: it is a seek.
- Bad, because it interrupts the track that did not change, which #125 forbids, and video freezes while the decoder
  runs from the previous keyframe.
- Bad, because it throws away the whole buffer on a connection that may not refill it.

### Selection C — Replace one track from a splice point
- Good, because the other track, the clock and the presentation state are untouched.
- Good, because the latency is the port's queue plus one fetch, not the forward goal.
- Bad, because it needs a restart of one track in the source and a splice in the store.

### Selection D — A short forward buffer
- Good, because nothing else changes.
- Bad, because the forward goal exists to survive a bad connection, and trading it for menu latency makes ordinary
  playback worse.

### Splice A — Decided before the fetch
- Good, because the cut is known at once and the store has one state.
- Bad, because the cut must be far enough ahead for the fetch to finish, which needs an estimate. A wrong estimate
  either starves the track or delays every switch.
- Bad, because the old media is gone before the replacement exists, so a failed fetch loses it.

### Splice B — Decided on arrival
- Good, because the rule uses only facts: which samples the port holds and which access point has arrived.
- Good, because a slow fetch costs latency and never a stall.
- Bad, because a replacement that arrives late wastes the samples up to its next access point.

### Configuration A — The source compares
- Good, because it is in place.
- Bad, because the source cannot know what a rewind, a recreated player or a removed tail left the decoder with.

### Configuration B — The store records it
- Good, because one invariant covers the splice, the rewind and the recreated player.
- Bad, because the store holds one more pointer per sample and compares configurations on a change.

### Port A — A shallow MSE port
- Good, because the contract does not change.
- Bad, because a few seconds in the `SourceBuffer` is fragile on a main thread that also runs the engine, and the
  latency of a switch is still that amount.

### Port B — A truncation call
- Good, because the latency is the guard, and the port keeps as much as the browser allows.
- Bad, because the contract grows by one call and one limit.

### Port C — Append over the old media
- Good, because nothing is added.
- Bad, because the old media beyond the appended range stays, so playback returns to the old selection when the
  replacement is slow, and overlap handling differs between browsers.

### Port D — Flush the whole player
- Good, because it is simple.
- Bad, because it is Selection B on the platform where the demo runs.

### Stall A — Below the threshold at any time
- Good, because the element stops before the port runs dry.
- Bad, because it stops with media in hand, flaps around the threshold, and contradicts the documented meaning of
  the rebuffer threshold.

### Stall B — Only when the port starves
- Good, because a stall means that presentation stopped, which is what `waiting` tells an application.
- Good, because the thresholds keep their documented meaning.
- Bad, because the element learns of a stall from the port, about a port queue after the store ran out.

### Stall C — Delay the splice
- Good, because the stall rule stays.
- Bad, because the switch waits for four seconds of replacement, and the flapping remains.

## References

- [Track switching](../architecture/track-switching.md), [presentation flow](../architecture/presentation-flow.md),
  [port contract](../architecture/port-contract.md)
- [ADR-0016](0016-penumbra-port-contract.md), [ADR-0024](0024-media-clock-and-av-sync.md),
  [ADR-0032](0032-unified-presentation-model.md), [ADR-0033](0033-abr-algorithm-and-bandwidth-estimation.md),
  [ADR-0034](0034-buffer-model-and-memory-budgets.md),
  [ADR-0049](0049-report-port-readiness-and-starvation-and-keep-the-forward-buffer-in-umbra.md)
- [hls.js API: `nextLevel` and `currentLevel`](https://github.com/video-dev/hls.js/blob/master/docs/API.md)
- [Shaka Player: `selectVariantTrack`](https://shaka-player-demo.appspot.com/docs/api/shaka.Player.html)
- [MSE coded frame processing](https://www.w3.org/TR/media-source-2/#sourcebuffer-coded-frame-processing)
- [HTML: `AudioTrackList` and `VideoTrackList`](https://html.spec.whatwg.org/multipage/media.html#audiotracklist-and-videotracklist-objects)
