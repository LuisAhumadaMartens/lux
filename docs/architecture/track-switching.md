# Track switching

A manual choice of audio track or video quality replaces the media that is already buffered for that track, from a
splice point just ahead of what the port holds.
[ADR-0053](../adr/0053-replace-buffered-media-at-a-splice-when-a-selection-changes.md) records why. This page is the
model: the terms, the states, the rules, the invariants and who owns what. It builds on the queues of the
[presentation flow](presentation-flow.md).

## Terms

| Term | Meaning |
|------|---------|
| Track | One pipeline track. Video is track 1 and audio is track 2, and a track keeps its number across selections |
| Run | The samples the store holds for one track, in decode order |
| Access point | A sample from which decoding can start: `EncodedSample::key_frame` |
| Commit point | The media time up to which the port holds a track's samples and cannot give them back |
| Restart | The source abandons what it has not delivered for one track and resumes at an access point in a window |
| Splice | The store cuts the old run and continues with the restarted stream |
| Recall | A splice that removes samples the port already received, on a port that can truncate |

## Flow

```mermaid
sequenceDiagram
  participant UI as Menu or API
  participant M as PlaybackStateMachine
  participant S as SampleSource
  participant St as SampleStore
  participant P as Port
  UI->>M: SelectAudioTrack(id)
  M->>S: SelectAudioTrack(id)
  M->>M: PlanTrackRestart(commit point, lead)
  M->>S: RestartTrack(ticket, track, window)
  M->>St: BeginReplacement(track)
  Note over St,P: the old run keeps draining into the port
  S-->>M: OnSamples(track, restarted stream)
  M->>St: AppendReplacement(track, samples, recall floor)
  St-->>M: joined at S (recalled or not)
  opt recalled
    M->>P: TruncateTrack(ticket, track, S)
  end
  Note over St,P: grants now read the old run up to the cut, then the replacement
```

Only `SelectAudioTrack` and `SelectVideoTrack` start this flow. `ClearVideoTrackSelection` and automatic switches
apply to the next fetch, as before. The `change` event is fired when the selection is made, once, and the switch
causes no `seeking`, `seeked` or `waiting` event.

## Commit point and restart window

`PlanTrackRestart` (`umbra/pipeline/internal_include/umbra/pipeline/track_switch.h`) turns what the state machine
knows about a track into the window it passes to the source. It is a pure function.

| Input | Source |
|-------|--------|
| `position` | The playhead |
| `read_end` | `SampleStore::TrackLevel::read_end`: the latest end of any sample read for the track |
| `buffered_end` | `SampleStore::TrackLevel::buffered_end` |
| `rate` | The rate the port is asked to play at; zero while paused |
| `end_written` | End of stream was already written to the port for the track |
| `SwitchPolicy::video_lead` | One second by default |
| `SwitchPolicy::truncation_guard` | `PortLimits::truncation_guard` of the port |

| Step | Rule |
|------|------|
| Held | `max(read_end, position)`, or `position` when nothing was read |
| Commit point, port cannot truncate | Held. No plan when the end was already written, because the whole track is committed |
| Commit point, port can truncate | `min(held, position + guard)` |
| Lead | Video: `video_lead` multiplied by the rate, with the rate capped at 16. Audio: none, because every sample is an access point |
| `latest` | `max(buffered_end, commit point)`, so the replacement never starts after the old run ends |
| `earliest` | `min(commit point + lead, latest)` |

No plan is made for a text track, an unknown position, a negative or non-finite rate, or an invalid policy. With no
plan, the selection applies to the next fetch.

The lead only affects latency. If the fetch takes longer than the lead, the first access point is behind the commit
point when it arrives and the splice happens at the next one.

`RecallFloor(position, policy)` is `position + guard` on a port that can truncate and nothing otherwise. The state
machine evaluates it when a batch arrives, not when the selection is made, because the playhead has moved.

## Source: `RestartTrack`

