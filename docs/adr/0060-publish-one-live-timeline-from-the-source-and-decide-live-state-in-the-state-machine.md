# 0060 — Publish one live timeline from the source and decide live state in the state machine

- **Status:** Accepted
- **Date:** 2026-12-13
- **Deciders:** @LuisAhumadaMartens
- **Definition issue:** #218

## Context

[ADR-0046](0046-hold-live-latency-with-one-controller-and-a-narrow-catch-up-rate-band.md) decided that the
presentation model exposes a live timeline and named four experimental members of the public API: `liveLatency`,
`targetLatency`, `seekToLive()` and `isAtLiveEdge`. It left their shape, the behaviour behind them and four settings of
#218 without defaults. Everything in M8 waits on those answers: the latency controller of #219 has no timeline to
read, and LL-HLS (#222 to #224) and LL-DASH (#225, #226) have nowhere to report a part or chunk edge.

Main already holds most of the parts, and they do not agree with each other:

- The HLS source publishes the playlist window as the seekable range on every reload. The DASH source computes its
  availability window from the wall clock when it opens and never publishes it again, so `seekable` of a DASH live
  stream is frozen at the join.
- The distance from the edge is computed twice. The join uses `HlsLiveStartPosition` and `DashLiveStartPosition`
  (`EXT-X-START`, `HOLD-BACK`, `suggestedPresentationDelay`, three target durations). The controller uses
  `ResolveLiveLatencyConfig`, which also reads `live.target_latency_ms` and the DASH `ServiceDescription`. A seek to
  live needs one answer.
- The state machine starts a live stream at position zero and adopts the real position only when the port's clock
  anchors on the first sample, so `currentTime` is zero and far outside `seekable` while a live stream loads.
- When a live HLS stream ends, `duration` becomes the end of the playlist timeline and the seekable range is
  withdrawn, so `seekable` reads zero to the duration although the playlist no longer lists the media before its
  last window.
- Nothing notices that the playhead has left the window. ADR-0046 asks for a resume at the window start with a
  recoverable error, and [ADR-0018](0018-error-model-and-recovery.md) reports recoverable errors to telemetry only,
  while #218 asks for an event that the app receives.

## Decision drivers

- One live model for HLS, LL-HLS, DASH and LL-DASH, as ADR-0046 requires. The state machine, the controller and the
  API never see a protocol.
- One definition of the distance from the edge, shared by the join, the seek to live, the LIVE badge and the
  controller.
- The LIVE badge must not flicker on a healthy stream, whatever the segment duration.
- The state machine reads no wall clock, so its tests stay deterministic and the clock stays with the source that
  already owns UTC timing.
- The additions to the public API are experimental and follow the HTML shape: attributes, one method and one event.
- Each new setting has a default that is safe when the app does nothing.

## Considered options

1. **Pull.** The API asks the source for the window and the edge whenever it needs them, as `GetStartDate()` does.
2. **Push one timeline.** The source publishes a value with the window, the edge and the target each time the edge
   moves. The state machine keeps the latest one and decides everything from it and the playhead.
3. **Continuous edge.** The state machine extrapolates the edge from a wall clock between publications, as dash.js
   and Shaka Player do.

## Decision

Chosen option: **2**. The edge of both protocols is a step function: an HLS edge moves when a reload lists a new
segment or part, and a DASH edge moves when the clock makes the next segment available. Publishing each step is
exact, keeps the clock in the source and lets one sequence of values drive `seekable`, the port timeline, the badge
and the recovery. Option 1 cannot tell the port or a paused element that the window moved. Option 3 needs a clock in
the state machine and invents an edge that no request can fetch.

### The live timeline

`pipeline::LiveTimeline` is the value. A source publishes it in `SourceDescription::live` when it opens and through
`SampleSink::OnLiveTimelineChanged` afterwards. An absent value means that the presentation is not live.

| Field | Meaning |
|---|---|
| `window_start` | The earliest position whose media can still be fetched |
| `edge` | The end of the last available segment or part |
| `target_latency` | The distance from the edge that the join and the seek to live use |
| `edge_step` | The longest interval by which the edge advances at once |
| `segment_duration` | The target duration of a whole segment |

- **HLS.** The window is the playlist window of the selected renditions, and the edge is its end. The step is the
  target duration. Low-latency mode (#222) publishes the end of the last part and the part target as the step.
- **DASH.** The window is the availability window: `availabilityStartTime`, the synchronised clock,
  `availabilityTimeOffset` and `timeShiftBufferDepth`. The step is `maxSegmentDuration`, or the longest last
  segment when the MPD omits it. The source publishes after every MPD refresh and on a timer of one step, because
  the window also moves when no refresh arrives.
- A timeline equal to the last one is not published again.

The source no longer publishes a seekable range for a live presentation. The state machine derives it from the
timeline, so there is one source for the window.

### Target latency and the live position

The target latency is the one that `ResolveLiveLatencyConfig` resolves with the precedence of ADR-0046: the
`live.target_latency_ms` setting when it differs from its default, then the manifest (`ServiceDescription`,
`PART-HOLD-BACK` in low-latency mode, `HOLD-BACK`, `suggestedPresentationDelay`), then three target durations. A
configured latency band that is out of order is ignored for the timeline, and the manifest value is used.

The **live position** is `edge − target_latency`, never before `window_start`. A seek to live goes there. The join
goes there too unless the app or the playlist names a start for the join alone: `hls.live.start_offset_ms`,
`dash.live.start_delay_ms` or `EXT-X-START`. Those three keep their meaning and do not move the live position.

The source reports the join in `SourceDescription::start_position`. The state machine adopts it as the playhead when
no start was requested, so `currentTime` is inside `seekable` from `loadedmetadata` onwards. Until the port clock
has anchored on the first sample, it ignores a port time that is before the window or more than two segments before
the join.

### At the live edge

The playhead is at the live edge while it is no further behind the live position than `edge_step` plus
`live.seek_to_live_threshold_ms`.

Between two steps the playhead advances and the edge does not, and at a step the edge jumps ahead by up to one
`edge_step`. A stream that plays at its target is therefore up to one step behind the live position, and the step
belongs to the allowance so that the threshold means the same thing for 2-second and 10-second segments. The
default threshold is 5000 ms: a short rebuffer keeps the badge, and a viewer who pauses loses it within seconds.

The state machine evaluates the state when a timeline arrives, when the position is refreshed and around a seek,
play and pause. It fires `liveedgechange` when the answer changes, including when a presentation stops being live.
An element that is paused therefore loses the badge without polling.

### Latency

`liveLatency` is the published edge minus the playhead. It falls between two steps and rises at each one, as
ADR-0046 accepts for HLS. The controller of #219 has tolerances smaller than a segment, so it must smooth the
value. It may add the time since the timeline arrived, capped at one `edge_step`; that estimate is internal to the
controller and never reaches `seekable`.

[ADR-0084](0084-measure-dash-latency-from-the-clock-when-segments-are-available-early.md) amends this for DASH segments that are available early: the edge then leads the clock, so the source
publishes the position of its clock and the latency and the live position are measured from it.

### Seekable range and DVR

While a timeline is present, `seekable` is `window_start` to `edge`. With `live.dvr.enabled` off it is the region
that counts as live: from the live position minus the allowance above to the edge. `duration` stays `Infinity`.
A seek is clamped into the range, as before.

### Behind the window

The playhead is behind the window when it is before the start of the seekable range. The state machine acts when
that happens while the element is not paused and not seeking, which covers a long pause at the moment of resuming
and a stall that outlasts the window. A paused element is left where it is. A playhead that has presented nothing
since the join goes to the live position with no warning, whatever the policy, because no content was skipped.

`live.behind_window.recovery` chooses the action:

| Value | Action |
|---|---|
| `seek_to_window_start` (default) | Seek to the window start plus one `segment_duration`, never past the live position |
| `seek_to_live` | Seek to the live position |
| `error` | Fail with a fatal `MEDIA_ERR_NETWORK` |

The default follows ADR-0046. The margin is one segment because the first segment of a window is the next one to
expire.

Both seeks fire `warning` with the new catalogue error `LiveBehindWindow` before `seeking`. Its context carries the
policy, the position that was left, the window start and the destination, in milliseconds. ADR-0046 called this a
recoverable error. Under ADR-0018 that reaches telemetry only, and the viewer has lost content that the app may
want to explain, so the catalogue entry is degraded and arrives as the existing `warning` event. This amends
ADR-0046 on that point. The `error` policy raises the same code as a fatal error.

A 404 or 410 for a segment that expired while the playhead was still inside the published window stays with the
recovery ladder of ADR-0018. It reports the loss to the state machine through the same path once #127 wires it.

### Live to VOD

When `EXT-X-ENDLIST` appears or the MPD becomes static, the source publishes, in this order, the finite duration,
a seekable range from the first position that the final manifest still lists to the duration, and an absent
timeline. The state machine fires `durationchange` and `liveedgechange`, stops evaluating the live state and plays
to the end. A presentation that was never live keeps its seekable range of zero to the duration.

### Clock source

`live.clock_sync.source` chooses the clock that maps the wall clock to the DASH timeline:

| Value | Clock |
|---|---|
| `auto` (default) | The MPD's `UTCTiming` entries, then `dash.live.default_utc_timing_url`, then the device clock |
| `manifest` | The MPD's `UTCTiming` entries, then the device clock |
| `http_date` | The `Date` header of a HEAD request for the MPD, then the device clock |
| `device` | The device clock, with no request |

HLS needs no clock for its edge. `EXT-X-PROGRAM-DATE-TIME` checked against the `Date` header stays a diagnostic,
as ADR-0046 decided, and the setting does not change HLS playback.

### Public API

All of it is experimental and lives beside `GetStartDate()`.

| C++ `Player` | C ABI | JavaScript | Meaning |
|---|---|---|---|
| `bool SeekToLive()` | `lux_player_seek_to_live` | `seekToLive(): boolean` | Seeks to the live position. False when the presentation is not live |
| `bool is_at_live_edge() const` | `lux_player_is_at_live_edge` | `isAtLiveEdge: boolean` | The state above. False when not live |
| `std::optional<double> live_latency() const` | `lux_player_get_live_latency` | `liveLatency: number` | Seconds from the playhead to the edge |
| `std::optional<double> target_latency() const` | `lux_player_get_target_latency` | `targetLatency: number` | Seconds from the live position to the edge |
| `LiveEdgeChangeEvent` | the next free `LUX_EVENT_` number | `liveedgechange` | `is_at_live_edge()` changed |

- The two latencies are absent when the presentation is not live. The C ABI reports that through an `available`
  out-parameter, as `lux_player_get_start_date` does, and JavaScript returns `NaN`, as `duration` does.
- The names are those of ADR-0046. The `seekToLiveEdge()` and `atLiveEdge` of #218 are not added.
- `targetLatency` is read-only. The app changes it with `live.target_latency_ms`, which applies to the next load.
- A live presentation is recognised by an infinite `duration`, so there is no `isLive`.

The C++ `Player` carries the members first. The C ABI, the JavaScript and Swift bindings and the LIVE badge of the
shared UI project them without further design.

### Settings

All four are experimental integrator settings that apply to the next load, like the other `live.*` keys.

| Key | Default | Meaning |
|---|---|---|
| `live.dvr.enabled` | `true` | Off limits `seekable` to the region that counts as live |
| `live.seek_to_live_threshold_ms` | `5000` (0 to 60000) | Distance behind the live position, beyond one edge step, that still counts as live |
| `live.behind_window.recovery` | `seek_to_window_start` | Action when the playhead is behind the window |
| `live.clock_sync.source` | `auto` | Clock for the DASH timeline |

## Consequences

**Positive**
- `seekable`, the port timeline, the badge, the seek to live and the recovery all read one value, and DASH
  `seekable` follows the window.
- The join and the seek to live agree, and `live.target_latency_ms` and `ServiceDescription` now move both.
- `currentTime` of a live stream is right from `loadedmetadata`.
- The state machine stays free of clocks and protocols, so every rule above has a fake-clock unit test.
- #219 wires its controller to a value that already exists, and low-latency modes only change what the source
  publishes.

**Negative / costs**
- The reported latency is a sawtooth with the height of one segment until #219 smooths it.
- A DASH source runs one more timer while it is live.
- The catalogue classes a skip of content as degraded, which differs from the wording of ADR-0046.
- The fixed allowance of one edge step makes the badge lenient on streams with long segments.

**Follow-ups**
- Project the API into the C ABI, the JavaScript and Swift bindings and the UI badge.
- Wire the latency controller to the timeline (#219), with the smoothing above.
- Publish part edges and the part target in low-latency HLS (#222) and chunk availability in LL-DASH (#225).
- Report segments that expire inside the published window from the recovery ladder (#127).
- Run the acceptance checks against livesim2 with `tsbd_` and a local mediamtx stream.
- Extend an open DASH series from the same timer, so that a stream without `minimumUpdatePeriod` keeps growing.

## Pros and cons of the options

### Option 1 — Pull
- Good, because it adds no callback and no state.
- Bad, because the port timeline and a paused element learn nothing until somebody asks.
- Bad, because every caller would compute the window at a different instant.

### Option 2 — Push one timeline
- Good, because each step of the edge is delivered once, in order, on the control sequence.
- Good, because tests drive the state machine with plain values.
- Bad, because the DASH source needs a timer.

### Option 3 — Continuous edge
- Good, because the latency is smooth without help.
- Bad, because the edge is ahead of the media that can be fetched, so a seek to it fails or stalls.
- Bad, because the state machine would need a wall clock and the UTC offset.

## References

- [HLS draft §6.3.3 Playing the Media Playlist File](https://datatracker.ietf.org/doc/html/draft-pantos-hls-rfc8216bis-22#section-6.3.3)
- [DASH-IF IOP v5](https://dashif.org/guidelines/iop-v5/)
- [HTML: media elements (`seekable`, `duration`, `getStartDate()`)](https://html.spec.whatwg.org/multipage/media.html)
- [Live latency controller](../architecture/live-latency.md) and [live timeline](../architecture/live-timeline.md)
