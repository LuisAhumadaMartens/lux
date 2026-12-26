# Live timeline

[ADR-0060](../adr/0060-publish-one-live-timeline-from-the-source-and-decide-live-state-in-the-state-machine.md)
decides how a live presentation reaches the public API. A source publishes one value, the live timeline, each time
its live edge moves. The playback state machine keeps the latest one and derives the seekable range, the port
timeline, the live-edge state, the seek to live and the recovery behind the window from it and the playhead. The
model and its rules are in `umbra/pipeline/live_timeline.*`. They read no clock, no manifest and no settings, so
tests feed them plain values and every user of the source contract can include them. The builders that derive a
timeline from a presentation, and the policy from the settings, are in `umbra/pipeline/live_timeline_builder.*`.

## The value

`LiveTimeline` has ten fields, all on the media timeline that `currentTime` uses.

| Field | Meaning |
|---|---|
| `window_start` | The earliest position whose media can still be fetched |
| `edge` | The end of the last available segment |
| `target_latency` | The distance from the edge that the join and the seek to live use |
| `min_latency` | The latency below which the controller slows down, resolved with the target |
| `max_latency` | The latency above which the controller seeks to live |
| `min_rate` | The lowest catch-up rate, from the settings and the manifest |
| `max_rate` | The highest catch-up rate, from the settings and the manifest |
| `edge_step` | The longest interval by which the edge advances at once |
| `segment_duration` | The target duration of a whole segment |
| `clock_position` | The position of the source's synchronised clock, when the edge is not a measure of it |

The **latency origin** is `clock_position` when the source publishes one and `edge` otherwise. `LiveLatencyOrigin`
returns it. Only a DASH stream whose segments are available early publishes a clock position, as
[ADR-0084](../adr/0084-measure-dash-latency-from-the-clock-when-segments-are-available-early.md) decides; for every other stream the origin is the edge, as before.

A source fills `SourceDescription::live` when it opens and calls `SampleSink::OnLiveTimelineChanged` afterwards. An
absent value means that the presentation is not live. A source does not publish a seekable range while it publishes
a timeline. It also reports where it starts delivering in `SourceDescription::start_position`.

## What the adaptive source publishes

`HlsLiveTimeline` reads the playlist window of the presentation: `window_start` and `window_end` of `LiveInfo`, with
the target duration as the edge step. The source publishes it after each playlist reload that changes it.

While an LL-HLS playlist plays at low latency, the edge is `LiveInfo::partial_window_end` instead: the earliest end
among the selected media playlists counting the parts listed for the segment still being written
([ADR-0062](../adr/0062-deliver-ll-hls-parts-as-chunks-of-their-parent-segment.md)). `window_end` stays the end of
complete segments, and a playlist played at regular latency keeps it as its edge.

`DashLiveTimeline` calls `DashAvailableWindow` with the wall clock and the UTC offset, so the window is the
availability window bounded by `timeShiftBufferDepth`. The edge step is `maxSegmentDuration`, or the duration of the
longest last segment among the resolved tracks when the MPD omits it. The source publishes after each MPD refresh
and from a timer that fires once per edge step (at least every 500 ms, and every 2 s when the step is unknown),
because the window also moves when no refresh arrives. Before it publishes, each tick extends an open DASH series to
the current availability window, so a stream without `minimumUpdatePeriod` keeps growing, as [live DASH](dash-live.md)
describes. The extra wake that finds an early available segment publishes too.

When a resolved track has a positive or unbounded `availabilityTimeOffset`, the edge leads the clock by up to the
offset. `DashLiveTimeline` then sets `clock_position` to the corrected time minus `availabilityStartTime`, held between
`window_start` and one edge step past the edge. A healthy stream stays below that bound, because the clock trails the
edge by less than one segment. A clock past it means that the edge stopped moving or that the device clock is ahead of
the server, and the bound keeps either from reading as latency without limit.

A timeline equal to the last published one is not sent again. A timeline with a clock position differs on every
publication.

### Target latency