```cpp
struct TrackRestart {
  penumbra::MediaTime earliest;
  penumbra::MediaTime latest;
};
virtual bool RestartTrack(penumbra::SeekTicket ticket, uint32_t track_id, const TrackRestart& window);
```

| | Contract |
|-|----------|
| Refusal | Returns false and changes nothing when the source cannot restart one track (a progressive source that cannot seek), the ticket is not its current one, the track is unknown or the window is not finite or is reversed. The default implementation refuses |
| Abandon | After a true return, no sample of the track that was fetched for the earlier position is delivered, and the request outstanding for the track is void. In-flight fetches of that stream are cancelled or their results discarded |
| Position | The source resumes with the rendition that is currently selected. When every sample of the stream is an access point, it starts with the unit (segment or sample) that contains `earliest`. Otherwise it starts at the first access point it can address at or after `earliest`, and no later than the unit that contains `latest` |
| First sample | The first sample delivered after a restart is an access point and carries `config_change` with the complete configuration of the stream, whether or not it differs from what was delivered before |
| Delivery | Samples follow in decode order in answer to `RequestSamples`, and the end of the stream is reported as usual |
| Isolation | The other tracks keep their position, their requests and their configuration. The source ticket does not change |
| Supersession | A later restart of the same track replaces an earlier one. A `Seek` replaces every restart |

A source can hold part of a video group after it has delivered its access point to the store.
Before restarting the fetch, the state machine asks `QueuedVideoContinuation()` how many queued samples
precede the next access point. It requests that tail under the usual batch and byte limits. The old frames
then remain available if the port passes the first replacement access point while the request is in flight.
If the tail cannot be retained, the source keeps its queue and the selection applies to the next fetch.

`SampleSource::VideoReplacementBelow(height)` answers, without changing anything, whether a restart of the video track
would resume with a rendition below `height` (`kAvailable`), cannot (`kUnavailable`) or cannot tell yet (`kUndecided`).
The default answer is `kUnavailable`, and the source router forwards the call.

`FakeSampleSource` (`test/umbra/pipeline/fake_sample_source.h`) implements the contract when `restartable` is set,
with sparse video access points when `mark_access_points` is set. `RestartContractTest` states each row as a test,
and the adaptive source must pass the same statements. The source router wraps the adaptive source that every
manifest load uses, and it forwards `RestartTrack` like the selection calls: a wrapper that kept the default would
refuse every restart, so a manual choice would apply to the next fetch only (`SourceRouterTest.ForwardsTrackRestartsToTheAdaptiveSource`).

## Progressive sources

A progressive file interleaves its tracks, so the progressive source cannot fetch one of them alone. The selected
stream is delivered under the pipeline track number of the first stream of its kind, which keeps the port's track
numbers fixed. `RestartTrack` moves the demuxer back and reads the file again, drops what the other tracks already
received, and delivers the newly selected stream from there.

The restarted stream can begin before `earliest`: the demuxer resumes at an access point of the whole file, and no
later than shortly before the other tracks. The splice rule drops what precedes the cut. A second video stream starts
at its own next access point.

What the other tracks already received is recognised by decode time. A container can time a sample slightly differently
when reading starts elsewhere (Matroska rounds to its tick and evens audio out from the first block read), so anything
within 1 ms of the last forwarded time counts as received.

A stream that differs from the first one only in its language keeps that stream's configuration, so the port is not
asked to change anything.

A source that cannot seek, or has no seek index, cannot read the file again. The selection then takes effect from the
data still to be read, and it is refused when the port could not change to the new configuration in place.

## A port that cannot change in place

Some ports cannot reconfigure a running decoder for the newly selected track, for example from AAC to AC-3. The port
then answers the write with `kUnimplemented`. If the track was selected by hand and the refused sample announces a
different configuration, the state machine adopts that configuration, empties the sample store, creates a new player
and seeks the source to the playhead. Replaying the store would hand the new player samples of the old stream.

