# Presentation flow

[ADR-0049](../adr/0049-report-port-readiness-and-starvation-and-keep-the-forward-buffer-in-umbra.md) decides how
media flows from a source to the screen and who reports that playback can start, has stalled or has ended. This page
is the model: the queues, their owners, the two state machines and the invariants that tests hold them to. Code
comments are not used in Lux, so the rules live here.

## Queues and owners

```text
source ──fill──▶ sample store ──drain──▶ decoder ──▶ decoded output ──▶ sink
        Umbra     Umbra          grant    port        port               port
```

| Queue | Owner | Bounded by | Holds |
|-------|-------|------------|-------|
| Sample store | Umbra (`umbra::pipeline::SampleStore`) | `buffer.forward_goal_ms`, `buffer.back_goal_ms` and the byte budgets | Demuxed samples, read and unread |
| Decoder input | Port (decoder chain) | One grant | Samples accepted and not yet decoded |
| Decoded output | Port (frame queue, audio ring and their staging lists) | The stream's high watermark | Frames and audio not yet presented |

Two loops move data, and neither drives the other:

- The **fill loop** is Umbra's. It asks the source for samples while a track is below its goals.
- The **drain loop** is the port's. It grants a write while a stream's decoded output is below its watermark.

The store sits between them. A port that pulls slowly leaves samples in the store, and a source that delivers slowly
leaves grants waiting. Neither case loses a request.

## Port presentation states

Each player has one presentation phase per ticket generation. `penumbra::PresentationController`
(`penumbra/reference_player/internal_include/penumbra/reference_player/presentation_controller.h`) implements the
machine for the reference player. Every other port must produce the same events.

| Phase | Clock | Meaning |
|-------|-------|---------|
| prerolling | held | At least one stream does not yet hold its preroll of decoded output |
| ready | held | Every stream is prerolled and the rate is zero |
| presenting | advancing | Every stream was prerolled and the rate is positive |
| ended | held | Every stream has drained and presented its last output |

| From | To | Cause | Events |
|------|----|-------|--------|
| (create, `Seek`, `Flush`) | prerolling | A new generation | none |
| prerolling | ready | Every stream is prerolled, rate zero | `kReady` |
| prerolling | presenting | Every stream is prerolled, rate positive | `kReady`, then `kPresenting` |
| ready | presenting | The rate becomes positive | `kPresenting` |
| presenting | ready | The rate becomes zero | `kReady` |
| presenting | prerolling | The clock master starved | `kStarved` |
| any but ended | ended | Every stream finished | `kEndOfStream` per track as each finishes, then `kEndOfStream` without a track |

A rate change while prerolling produces no event. The rate is remembered and applied when the preroll completes.

### Levels

The machine reads one level per stream on every update:

| Field | Meaning |
|-------|---------|
| `buffered` | Media duration of decoded output that is still ahead of the clock |
| `units` | Decoded units whose presentation time has not passed: video frames; zero for audio |
| `input_ended` | `EndOfStream` was accepted for the stream |
| `drained` | The decoder delivered its last output after the input ended |
| `underrun` | The sink asked for output that was due and found none since the last update |

A stream is **exhausted** when `buffered` is zero and `units` is zero. Levels are measured against the media clock,
so a frame that the sink did not take before its time passed leaves the level; the player drops and counts it. A
unit of unknown duration still counts as one unit.

### Limits

| Limit | Audio | Video | Meaning |
|-------|-------|-------|---------|
| `preroll` | 200 ms | 0 | Duration a stream must hold to be prerolled |
| `preroll_units` | 0 | 1 | Units a stream must hold to be prerolled |
| `high_watermark` | 1 s | 1 s | Duration at which grants stop |
| `max_units` | none | 8 | Units at which grants stop |

These are the reference player's defaults (`PresentationController::DefaultLimits`). A stream must require a
preroll duration or a preroll unit count. A stream is **full** at its high watermark or its unit cap.

- **Prerolled:** finished, or drained, or full, or holding both its preroll duration and its preroll units.
- **Grantable:** input not ended, not finished and not full. With `PlayerConfig::allow_preroll` unset, no stream is
  grantable until the rate is positive.
- **Finished:** drained and exhausted. The stream's `kEndOfStream` is reported at that update.