`ResolveLiveTargetLatency` gives both builders the same target. It runs `ReadLiveManifestSignals` and
`ResolveLiveLatencyConfig`, so the precedence is the one of the [latency controller](live-latency.md): the
`live.target_latency_ms` setting when it differs from its default, the manifest (`ServiceDescription`, `HOLD-BACK`,
`suggestedPresentationDelay`), three segment durations, then the schema default. A configured latency band that is
out of order makes the resolver fail, and the timeline then uses the manifest value. The HLS builder passes
low-latency mode when `DecideHlsLowLatency` accepts the playlist, so an LL-HLS playlist targets `PART-HOLD-BACK`
instead of `HOLD-BACK`; see [HLS low-latency mode](hls-delivery-directives.md#low-latency-mode).

### The join

`LivePosition` is the latency origin minus `target_latency`, never before `window_start` and never past `edge`. The
source starts there unless the join has a start of its own: `hls.live.start_offset_ms`, `EXT-X-START` or `dash.live.start_delay_ms`. Those go through
`HlsLiveStartPosition` and `DashLiveStartPosition` as before and do not change the live position.

### The end of a live presentation

When a refresh turns the presentation static, the source calls, in this order:

1. `OnDurationChanged` with the finite duration.
2. `OnSeekableRangeChanged` with the range from the first position that the selected tracks still list to the
   duration.
3. `OnLiveTimelineChanged` with no value.

### Clock source

`live.clock_sync.source` selects the entries that `ResolveDashUtcOffset` tries. `auto` keeps the behaviour that
[live DASH](dash-live.md) describes. `manifest` drops the fallback to `dash.live.default_utc_timing_url`.
`http_date` ignores the MPD's entries and sends one HEAD request for the MPD URL, reading its `Date` header.
`device` sends nothing. Each choice ends with the device clock when its source fails. HLS does not use the setting.

## What the state machine does

`PlaybackStateMachine` holds the timeline and a `LivePolicy`, which the player reads from the `live.*` settings at
each load.

| Rule | Function | Result |
|---|---|---|
| Seekable range | `LiveSeekableRange` | `window_start` to `edge`; with `live.dvr.enabled` off, from the live position minus the allowance to `edge` |
| Allowance | `LiveEdgeAllowance` | `edge_step` plus `live.seek_to_live_threshold_ms` |
| At the live edge | `IsAtLiveEdge` | The playhead is no further behind the live position than the allowance |
| Behind the window | `IsBehindLiveWindow` | The playhead is before the start of the seekable range |
| Recovery | `BehindWindowDestination` | Window start plus one segment, capped at the live position; the live position; or nothing for the `error` policy |
| Latency | `LiveLatency` | The latency origin minus the playhead |
| Smoothed latency | `SmoothedLiveLatency` | The origin plus the time since it moved, capped at one edge step and at `edge` plus one step, minus the playhead |

The edge step belongs to the allowance because the edge is a step function. A stream that plays at its target is
behind the live position by up to one step just after the edge advances, and
`LivePolicyTest.AStreamAtItsTargetStaysLiveAcrossAnEdgeStep` holds that with a threshold of zero.

### Open

When a source opens with a timeline and no start was requested, the machine adopts `start_position`, clamped into
the seekable range, as the playhead. It issues no seek, because the source already delivers from there. A port
clock that has not anchored on the first sample still reads zero, so the machine ignores port times that are before
the window start or more than two segments before the join. The first port time past that floor is accepted, and
any seek removes the floor.

### Evaluation

`EvaluateLive` runs when a timeline arrives, at the end of each re-evaluation, on the `timeupdate` timer and after
play and pause. It updates the live-edge state and queues `liveedgechange` when the state changes. A fatal error
and the end of a live presentation set the state to false. A new load clears it without an event, as `emptied`
already tells the app that every attribute was reset.

It then checks the window. Nothing happens while the element is paused, seeking or ended. Otherwise a playhead
behind the window is recovered at once:

- A playhead that still holds the join floor has presented nothing, so it goes to the live position with no
  warning.
- `seek_to_window_start` and `seek_to_live` queue `warning` with `LiveBehindWindow` and then seek. The context holds
  `policy`, `position_ms`, `window_start_ms` and `destination_ms`.
- `error` fails with the same code as a fatal error, which maps to `MEDIA_ERR_NETWORK`.

The recovery seek runs inside the source's callback, as the seek that follows a shorter duration already does.

### Port timeline

`CurrentTimeline` sends the derived seekable range to the port with the duration. It is pushed when the range
changes, so an element-backed port keeps its live seekable range current
([seek generations](seek-generations.md)).

## Latency control

The machine feeds the [live latency controller](live-latency.md) from the timeline, so the target, the latency band
and the rate band come from the same resolution as the join, and the sample is measured from the same latency origin. The `timeupdate` timer takes one sample per tick while
the element is playing at normal speed and following the live edge. A decision to seek runs the same seek as
`SeekToLive()`. A decision to change the rate multiplies the rate of the app, which stays visible as `playbackRate`;
`PlaybackStateMachine::GetLiveCatchUpRate` reports the multiplier.

The machine follows the live edge from the join. It stops following when the app seeks, pauses or changes
`playbackRate`, so a viewer who rewinds into the DVR window is never pulled back. It follows again after
`SeekToLive()`, and when a playing element is back within the live-edge allowance.

## Public API

`Player::SeekToLive()`, `is_at_live_edge()`, `live_latency()`, `target_latency()` and `LiveEdgeChangeEvent` are thin
projections of the machine. They are experimental. The C ABI, the JavaScript and Swift bindings and the LIVE badge of
the shared UI do not expose them yet.

## Tests

- `test/umbra/pipeline/live_timeline_test.cc` covers both builders with fixed clocks, the window slide, the clock
  offset, the clock position and its bound, the target precedence and every policy rule with both origins.
- `MachineTest` in `test/umbra/pipeline/playback_state_machine_test.cc` covers the join, the port clock floor, the
  seek to live, the state while paused, the three recovery policies, the range without DVR and the end of a live
  presentation.
- `AdaptiveSourceTest` covers the published HLS timeline across a sliding window and `EXT-X-ENDLIST`, the DASH
  timeline against a simulated livesim2 stream with a 60-second `timeShiftBufferDepth` and device clocks that are 30
  seconds wrong, and the `device` clock source.
- `DashUtcTimingTest` covers the clock source choices.
- `LiveClockPositionTest` in `test/umbra/pipeline/playback_state_machine_test.cc` covers a timeline with a clock
  position: the target held behind the clock, the estimate restarting at each publication and the seek to live.
- `LiveCatchUpTest` in the same file covers the wiring of the controller: the rate band, the seek beyond the maximum
  latency and its cooldown, the app seeking, pausing and changing the rate, the rate range and step of a port, a
  refusing port, a rebuffer and the end of a live presentation.
- `PlayerTest` covers the public members, the event and the settings.

Runs against a real livesim2 and a local mediamtx stream are not part of these tests.