## Store: the splice

`SampleStore` gains a replacement state per track.

| Call | Behaviour |
|------|-----------|
| `BeginReplacement` | Marks the track as replacing. The run, the cursor, the end mark and the byte count do not change. Calling it again starts a new replacement, which must announce its own configuration |
| `Replacing` | Whether the track is replacing. `TrackLevel::replacing` reports the same |
| `Append` | Fails with `kFailedPrecondition` while the track is replacing, so a batch of the restarted stream cannot enter the old run by mistake |
| `AppendReplacement` | Examines one batch of the restarted stream and joins it when it can. Fails with `kFailedPrecondition` when the track is not replacing |
| `MarkEnded` while replacing | The restarted stream ended before it joined. An ended run stays as it is and the replacement is over. For a run that had not ended the call returns `kAborted` and changes nothing |
| `Clear` | Ends any replacement, as a new source generation does |
| `Rewind` | Refused while any track is replacing, and refused when a track would restart before its last splice |

### The rule

`AppendReplacement(track, samples, recall_from)` looks at the samples in order.

1. A `config_change` on any sample, joined or dropped, becomes the configuration the source has announced.
2. A sample is a **candidate** when it is an access point with a finite presentation time `S`.
3. Its **cut** is the index of the first old sample, in decode order, whose presentation time is at or after `S`,
   or the end of the run.
4. The **limit** is the read cursor. With `recall_from`, it is the smaller of the read cursor and the first old
   sample presenting at or after `recall_from`.
5. The first candidate whose cut is not below the limit **joins**: the old samples from the cut onwards are removed,
   the cursor moves back to the cut if it was beyond it, the end mark is cleared, and the candidate and the rest of
   the batch are appended. Everything in the batch before the candidate is dropped.
6. A batch with no such candidate is dropped whole, and the track stays replacing.

The result says whether the replacement joined, at which presentation time, how many samples were dropped, and
whether the cut was below the cursor (`recalled`). The store holds no pending replacement samples, so a replacement
that cannot join costs no memory.

Cutting at the first old sample **in decode order** that presents at or after `S` keeps every reference a retained
sample needs, because references precede their dependants in decode order. With reordered frames, an old frame that
follows the cut in decode order but presents before `S` is removed as well. Renditions that are aligned on segment
boundaries have no such frame.

### Configuration in effect

| State | Meaning |
|-------|---------|
| `initial` | The stream configuration from `SetTracks`, which is what a new player is created with |
| `announced` | The latest configuration the source announced on the track. It survives `Clear` |
| Entry `configuration` | `announced` at the time the sample was stored |
| `delivered` | The configuration of the last sample handed out, which is what the port holds |

`Read` sets `config_change` on a sample when its configuration differs from `delivered` by
`SameStreamConfiguration` (`umbra/pipeline/internal_include/umbra/pipeline/stream_configuration.h`), and clears it
otherwise. `ResetDeliveredConfigurations` sets `delivered` back to `initial` and is called after a player is
created again. A recalled splice forgets `delivered`, so the first sample after a truncation always carries its
configuration: the store cannot know how much of the removed media the port had already configured itself for. A replacement that joins without having announced a configuration since `BeginReplacement` is
rejected with `kInvalidArgument`, which is how a source that breaks the restart contract is found.

## Port: truncation (contract version 17)