### Clock master and starvation

The clock master is the first audio stream that has not finished, otherwise the first video stream that has not
finished. While presenting, the master **starves** when its input has not ended and it is exhausted or its sink
reported an underrun. The port then holds the clock, reports `kStarved` and prerolls again.

- Starvation is checked before the rate. A pause that coincides with starvation reports `kStarved`, never `kReady`.
- A stream that is not the master never starves playback. Video that falls behind audio is dropped and counted, and
  the keyframe skip of ADR-0024 applies.
- The tail between the end of input and the decoder's last output is not starvation.
- When audio finishes before video, video becomes the master and can starve.

### Invariants

| | Invariant | Test (`PresentationControllerTest`) |
|-|-----------|------|
| P1 | No `kReady` in a generation before every stream is prerolled | `ReadyNeedsEveryStreamPrerolled` |
| P2 | The clock advances only while presenting | `PresentationGrammarTest.RandomInputsKeepTheEventGrammar` |
| P3 | `kPresenting` only follows `kReady`, and `kStarved` only follows `kPresenting` | `PresentationGrammarTest.RandomInputsKeepTheEventGrammar`, `ARateSetWhilePrerollingAppliesOnceReady` |
| P4 | A track ends only when drained and exhausted, the player ends once after every track, and nothing follows | `EndOfStreamFollowsTheLastOutput`, `HeldOutputDoesNotEndWhileTheClockIsHeld` |
| P5 | A stream whose input has not ended is prerolled or grantable, so preroll cannot deadlock | `AFullStreamCountsAsPrerolled`, `PresentationGrammarTest.RandomInputsKeepTheEventGrammar` |
| P6 | Only the clock master starves playback | `LateVideoNeverStarvesWhileAudioIsTheMaster`, `VideoBecomesTheMasterWhenAudioEndsFirst` |
| P7 | `kReady` always means prerolled, also when a pause coincides with starvation | `StarvationWinsOverASimultaneousPause` |
| P8 | No grant after the input ended or above the watermark | `GrantsStopAtTheWatermarkAndTheUnitCap`, `InputEndClosesGrantsForThatStream` |

### Reference player rules

