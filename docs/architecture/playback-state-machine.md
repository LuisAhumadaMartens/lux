# Playback state machine

The playback state machine (#89) is the controller that owns an element's playback state. It runs on the control
sequence ([ADR-0015](../adr/0015-threading-and-task-runners.md)), drives one Penumbra player through the pull-flow
port contract ([ADR-0016](../adr/0016-penumbra-port-contract.md), [port contract](port-contract.md)) and follows the
HTML media element algorithms ([ADR-0023](../adr/0023-public-api-surface-and-media-error.md)). The HTML specification
is the oracle: resource selection, the load algorithm, `play()` and `pause()`, the seeking state, the ready state
change steps, the ended steps and the list of pending play promises. Code comments are not used in Lux, so the
rules live here.

The machine is internal. Its headers are in `umbra/pipeline/internal_include/umbra/pipeline/` (target
`umbra::pipeline`, not installed). The public `HTMLMediaElement`-shaped `umbra::player::Player` (#95) wraps it, and
`NetworkState`, `ReadyState`, `PlayResult` and `PlayCallback` are installed C++20 types in `umbra/player/`, which the
machine reuses. The sidecars in `docs/api/cpp/umbra/player/` document each public member.

## Files

| Header | Contents |
|--------|----------|
| `playback_state_machine.h` | `PlaybackStateMachine`, its `Config` and the `MediaError` record |
| `playback_state.h` | `PlaybackState`, the transition table (`IsLegalTransition`) and `StateTracker` |
| `media_events.h` | `MediaEventType`, `MediaElementState` and the queue entries; it re-exports the public `NetworkState`, `ReadyState`, `PlayResult` and `PlayCallback` |
| `event_queue.h` | `EventQueue`, the notify-then-pull queue |
| `sample_source.h` | `SampleSource` and `SampleSink`, the seam to the data sources |

## Threading and lifetime

- Every public method, and every callback from the port or a source, runs on the control sequence. The constructor
  binds a `SequenceChecker`. Nothing blocks.
- The port player is created through `penumbra::PlayerFactory` with a `CallbackDispatcher`. Port callbacks never call
  the machine inline: the receiver posts a new control task (the port contract forbids port calls inside a callback)
  and that task checks the port generation and the event ticket, so events from a replaced player or an older seek
  generation are dropped.
- Sources receive a `SampleSink` that is only valid for the load that created it. A reload, an error or `Shutdown()`
  invalidates it, and later calls are ignored. A source's `Open`, `RequestSamples` and `Seek` may call the sink
  inline. The machine destroys a closed source on a later control task, so it is safe to be torn down from inside
  one of those calls.
- `Shutdown()` (also run by the destructor) follows ADR-0015's order: stop accepting API calls, close the source,
  `Stop()` the port player, stop the dispatcher, then release. The queued events and the callbacks of pending
  `play()` calls are destroyed without running. A `Stop()` that is not yet quiescent (`kUnavailable`) keeps the
  player and dispatcher alive in a retry task (every 10 ms) until it succeeds, as the port contract requires.
- Embedders read attributes through accessors, which reflect the machine immediately (`paused` after `pause()`,
  `currentTime` after a seek). Events are delivered through `EventQueue`: the first entry pushed into an empty queue
  calls the notify hook, outside any lock, and the embedder drains with `Drain()`. The load algorithm removes the
  queued events with `DropEvents()`, which also advances `DropCount()`. `Player::DispatchEvents()` reads the count
  when it drains and again before each event, so a `Load()` made by a listener also removes the events that were
  drained and not yet delivered. Play completions are never removed.

## States

`PlaybackState` is derived from the HTML attributes after every input, and every change goes through the transition
table, so an illegal change asserts in debug builds (`StateTracker::Transition`). The table below also states how each
state maps onto `networkState`, `readyState` and `paused`.

| State | `networkState` | `readyState` | Meaning |
|-------|----------------|--------------|---------|
| `idle` | `NETWORK_EMPTY` | `HAVE_NOTHING` | No resource selected. Initial state, and the state after `Load(nullptr)` or a reset |
| `loading` | `NO_SOURCE` or `LOADING` | `HAVE_NOTHING` | Waiting for resource selection or for the source to report its streams |
| `prerolling` | `LOADING` or `IDLE` | 1 to 3 | Metadata known and the port player exists. Waiting for the first fill to `HAVE_FUTURE_DATA` |
| `ready` | `LOADING` or `IDLE` | 3 or 4 | First preroll finished and `paused` is true. Playback has not been started since |
| `playing` | `LOADING` or `IDLE` | 3 or 4 | `paused` is false and the element is potentially playing |
| `paused` | `LOADING` or `IDLE` | 3 or 4 | `paused` is true after `pause()`, or after a seek, a recovery or playback that was started once |
| `seeking` | unchanged | 1 to 4 | `seeking` is true |
| `buffering` | `LOADING` or `IDLE` | 1 or 2 | Prerolled earlier, not seeking, and `readyState` is below `HAVE_FUTURE_DATA`: an underflow, a recovery or a seek that finished without enough data |
| `ended` | `IDLE` | 3 or 4 | Playback ended, and `paused` is true |
| `error` | `NO_SOURCE` before metadata, otherwise `IDLE` | unchanged | A fatal `MediaError` is set. Only a reload leaves this state |

The derivation order is: error, empty, no metadata, seeking, not yet prerolled, ended, below `HAVE_FUTURE_DATA`,
playing, then ready or paused. `ready` applies only when the previous state was `prerolling` or `ready`.

The `ended` attribute is not the same as the `ended` state. As in HTML, the attribute is true only while playback has
ended and `loop` is off. Setting `loop` on an element that has ended makes the attribute false at once, without an
event and without leaving the `ended` state: the position stays at the end, `paused` stays true and the next `play()`
still seeks to the start. Clearing `loop` again while the element is still at the end makes the attribute true again.
The state carried by an event holds the attribute as it was when the event was queued.

The position that the machine reads from the port clock never exceeds a finite duration. A control sequence that wakes
late can read a clock that has already run past the end, and `timeupdate` must not report that overshoot before the
end of playback sets the position to the duration.

## Transition table

Any state except `idle` can move to `idle`: `Load()` resets the element first, as the HTML load algorithm does.
Self transitions never happen. The other legal transitions, and what causes them, are:

| From | To | Cause |
|------|----|-------|
| `idle` | `loading` | `Load()` with a source, before resource selection queues `loadstart` |
| `loading` | `prerolling` | The source reports its streams and the port player is created |
| `loading` | `error` | Resource selection finds no source, the source fails to open, no stream is playable, or the port cannot create the player |
| `prerolling` | `ready` | `readyState` reaches `HAVE_FUTURE_DATA` while `paused` |
| `prerolling` | `playing` | `readyState` reaches `HAVE_FUTURE_DATA` while not `paused` (`play()` before data, or autoplay) |
| `prerolling` | `seeking` | A seek, or the default start position applied at metadata |
| `prerolling` | `error` | A fatal error |
| `ready` | `playing` | `play()` |
| `ready` | `seeking` | A seek |
| `ready` | `buffering` | The port player is recreated, so data is lost |
| `ready` | `ended` | The port reports that all output drained |
| `ready` | `error` | A fatal error |
| `playing` | `paused` | `pause()` |
| `playing` | `seeking` | A seek, or a loop restart |
| `playing` | `buffering` | Underflow, or a recreated player |
| `playing` | `ended` | The port reports that all output drained and `loop` is false |
| `playing` | `error` | A fatal error |
| `paused` | `playing` | `play()` |
| `paused` | `seeking` | A seek |
| `paused` | `buffering` | The port player is recreated |
| `paused` | `ended` | The port reports that all output drained |
| `paused` | `error` | A fatal error |
| `seeking` | `prerolling` | The seek finished before the first preroll completed |
| `seeking` | `playing`, `paused` | The seek finished with `readyState` at least `HAVE_FUTURE_DATA` |
| `seeking` | `buffering` | The seek finished with `readyState` of `HAVE_CURRENT_DATA` |
| `seeking` | `error` | A fatal error |
| `buffering` | `playing` | Enough data again and not `paused` |
| `buffering` | `paused` | Enough data again and `paused` |
| `buffering` | `seeking` | A seek |
| `buffering` | `ended` | The port reports that all output drained |
| `buffering` | `error` | A fatal error |
| `ended` | `seeking` | `play()` at the end, or a seek |
| `ended` | `error` | A fatal error |

The reset transitions and every row above are exercised by `EveryLegalTransitionIsExercised`,
`LoadFromEveryStateResetsToIdleThenLoading` and the table test, which compares `IsLegalTransition` with an
independent copy of this table. Every transition is also reported to `Config::on_transition` as a
`StateTransition`; #50's trace macros will subscribe to that hook when they land.

## Seeking

`currentTime` uses an accurate seek. The sample source resolves the requested presentation time and the decode
start independently: it starts demuxing from the preceding keyframe, while the port seeks to the exact
presentation time so decoded video before the target is not presented and audio is trimmed at the target.
`fastSeek()` resolves its presentation time to a keyframe. The default snap policy is `previous`; `nearest` picks
the closer keyframe. Targets are clamped to zero and the known duration before resolution.

A seek advances the port ticket and resets per-track grants. A newer seek invalidates callbacks and samples from
older tickets and replaces the in-flight target.

The machine resolves the seek point with the source and then asks the sample store whether it can serve it: the
resolved presentation time must lie inside the retained range of every track (`SampleStore::Covers`) and every track
must retain a keyframe at or before the decode position (`SampleStore::Rewind`). When it can, only the port ticket
advances. The source keeps its position, its ticket and any request in flight, and the store keeps its samples, so
a seek backwards inside the back buffer or forwards inside the buffered data issues no `SampleSource::Seek` and no
request for media the store holds. A batch that was requested before the seek and arrives after it is appended
because the source ticket did not change. Otherwise the store is cleared, the source is seeked, and one new ticket
serves both the port and the source. Fast seeks use the same rule after their snap policy. A player recreated after a
port error takes the same route, so it restarts from the store at the last position. `readyState` after either kind
of seek is `HAVE_METADATA` until the port reports `kReady`, and then follows the amount buffered ahead, so `canplay`
follows `seeked` without a fetch when the store holds enough. The `seeking` event is queued only when entering the seeking
state; completion queues `timeupdate` and `seeked` once the port has presentable data, or once it reports that every
stream drained, after which playback ends. A seek while paused leaves the port paused and still waits for the
target frame to become ready.

The `playback.seek.default_mode` setting is for UI controls: the desktop window reads it when a key, pointer or
touch gesture arrives and issues `fastSeek()` instead of the `currentTime` setter when it is `fast`, so a change
applies to the next gesture. A click on the seek bar follows the setting. A drag scrubs with fast seeks and always
ends with an accurate seek. The window also routes `seeking` and `seeked` to the interface, so the playhead moves
to the position the player resolved and later `timeupdate` events apply. The HTML `currentTime` setter remains
accurate and `fastSeek()` remains fast regardless of that UI default.

The `playback.seek.fast_mode_snap` setting chooses between the previous and the nearest keyframe. The value of
`PlayerOptions::fast_seek_snap` is its port default, so an integrator or user value overrides it. `fastSeek()` reads
the setting when it runs, so a `Set` followed by `fastSeek()` in the same task uses the new policy.

A source reports a keyframe as the presentation position only when it has verified one. The seek map of a source
keeps the position used to start decoding separate from the verified position:

- A progressive MP4 file snaps to a sync sample of its video track, or of its first track when it has no video. The
  `nearest` policy compares the microsecond distances to the requested position.
- A fragmented MP4 file snaps to a `sidx` reference that starts with a stream access point of type 1 or 2, at the
  access point's time. A reference without one is not verified.
- A Matroska file snaps to a cue of its video track, or of its first track when it has no video. Cluster timestamps
  found by scanning, and cues that only name audio in a file with video, are not verified. Decoding still starts
  early enough for the codec's seek pre-roll, but the pre-roll never moves the position.
- For a progressive MPEG-TS stream, the state machine first looks for the required key frames in the sample store.
  If it needs more data, the source seeks the demuxer and scans video samples around the target. The `previous`
  policy chooses the last key frame at or before the target. The `nearest` policy also considers the next key
  frame and compares the distances in microseconds. During the scan, the seek stays pending and the source
  withholds samples. Once the source reports its choice, playback starts decoding from that key frame. A later
  seek supersedes the pending scan. An accurate seek goes directly to the requested position.
- An adaptive source resolves a fast seek to a segment boundary only when the boundary is known to be a keyframe: an
  HLS presentation that declares `EXT-X-INDEPENDENT-SEGMENTS`, or a DASH representation whose `startWithSAP` is 1 or
  2, set on the representation or inherited from its adaptation set. An explicit attribute on the representation
  is never replaced by the adaptation set's value, even when it is malformed.

A seek that cannot be verified is accurate: the source decodes from the previous keyframe and presents the requested
position, and the `nearest` policy falls back to the previous boundary for adaptive sources. A verified position is
clamped to the start of the timeline, so a negative first timestamp such as an AAC priming edit never moves a seek
before zero, and a position past the duration is not used. The reference player aligns the audio of each track
separately after a seek: a track trims samples before the target, pads a late start with silence and keeps the
timestamps of the samples it passes on. Frame-numbered GPU readback across MP4, TS and WebM and the
200-random-seek per-container run remain conformance evidence to add.

## Port contract assumptions

The Penumbra `Player` has no play or pause call. Contract version 16
([ADR-0049](../adr/0049-report-port-readiness-and-starvation-and-keep-the-forward-buffer-in-umbra.md),
[presentation states](port-contract.md#presentation-states)) defines `kReady`, `kPresenting`, `kStarved` and
`kEndOfStream`. The machine uses them as follows:

- A new player holds the clock at rate 0 until `SetPlaybackRate` is called. The machine sets 0 right after creation.
- Pausing, buffering, seeking and ending hold the port with `SetPlaybackRate(0)`. Playing sets the element's
  `playbackRate`. The machine only changes the port rate when the wanted value differs from the applied one.
- `kReady` means the port holds presentable data and the clock is not advancing: after a seek or a start, and when
  output starves. `kPresenting` means the clock advances. A track-less `kEndOfStream` means every stream drained, and
  per-track `kEndOfStream` events are ignored.
- `kStarved` after `kPresenting` is an **underflow**. `readyState` drops to `HAVE_CURRENT_DATA` and stays there
  until the port reports `kReady` again; data written in between does not end the stall. A `kStarved` that does not
  follow `kPresenting` is ignored.
- The machine does not infer an underflow from a `kReady` event. `kReady` while presenting is only a report that
  the clock is held, which the machine's own rate 0 and a pause both cause.
- Buffering holds the port at rate 0, so the machine, not the port, decides when to resume: playback restarts when
  the port is ready again and `Ahead` reaches `buffer.rebuffer_threshold_ms`, which is at least the preroll amount.
  The machine never stalls playback on its own: `Ahead` falling below a threshold while the port presents leaves
  `readyState` at `HAVE_FUTURE_DATA`.

Two loops move media, and neither drives the other ([presentation flow](presentation-flow.md#sample-store-and-ready-state)).
The machine owns a `SampleStore` between the source and the port.

The **fill loop** asks the source for samples. For each track with no outstanding request, whose store has not
ended, and for which `BufferManager::CanFetch` accepts the store's buffered end and byte total, the machine calls
`SampleSource::RequestSamples` with the current ticket and `Config::fetch_batch_samples` (32 by default). The
source may answer in one or more batches; each sample consumes one unit of the request, and the request is
outstanding until it is used up or the source signals end of stream. A batch that exceeds the outstanding request is
a fatal source contract violation, and an answer with an old ticket, or without an outstanding request, is dropped.
The loop runs after the source opens or seeks, after each batch and end of stream, after each port grant, after each
port event, after a memory pressure change and on every `timeupdate` tick, so it follows the playhead without a timer
of its own. While the element is paused, has not been played, and `preload` is not `auto`, the goal is lowered to
the amount that gives `HAVE_ENOUGH_DATA`, so a `preload="metadata"` element does not download the forward goal.

The **drain loop** serves the port. `NeedsData{track, max}` is recorded against the track and stays until a write or
an end of stream consumes it, or the generation changes. It is served from the store at once when the store has
unread samples (a write of at most `max` samples, in decode order) and otherwise when the next batch arrives. When
the store has ended and every sample was read, the grant carries end of stream. Each port grant permits one write.
A grant is never dropped, and a write never exceeds its grant.

**Track selection.** `SelectAudioTrack` and `SelectVideoTrack` ask the source first. When the source accepts a
different track, the machine plans a restart of that track's stream (`PlanTrackRestart`, from the position, the track's
read and buffered ends, the port rate and whether the end was written), calls `SampleSource::RestartTrack`, and marks the
track replacing in the store. The track's outstanding request is void and the fill loop requests it at once, whatever
its buffered end says, within the byte budget. A batch for a replacing track goes to `SampleStore::AppendReplacement`.
When it joins behind the read cursor, or after an end of stream that was written, the machine calls
`Player::TruncateTrack`, forgets the track's grant and its written end, and serves the new run from the splice. A
selection changes no ticket, clock or state, and fires no `seeking`, `seeked` or `waiting`. The video lead past the
commit point is `Config::track_switch_video_lead_ms` (1000 ms, 0 to 60000). A source that refuses, a missing plan, an
ended playback, or a selection of the track already in use leaves the selection to apply to the next fetch. A seek
while a track replaces clears the store and seeks the source. A replacement that ends before it joins an open run
refetches every track at the position, as a recreated player does. [Track switching](track-switching.md#state-machine)
has the transition table.

Before every request the back buffer is trimmed: `SampleStore::EvictBefore` removes read samples older than
`buffer.back_goal_ms` behind the playhead, keeping the keyframe that a restart needs, and removes everything behind
the playhead when the byte budget is exhausted or a memory pressure signal is active. Unread samples are never
evicted. Memory pressure also lowers the forward goal and the byte budgets, which stops fetching without removing
media ahead of the playhead.

### Overload replacement

When the port lowers its overload height (the dropped-frame trigger of ADR-0029), the tracker
raises a flag that the machine acts on at its next time update, never inside a source callback. The machine asks the
source `SampleSource::VideoReplacementBelow(overload)`, and the answer decides what happens to the flag:

| Answer | Meaning | Flag |
|--------|---------|------|
| `kAvailable` | The source's automatic decision picks a rendition of its active switching set whose height is below the overload | Kept until the restart is not refused |
| `kUnavailable` | The viewer chose a video track (`SelectVideoTrack` was accepted and the source has not cleared it), adaptation is off (`AdaptationLimits::automatic`), the active set has no rendition below the overload, or the source cannot restart one track | Cleared |
| `kUndecided` | The source cannot decide now, for example while a seek is pending | Kept, asked again at the next update |

The source owns the manual-selection state, so a selection that the source drops itself (a DASH seek into an audio-only
period) hands the overload back without the machine knowing. With `kAvailable` the machine restarts the video track as
for a manual choice, with one further condition: video of a coded height at or above the new overload must be buffered
at or after the earliest splice point (`SampleStore::HasVideoHeightAtLeast`), or the restart is pointless. The restart
picks no rendition itself: `AdaptiveSource::RestartTrack` runs its automatic decision, validates the restart window for the
chosen track and only then installs the selection and the restart together. A source that refuses is asked again at the
next time update. The flag is cleared by a restart, by any condition that makes one pointless, and by a new load. A
display change and a repeated report of the same overload never set it.
[Adaptation limits](adaptation-limits.md#what-a-source-does-with-the-limits) describes the cap.

## `readyState`

`readyState` is the minimum over the selected audio and video tracks, as ADR-0023 decides. It is computed from the
sample store: the end of the media that Umbra holds per track, which does not depend on what the port has accepted,
and the position.

| Value | Condition |
|-------|-----------|
| `HAVE_NOTHING` | No metadata |
| `HAVE_METADATA` | The port has not reported `kReady` for this generation. Every seek, flush and recreation starts here |
| `HAVE_CURRENT_DATA` | The port is ready, and `SampleStore::Ahead(position)` has not reached the threshold since the last seek or load, or the port reported `kStarved` and has not reported `kReady` since |
| `HAVE_FUTURE_DATA` | `Ahead` has reached the threshold: the larger of `playback.preroll_ms` and `buffer.start_threshold_ms` after a load or a seek, or `buffer.rebuffer_threshold_ms` from a `kStarved` until the port presents again |
| `HAVE_ENOUGH_DATA` | `Ahead` is at least twice `playback.preroll_ms`, or the threshold if that is larger. A track whose source has ended counts as unlimited |

The thresholds gate the way up only. `readyState` stays at `HAVE_FUTURE_DATA` or above, whatever `Ahead` becomes,
until `kStarved`, a seek or a new source. `HAVE_ENOUGH_DATA` falls back to `HAVE_FUTURE_DATA` when `Ahead` drops
below its amount and never further, so the `canplaythrough` event is the only one that repeats while the buffer
moves around the threshold.

Both amounts are capped at the forward goal, so a threshold above the goal cannot make `HAVE_FUTURE_DATA`
unreachable.

[ADR-0053](../adr/0053-replace-buffered-media-at-a-splice-when-a-selection-changes.md) decided this rule, and
[track switching](track-switching.md#stall-rule) depends on it.

`playback.preroll_ms` is an integer from 0 to 10000. The machine's default is 500 ms until #2 and the settings schema
(#7) fix the default. `PlaybackStateMachine::ValidateConfig` rejects values outside the range. The doubled amount for
`HAVE_ENOUGH_DATA` is a placeholder until ABR (#11) can say when playback can run through.

## Events

`Load()` takes a factory for the source, not the source. It resets the element at once, as the load algorithm
does, and with a factory it sets `networkState` to `NETWORK_NO_SOURCE` and posts resource selection to the control
sequence. That task is the machine's form of HTML's "await a stable state": it sets `NETWORK_LOADING`, queues
`loadstart`, calls the factory and opens the source. Events queued by the task that called `Load()` therefore come
before `loadstart` (web-platform-tests `error-sequence.html`). A factory that returns no source fails the load with
`CodecUnsupported`, whatever the `preload` hint.

A browser runs the stable-state steps before it runs any other task, so no listener sees the element between the
reset and the selection. The machine keeps that guarantee by holding delivery: from `Load()` until the selection
task has run, `EventQueue::Drain()` returns nothing and the queue keeps its entries. When delivery resumes, the
notify hook is called if an entry arrived in an empty queue, or a drain was refused, in the meantime. The hold ends
with the selection task, with a later `Load()` (which supersedes the pending selection and starts its own), with a
fatal error and with `Shutdown()`, so a queue can never stay held.

`Play()` before the selection task sets `paused` to false and queues `play` and `waiting` first. The source is then
opened even with `preload` `none`, and a failed selection rejects the pending play with `kNotSupported` after
`error`.

Events are queued as they are fired, each with the attribute values at that moment (`MediaElementState`), and a play
callback is queued as a `PlayCompletion` between them. The order below is what the tests assert and what HTML's
algorithms give.

| Operation | Queue order |
|-----------|-------------|
| `Load(source)` from a loaded element | `play` rejections (`kAbort`) at once, then `abort` (if `LOADING` or `IDLE`), `emptied`, `timeupdate` (if the position was not 0), `ratechange` (if the rate changed to the default). Events that were queued and not yet delivered are removed, including those a running `DispatchEvents()` has already drained; play completions stay. `loadstart` follows from the selection task, after anything the calling task queued |
| Metadata | `durationchange` (if known), `loadedmetadata` |
| `readyState` rises | `loadedmetadata`, `loadeddata` (first time since load), `canplay` and `playing` with the resolved promises (when it passes `HAVE_FUTURE_DATA` and `paused` is false), `canplaythrough`, then autoplay `play` and `playing` |
| `readyState` drops from `HAVE_FUTURE_DATA` or more | `timeupdate`, `waiting`, only if the element was potentially playing |
| `play()` | `play`, then `waiting` below `HAVE_FUTURE_DATA`, otherwise `playing` followed by the resolved promises. Already playing: only the resolution. At the end it seeks to 0 first |
| `pause()` | `timeupdate`, `pause`, then the pending promises reject with `kAbort` |
| Seek | `seeking`, the `readyState` drop above, and when data is back `timeupdate`, `seeked`, then the `readyState` rise above |
| Fetch completed (the source ended every track) | `progress`, `suspend`, `networkState` becomes `IDLE` |
| Metadata with a video stream | `durationchange`, `resize`, then `loadedmetadata`. Audio-only media fires no `resize` |
| Fetching, every 350 ms | `progress`, only if data arrived since the last one. The cadence stops when the fetch completes, fails or is aborted |
| Fetching, no data for 3 s | `stalled`, once per stall. It needs an outstanding source request, or a source that has not opened yet |
| Playing, every `timeupdate_interval_ms` | `timeupdate`, unless one is still queued. The interval is 15 to 250 ms, 250 by default |
| `Load()` with `preload` `none` and no autoplay | `loadstart`, `suspend`, `networkState` becomes `IDLE`, and the source is opened by `Play()` or by leaving `none` |
| Degraded source error | `warning` with the `ErrorDetail`. Playback continues |
| End of playback | `timeupdate`, `pause` and `kAbort` rejections (only if not paused), `ended`. With `loop` it seeks to 0 instead |
| Fatal error | `error`. Before metadata the pending promises then reject with `kNotSupported` |
| Rate, volume | `ratechange`, `volumechange` |

`PlayResult` has the codes of ADR-0023: `kOk`, `kNotAllowed` (the `Config::allow_playback` hook refuses),
`kNotSupported` (the element failed with `MEDIA_ERR_SRC_NOT_SUPPORTED`) and `kAbort`. A completion is always queued,
never run inline. `ratechange` follows a new value of `playbackRate` or `defaultPlaybackRate`, and `load()` resets
`playbackRate` to `defaultPlaybackRate`.

## Errors and recovery

The machine owns the part of the recovery ladder of [ADR-0018](../adr/0018-error-model-and-recovery.md) that concerns
the port. Retries, failover and rendition exclusion belong to the sources (#127).

- A port error with `kTransient` is telemetry only. #50 will receive it.
- A port error with `kRecreate`, or a failed port `Seek` or an unsupported in-band configuration change, enters the
  ladder at step 4: the machine stops and releases the player, creates a new one with a larger ticket, and seeks to
  the last position. `readyState` drops, so `waiting` fires if the element was playing. After
  `Config::max_recreate_attempts` (default 2) recreations the error is fatal, as it is when the new player cannot
  be created. The count returns to zero only when the playhead is `Config::recreate_progress_ms` (default 1000) or
  more away from the position of the last recreation, and on `Load`. Reaching `kPresenting` does not refill it, so a
  fault that recurs at one position ends in one `error` instead of a loop
  ([seek generations](seek-generations.md)).
- A fatal port error, source failure, or player creation failure sets `error`, closes the source, stops the player
  and fires `error`. A status that carries an `ErrorDetail` payload keeps it. Otherwise the machine builds a detail
  from the port error category: `kDecode` gives `kMediaCorrupt`, `kCapability` gives `kCodecUnsupported`, other
  categories give `kPlayerInternal`. A creation failure gives `kCodecUnsupported` (`kUnimplemented`,
  `kInvalidArgument`) or `kDecoderInitializationFailed`.
- Before metadata the `MediaError` code is always `MEDIA_ERR_SRC_NOT_SUPPORTED` (4) and `networkState` becomes
  `NETWORK_NO_SOURCE`, as HTML's media element failure steps say. After metadata the code is the catalogue's
  `media_error` for the detail, and `networkState` becomes `NETWORK_IDLE`.
- Degraded source errors do not stop playback. They raise a `warning` event that carries the `ErrorDetail`, which
  is an Lux extension and not an HTML event. Recoverable errors are not application events. They are ignored
  here and will reach telemetry when #50 lands.

## Deliberate differences from the HTML algorithms

- `load()` resets `readyState` to `HAVE_NOTHING` without firing the ready state change events, as browsers do.
- Every seek drops `readyState` to `HAVE_METADATA` until the flushed port is ready again, even when the sample store
  serves it without a fetch (see [seeking](#seeking)), so `canplay` fires after `seeked`.
- Event attribute values are captured when an event is queued, not when a task would run.
- `playbackRate` accepts finite non-negative values only: reverse playback is out (ADR-0024, port contract).
  The public error mapping is #95.

## Deferred

| Behaviour | Issue |
|-----------|-------|
| `defaultPlaybackStartPosition` via `#t=`, `srcObject`, `<source>` children (the public API of #95 has `src`, the `MediaError` object, `preload` as a stored hint and `canPlayType()`) | sources, #127 |
| `suspend` after metadata for `preload` `metadata` (the player prefetches instead, which HTML allows) | sources, #127 |
| Recoverable and transient errors as telemetry | #50 |
| Seekable ranges other than a source's known range | #91 |
| Clock start on the first audio sample, `preservesPitch`, rate muting outside 0.25 to 4 (port and clock work; the machine only sets the rate) | #90, #92 |
| Fragment pass-through (`WriteFragment`), text streams, several disjoint `buffered` ranges | sources, #91 |
| Wiring `on_transition` and the recoverable errors to `LUX_TRACE` and telemetry | #50 |
| The preroll default and the settings schema entry | #2, #7 |
| Retries, failover and rendition exclusion (ladder steps 1 to 3) | #127 |

## `MediaError` mapping

The public `umbra::player::MediaError` has the HTML code, a message that starts with the catalogue code
(`LUX-1003: Network request failed`) and the `ErrorDetail`. Three rules decide the code:

1. Before metadata, the code is always `MEDIA_ERR_SRC_NOT_SUPPORTED` (4), as the HTML failure steps say.
2. Afterwards, the catalogue code decides. Each code declares its `MediaError` number in the
   [error catalogue](../reference/error-catalogue.md), and `MediaErrorCodeFor()` returns it.
3. A code the catalogue does not know falls back to its category, with one fallback per category:

| Category | Fallback code |
|----------|---------------|
| network | `MEDIA_ERR_NETWORK` (2) |
| manifest | `MEDIA_ERR_SRC_NOT_SUPPORTED` (4) |
| demux | `MEDIA_ERR_DECODE` (3) |
| decode | `MEDIA_ERR_DECODE` (3) |
| drm | `MEDIA_ERR_DECODE` (3) |
| text | `MEDIA_ERR_DECODE` (3) |
| ads | `MEDIA_ERR_NETWORK` (2) |
| player | `MEDIA_ERR_DECODE` (3) |

The message never contains the context, so it holds no URL. `detail()` returns the context that the error
writer already redacted with `UrlRedactor`, and `category()`, `platform_code()` (the `platform_error_code` field)
and `http_status()` expose the extended detail. A catalogue code can map to a different number than the default
of its category, for example `PlayerCancelled` is `MEDIA_ERR_ABORTED`. The mapping tests assert every catalogue
entry and every category.

## Tests

`test/umbra/pipeline/` runs the machine on `TestTaskEnvironment` against `penumbra::test::FakePort`, with
`FakeSampleSource` standing in for a data source (it can hold deliveries to inject a stall). No test sleeps. The
suites cover the transition table, the queue, every state and transition, the event orders above, the play
bookkeeping, seek, loop and end, stall and recovery, port recreation, fatal errors, reload from every state, and
destruction in every state (including a `Stop()` that fails twice). CI runs them under ASan and TSan with the rest
of the unit tests.