A port that hands samples to a platform buffer holds far more than a port that decodes itself. It sets
`PortLimits::truncation_guard` and implements `Player::TruncateTrack`. The exact contract is in the
[port contract](port-contract.md#player-and-capabilities).

| | Port cannot truncate | Port can truncate |
|-|----------------------|-------------------|
| `truncation_guard` | Unset | A duration, zero or more |
| Commit point | What was read from the store | The media time plus the guard |
| A joined replacement | Never removes a read sample | May recall read samples, and the state machine then calls `TruncateTrack(ticket, track, S)` |
| After the call | — | The track's grant and an unreported end of stream are withdrawn; the port asks for data again |

`FakePort::SetTruncationGuard` makes the fake port a truncating port, and `FakePlayer::Truncations` lists the calls.

The media time moves between the state machine reading it and the port checking the guard. Audio has an access
point every few tens of milliseconds, so the first one past the recall floor can already be inside the guard when
the call arrives, above all on a slow machine. The state machine therefore calls `TruncateTrack` before the store
changes. For a splice that recalls, `kOutOfRange` rejects only that access point: the store offers the next one, and
if the batch has none left the track stays replacing. Recreating the player for this refusal would empty the platform
buffer and, on the web, show a current time of zero while the media source is attached again. Moving on loses no
media, because the old run still covers the time up to the access point that joins.

A refused splice that recalls nothing is different. It only withdraws an end of stream that was written, and the old
run has no media after it, so a later access point would drop the replacement's samples before it and leave the track
empty there. That refusal still recreates the player, as any other failure does, and the refetch at the current
position keeps every sample.

## State machine

The state machine keeps no switch state of its own: `SampleStore::Replacing` is the state.

| From | Event | Action | To |
|------|-------|--------|----|
| Steady | Manual selection accepted by the source, a plan exists and `RestartTrack` returns true | `BeginReplacement`; the track's outstanding request is void | Replacing |
| Steady | Manual selection, but no plan or `RestartTrack` returns false | None; the selection applies to the next fetch | Steady |
| Replacing | A batch that does not join | Request again | Replacing |
| Replacing | A batch that joins | If recalled: `TruncateTrack`, forget the track's grant and its written end of stream. Record the rendition change as evidence | Steady |
| Replacing | The port refuses every recalling access point of a batch with `kOutOfRange` | Request again | Replacing |
| Replacing | The port refuses a splice that recalls nothing, or fails a truncation in any other way | Recover as for a recreated player: refetch every track at the current position | Steady |
| Replacing | Another manual selection of the same track | Plan, `RestartTrack` and `BeginReplacement` again | Replacing |
| Replacing | The stream ends unjoined and the old run had ended | None | Steady |
| Replacing | The stream ends unjoined and the old run was open (`kAborted`) | Recover as for a recreated player: refetch every track at the current position | Steady |
| Replacing | A seek | `Rewind` refuses, so the store is cleared and the source seeks | Steady |
| Any | `AppendReplacement` fails | A fatal player error: the source broke the restart contract | — |

A selection that has not joined leaves samples of the old stream in the store, for example after playback ended. Until
a replacement joins or the store is emptied, a seek does not rewind the store: it asks the source again, unless
`SampleSource::CanRefetch` answers that the source cannot.

Fill rule: a replacing track is requested whenever no request is outstanding for it, whatever its buffered end and
its end mark say, because the old run's level says nothing about the replacement. The byte budget still applies.

Drain rule: unchanged. Grants read from the cursor. While a track is replacing they read the old run, and an old
run that has ended and is fully read still ends the track.

### Stall rule

The ready state follows this table, which the [presentation flow](presentation-flow.md#ready-state) states for the
state machine (#975). A replaced run starts short, so without it every splice would fire `waiting`.

| Value | Condition |
|-------|-----------|
| `HAVE_METADATA` | The port has not reported `kReady` for this port generation |
| `HAVE_CURRENT_DATA` | The port is ready and the entry threshold has not been reached since the generation began or since the last `kStarved` |
| `HAVE_FUTURE_DATA` | Entered when the port is ready or presenting and `Ahead(position)` is at least the entry threshold. Left only by `kStarved`, a seek or a new source |
| `HAVE_ENOUGH_DATA` | At `HAVE_FUTURE_DATA` and `Ahead(position)` is at least the larger amount. Falls back to `HAVE_FUTURE_DATA` below it |

The entry threshold is `buffer.start_threshold_ms` after a load and after a seek, and `buffer.rebuffer_threshold_ms`
from a `kStarved` until the port presents again.

## Invariants

| | Invariant |
|-|-----------|
| T1 | A track's samples reach the port in decode order. Every old sample handed out precedes the replacement, and the first replacement sample is an access point |
| T2 | Without recall, a sample that was read is never removed and a replacement never joins behind the read cursor. With recall, nothing that presents before the recall floor is removed |
| T3 | The old run is unchanged until a replacement joins. A late, slow or failed replacement costs latency and no media |
| T4 | Every sample the store hands out is preceded, in hand-out order, by the configuration in effect for it, and an equal configuration is not announced again |
| T5 | Switching one track changes neither the other tracks, the source ticket, the port ticket, the clock nor the presentation state |
| T6 | A later restart supersedes an earlier one, and a seek supersedes every restart |
| T7 | No rewind is served while a track is replacing, and after a splice no rewind serves media from before it |
| T8 | A joined replacement reopens an ended track. A replacement that ends unjoined leaves an ended run ended and is reported for an open run |
| T9 | Bytes, the buffered end and the read end describe exactly the samples retained |
| T10 | A splice never lowers `readyState` below `HAVE_FUTURE_DATA`; only `kStarved` does |
| T11 | A manual selection fires one `change` event and no `seeking`, `seeked` or `waiting` event |
| T12 | `TruncateTrack` discards in write order from the first sample at or after its position, never inside the guard, reports no state and withdraws the track's grant |

| | Tests on main |
|-|---------------|
| T1 | `SampleStoreSpliceTest`: `AReplacementJoinsAtItsFirstAccessPoint`, `SamplesBeforeTheAccessPointAreDropped`, `TheCutFollowsDecodeOrderForReorderedFrames` |
| T2 | `AnAccessPointBehindTheCursorIsNeverJoined`, `AReorderedFrameAlreadyReadBlocksAnEarlierSplice`, `RecallRemovesReadSamplesFromTheSplice`, `RecallNeverReachesBehindItsFloor`, `AnInfiniteRecallFloorIsRejected`, `ARefusedSpliceMovesToTheNextAccessPoint`, `ASpliceRefusedEverywhereChangesNothing` |
| T3 | `TheOldRunIsUntouchedUntilTheReplacementJoins`, `AnAccessPointBehindTheCursorIsNeverJoined`, `AReplacementMayStartPastTheOldRun` |
| T4 | `AReplacementWithoutAConfigurationIsRejected`, `AnEqualConfigurationIsNotAnnouncedAgain`, `ADifferentAudioConfigurationIsAnnouncedOnce`, `TheCutRemovesAnEarlierSwitchInTheOldRun`, `AReplacementBackToTheEarlierConfigurationIsSilent`, `ARewindAnnouncesTheConfigurationInEffectThere`, `ARecreatedPortIsToldWhatDiffersFromItsStart`, `ARecalledTrackIsAlwaysToldItsConfiguration`, `ClearEndsAReplacementAndKeepsTheSourceConfiguration` |
| T5 | `TheOtherTrackIsNotTouched`; `RestartContractTest.TheOtherTrackKeepsItsPosition` |
| T6 | `ASecondReplacementNeedsItsOwnConfiguration`; `RestartContractTest.ALaterRestartSupersedesAnEarlierOne`, `ARestartVoidsTheRequestThatWasOutstanding` |
| T7 | `RewindIsRefusedWhileATrackIsReplacing`, `RewindNeverReturnsToTheSupersededRun` |
| T8 | `AJoinedReplacementReopensAnEndedTrack`, `AnEndedRunStandsWhenItsReplacementNeverJoins`, `AnOpenRunReportsAReplacementThatEndsUnjoined` |
| T9 | `BytesAndTheBufferedEndFollowTheSplice`, `ReadEndFollowsTheCursor`, `AppendsAreRoutedByTheReplacementState` |
| T12 | `PortTest`: `APortWithoutATruncationGuardCannotTruncate`, `TruncationDiscardsOneTrackFromAPositionAndReopensIt`, `TruncationFollowsWriteOrderForReorderedFrames`, `TruncationInsideTheGuardOrWithBadArgumentsChangesNothing`, `AStaleTruncationIsIgnoredAndAReportedEndCannotBeTakenBack` |

The window rules have `TrackSwitchPlanTest`, and the source contract has `RestartContractTest`. T10 is invariant U8 of
the [presentation flow](presentation-flow.md#sample-store-and-ready-state). The state machine's rows, T6, T7, T8, T10, T11 and T12 have
`TrackSwitchTest` (#978): `AnAudioSwitchWhilePlayingSplicesAtTheCommitPoint`, `AVideoSwitchJoinsAtTheFirstAccessPointAfterTheLead`,
`ALateVideoDeliveryJoinsAtTheNextAccessPoint`, `ASecondSelectionSupersedesTheFirst`, `ASeekWhileReplacingSeeksTheSource`,
`ASeekBeforeAJoinedSpliceSeeksTheSource`, `ATruncatingPortRecallsFromTheSpliceAndWritesTheEndAgain`,
`ASpliceThePortsClockHasPassedMovesToTheNextAccessPoint`, `ARefusedSplicePastWhatThePortHoldsNeedsNoTruncation`,
`ARefusedSpliceThatRecallsNothingRecreatesThePlayer`, `ATruncationThatFailsRecreatesThePlayerAndRefetches`,
`AReplacementThatEndsUnjoinedOnAnOpenRunRefetches`, `ASpliceDoesNotLowerTheReadyState` and the cases for a source that refuses.

## Ownership

| Thing | Owner |
|-------|-------|
| Which rendition is selected, and where a restarted stream begins inside the window | The source |
| The window, the lead and the decision to replace | The state machine, through `PlanTrackRestart` |
| Whether and where a replacement joins, and the configuration in effect | The sample store |
| Media already handed over, and giving it back | The port |

Everything runs on the control sequence. The store and the planner hold no reference to the source or the port.

## Status on main

| Part | State |
|------|-------|
| `SampleStore`: replacement, splice, configuration in effect, rewind floor, `read_end` | Done, with `SampleStoreSpliceTest` |
| `PlanTrackRestart`, `CommitPoint`, `RecallFloor` | Done, with `TrackSwitchPlanTest` |
| `SampleSource::RestartTrack` and the fake source | Done, with `RestartContractTest` |
| Contract version 17: `Player::TruncateTrack`, `PortLimits::truncation_guard`, fake port | Done, with `PortTest`. The web port sets the guard (#979); no other production port does |
| Stall rule in the state machine | Done (#975) |
| State machine: manual selections restart and splice; delivered configurations reset on recreation | Done (#978), with `TrackSwitchTest`. The video lead is `PlaybackStateMachine::Config::track_switch_video_lead_ms` (1000 ms, not a setting) |
| Adaptive source and segment fetcher: restart one stream kind | Done (#976), with `AdaptiveSourceRestartTest` and `RestartStreamTest`. The limits are in the [adaptive source](adaptive-source.md#limits) |
| Conformance cases for truncation | Open (#977) |
| MSE port truncation | Done for the player and the driver (#979), with `MsePlayerTruncationTest` and `web/media_source_driver.test.mjs`. The browser tests can now use the state machine's restarts |
| Evidence tests for switch latency and continuity | Open (#980) |

A manual selection now restarts its track on every source that accepts `RestartTrack`: the adaptive source does, and so
does a progressive source that can seek.

## Not covered

- Automatic switches do not replace buffered media. An up-switch that replaces low-quality media could use the same
  restart and splice.
- Forward eviction under memory pressure could use `RestartTrack` to refetch what it removed.
- Text tracks do not pass through the sample store; their cues are replaced by the text track list.
- A period change inside the window is left to the source, which may refuse the restart.