These rules bind the reference player, which implements them (see [media clock](media-clock.md#output-backpressure-and-readiness)).

- The player owns one controller. It calls `SetRate` from `SetPlaybackRate`, `Reset` from `Seek` and `Flush`, and
  `Update` after every decoder event, rate change and output poll, all on the control sequence.
- It delivers the returned events in order with the current ticket, holds or releases the media clock as
  `clock_running` says, and forwards a decoder's grant only while the stream is in `grantable`.
- Decoded output that does not fit the frame queue or the audio ring waits in a staging list on the
  control sequence and moves when the sink has made room. Nothing ahead of the clock is dropped.
- Frames before the seek position are discarded on arrival and do not count towards a level.
- The frame queue releases a frame the moment it leaves: when the sink takes it, when a newer due frame passes it
  over, when the clock expires it and when a generation change clears the queue. The scratch list that selection
  uses holds no frame once `TakeDueFrame` returns. The queue guards its slots with a short mutex, because the
  control sequence expires and clears while the sink's thread takes; no call into the port or onto the control
  sequence happens under it.
- With a nonzero `max_units`, the open frames that the decoder, the queue, the sink and the player hold for a
  video track never exceed the decoder's frames in flight plus `max_units` plus two: one frame that the sink
  presents and the player's current frame for `GetCurrentFrame`. A `max_units` of zero means no unit cap, so the
  bound does not apply. A caller that keeps the descriptors that `GetCurrentFrame` returned keeps those frames
  open as well. A port whose frames own scarce platform objects, such as the browser `VideoFrame` of the
  WebCodecs path, relies on this bound.
- `ReferencePlayerOptions` lets a port replace the default flow limits of either stream type when it creates the
  reference player, so a port with a small decoder pool can lower `max_units`. Without an option the limits are
  `PresentationController::DefaultLimits`.
- A sink that stops pulling does not stop playback: levels follow the clock, and the output poll expires what the
  clock has passed once the sink has been silent for two seconds of wall time (or has never pulled). While the
  sink pulls more often than that, expiry belongs to the sink: it passes over the frames that a newer due frame
  supersedes, so a control sequence that wakes late does not turn frames into drops.
- A frame that leaves the queue, whether presented or passed over, wakes the control sequence at once, so the
  decoder is granted room for more output without waiting for the next output poll. Wake-ups are coalesced.
- The headless video sink models a display that refreshes 60 times a second. When it wakes late it offers the
  frame source each missed refresh time in turn before the current time, so a late timer drops frames only when
  the clip is faster than the modelled display. A gap of more than two seconds of media time, or a clock that moved backwards,
  is not replayed.
- `GetCurrentFrame` returns the first frame at or after the position once the player is ready.

### Other ports

A port that hands media to a platform pipeline maps that pipeline's signals to the same events. For Media Source
Extensions: `canplay` after a seek or a start is `kReady`, `playing` is `kPresenting`, `waiting` while playing is
`kStarved` and `ended` is the track-less `kEndOfStream`. Such a port grants whenever its buffer has room, so the
sample store drains into the platform buffer and the platform's quota is the high watermark.

## Sample store and ready state

`umbra::pipeline::SampleStore` (`umbra/pipeline/internal_include/umbra/pipeline/sample_store.h`) is used on the
control sequence only.

| Call | Behaviour |
|------|-----------|
| `SetTracks` | Replaces the track set with the audio and video streams of a source |
| `Append` | Adds samples in decode order. The buffered end is the latest end of any sample. Fails for an unknown track, a sample of another track, or a track that has ended |
| `MarkEnded` | The source has no more samples for the track |
| `Read` | Returns up to a grant's maximum of unread samples and advances the read cursor. The samples stay in the store and share their bytes with the copies |
| `AtEnd` | The track has ended and every sample was read, so the next grant carries end of stream |
| `Ahead` | The buffered end minus a position, the minimum over the tracks that have not ended; infinite when all have |
| `BufferedRange` | The range every track covers; a track that has ended does not limit the end |
| `EvictBefore` | Removes read samples before the last read keyframe at or before the cutoff. Unread samples are never evicted |
| `Covers` | Whether every track retains data at a position: its first retained sample starts at or before it and its buffered end is after it, or at it for a track that has ended |
| `Rewind` | Moves every read cursor to the last keyframe at or before a position, if every track retains one and the position is inside its buffered data. Otherwise nothing changes |
| `Clear` | Drops every sample and end mark for a new generation |

[ADR-0053](../adr/0053-replace-buffered-media-at-a-splice-when-a-selection-changes.md) adds the replacement of one
track's run and the configuration in effect for each sample: `BeginReplacement`, `AppendReplacement`,
`ResetDeliveredConfigurations` and the `read_end` level are described in [track switching](track-switching.md#store-the-splice).
`Read` sets `config_change` on the first sample that needs a configuration other than the one the port holds, also
after a rewind.

### Generations

The store belongs to a **source generation**: the ticket of the last `SampleSource::Seek`, or of the open. A batch
or an end of stream from the source is accepted only when it carries that ticket. The **port ticket** advances on
every `Seek`, `Flush` and recreation of the player, and is not consulted when samples enter the store.

- A seek that the store cannot serve clears the store, seeks the source and seeks the port with one new ticket, so
  both generations change together.
- A seek that `Rewind` can serve, and a recreated player, advance only the port ticket. The source keeps its
  position and its outstanding request, and the store keeps its samples. `SampleSink::PlaybackPosition`,
  `PlaybackRate`, `TakeBufferStarvation` and `AdaptationLimitsFor` ([adaptation limits](adaptation-limits.md))
  answer for the source generation, so a source that asks with its own ticket keeps getting answers after such a
  seek.
- A seek is served by the store only when `Covers` holds for its presentation time, so a position beyond the end of
  an ended track, or at the buffered end of a track that is still loading, goes to the source.

### Fill loop

For each track, Umbra requests samples from the source when all of these hold: no request is outstanding for the
track, the store has not marked it ended, and `BufferManager::CanFetch` accepts the store's buffered end and bytes
against the forward goal and the budget. The loop is evaluated after a source opens or seeks, after each batch
arrives, after each write to the port and on each `timeupdate` tick, so it follows the playhead without a timer of
its own. A source answers a request with samples or with end of stream.

### Drain loop

A `NeedsData` grant is recorded against its track and stays until a write or an end of stream consumes it or the
generation changes. A grant is served at once when the store has unread samples, and otherwise when the next batch
arrives. When the store is at the end of a track, the grant carries `EndOfStream`.

### Ready state

| Value | Condition |
|-------|-----------|
| `HAVE_NOTHING` | No metadata |
| `HAVE_METADATA` | The port has not reported `kReady` for this generation |
| `HAVE_CURRENT_DATA` | The port is ready and `Ahead(position)` has not yet reached the threshold since the last seek or load, or the port reported `kStarved` and has not reported `kReady` since |
| `HAVE_FUTURE_DATA` | The port is ready or presenting and `Ahead(position)` has reached the threshold |
| `HAVE_ENOUGH_DATA` | As above with the larger amount of the [playback state machine](playback-state-machine.md#readystate) |

The thresholds gate the way up. Once `readyState` has reached `HAVE_FUTURE_DATA` it stays there, whatever
`Ahead(position)` becomes, until the port reports `kStarved`, a seek begins or a new source loads.
`HAVE_ENOUGH_DATA` falls back to `HAVE_FUTURE_DATA` when `Ahead(position)` drops below its amount and never
further. A buffer that shrinks while the port still presents therefore fires no `waiting` and keeps the port rate;
only the port, which knows that it has run out of output, can stall playback.

The threshold is `buffer.start_threshold_ms` after a load and after a seek, and `buffer.rebuffer_threshold_ms`
from a `kStarved` until the port reports `kPresenting` again, as [buffering](buffering.md) describes. A seek during
a stall returns to the start threshold. The amount ahead no longer depends on what the port has accepted, so both
thresholds are reachable on every port.

[ADR-0053](../adr/0053-replace-buffered-media-at-a-splice-when-a-selection-changes.md) decided this rule, which
[track switching](track-switching.md#stall-rule) depends on: a replaced run starts short and must not stall.

### Invariants

| | Invariant |
|-|-----------|
| U1 | At most one source request is outstanding per track and ticket |
| U2 | A port grant is never dropped: it is served, or it is discarded with its generation |
| U3 | Umbra never writes without a grant or beyond its maximum |
| U4 | Unread samples are never evicted, and a rewind either moves every track or none |
| U5 | `readyState` is at least `HAVE_FUTURE_DATA` only after `kReady` in the generation and not between `kStarved` and the next `kReady` |
| U6 | A positive rate is applied only at `HAVE_FUTURE_DATA` or above |
| U8 | While the port presents, `Ahead(position)` falling below a threshold neither lowers `readyState` below `HAVE_FUTURE_DATA` nor fires `waiting`; only `kStarved` does |
| U7 | A sample enters the store only with the current source generation, whatever the port ticket is |

`SampleStoreTest` covers the store's part of U2 and U4: read order, retention, the end of a track, eviction that
keeps the restart keyframe and never touches unread samples, and atomic rewinds. `MachineTest` covers the
state machine's part:

| | `MachineTest` cases |
|-|---------------------|
| U1 | `FetchingStopsAtTheForwardGoalWithoutAnyPortGrant`, `AtMostOneRequestIsOutstandingPerTrack`, `RequestsResumeWhenThePlayheadAdvancesWithoutAGrant`, `ThePortCanNeverStopOrStartARequest` |
| U2 | `AGrantIsServedWhenTheNextBatchArrives`, `AGrantAtTheEndOfATrackCarriesEndOfStream`, `AnEndOfStreamWaitsForAGrantAndIsNeverDropped`, `StoredSamplesDrainBeforeEndOfStream` |
| U3 | `AWriteNeverExceedsItsGrant`, `SmallerBatchesAreStoredAndServedAsGrantsArrive` |
| U5 | `WritesAloneDoNotResumeAStarvedPlayer`, `StarvedPortBuffersUntilThePortIsReadyAgain`, `StarvationWhilePausedSettlesInPausedOnceReady`, `StarvedIsIgnoredUnlessThePortWasPresenting`, `SeekWhileStarvedAbandonsTheStall` |
| U6 | `APositiveRateWaitsForFutureData`, `TheRebufferThresholdIsReachableWithASmallPortGrant` |
| U8 | `FallingBelowTheRebufferThresholdWhilePresentingDoesNotStall`, `CrossingTheRebufferThresholdBackAndForthOnlyFiresCanPlayThrough`, `StarvationNeedsTheRebufferThresholdAndAReadyPortToResume`, `AfterResumingFromStarvationTheBufferMayShrinkAgain`, `ASeekResumesAtTheStartThresholdAfterPlaybackStarted`, `ASeekDuringStarvationResumesAtTheStartThreshold` |

U4 and U7 have their state-machine tests with the buffered seek (#904):

| | `MachineTest` cases |
|-|---------------------|
| U4 | `ARewoundSeekRestartsAtTheKeyframeOfEveryTrack`, `ASeekWhereATrackHasNoRestartKeyframeSeeksTheSource`, `ASeekOutsideTheStoredRangeSeeksTheSourceWithOneTicket` |
| U7 | `ABatchRequestedBeforeARewoundSeekIsAppendedAfterIt`, `TheSourceKeepsItsTicketAcrossARewoundSeek`, `SeekDiscardsPartialSourceGrant` |

`SeekBackwardInsideTheBackBufferNeedsNoSourceSeek`, `SeekForwardInsideTheForwardBufferNeedsNoSourceSeek`,
`FastSeekInsideTheStoreRestartsAtTheSnappedKeyframe`, `ARewoundSeekCompletesFromTheStoreWithoutAFetch`,
`ARewoundSeekIntoAnEndedStoreSendsEndOfStreamAgain`, `ARecreatedPlayerResumesFromTheStore` and
`ARecreatedPlayerOutsideTheStoreSeeksTheSource` cover the rest of the buffered seek.

## Status on main

| Part | State |
|------|-------|
| Contract version 16 and `PlayerState::kStarved` | Done. The state machine holds `HAVE_CURRENT_DATA` from `kStarved` until `kReady` |
| `PresentationController` and its tests | Done |
| `SampleStore` and its tests | Done. The state machine uses it |
| Reference player: controller, staging and end of stream after the last output | Done (#900) |
| State machine: fill loop, drain loop and the ready-state rule on the store | Done (#901). Port grants only drain the store, `readyState` follows `SampleStore::Ahead`, and the refill timer, the ledger and the underflow inference are gone |
| Conformance cases for the presentation states | Done (#903). `PresentationConformance` runs on the modelled fake port and on the desktop port |
| Seeks inside the store and recreation without a refetch, with the source generation split from the port ticket | Done (#904) |
| Replacement of one track's run at a splice, and the configuration in effect for each sample | Store, planner and contract version 17 done (ADR-0053); the state machine wiring, the adaptive source and the MSE port are open ([track switching](track-switching.md#status-on-main)) |

## Conformance cases

The [conformance kit](porting-guide.md#suites) runs these cases in `PresentationConformance` for every port that
claims `kPresentationFixture`. Each case states the events a port must produce:

1. After creation with a rate of zero and enough data, `kReady` arrives once and the media time does not move.
2. No `kPresenting` arrives before `kReady` in a generation, also when the rate was set first.
3. With a positive rate and no further data for the master, `kStarved` arrives and the media time stops.
4. After `kStarved` and more data, `kReady` arrives before any `kPresenting`.
5. A video stream that receives no data while audio continues does not produce `kStarved`.
6. The track-less `kEndOfStream` arrives only after the media time reached the end of the last output.
7. After `Seek`, no event of the old generation arrives and `kReady` follows the first presentable output.
8. Decoded output that was not late is never counted as dropped while the port is prerolling or ready.

The cases are, in order, `ReadyArrivesOnceAfterPrerollAndHoldsTheClock`, `PresentingNeverPrecedesReady`,
`StarvationIsReportedWhenTheMasterRunsOut`, `ReadyPrecedesPresentingAfterStarvation`,
`VideoWithoutDataDoesNotStarveWhileAudioPlays`, `EndOfStreamFollowsTheLastOutput`,
`SeekAbandonsTheOldGenerationAndPrerollsAgain` and `OutputThatWasNotLateIsNeverCountedAsDropped`.
