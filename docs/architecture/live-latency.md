# Live latency controller

[ADR-0046](../adr/0046-hold-live-latency-with-one-controller-and-a-narrow-catch-up-rate-band.md) fixes one controller
for HLS, LL-HLS, DASH and LL-DASH. It holds the distance from the live edge by varying the playback rate inside a
narrow band and seeks to live when the distance is too large for rate alone. The implementation is in
`umbra/pipeline/live_latency_controller.*`. It reads no clock and calls no port, so tests drive it with simulated
time.

The playback state machine runs one controller per live load. [Live timeline](live-timeline.md) describes the wiring;
the harness that measures glass-to-glass latency and the cadence test belong to #219 and #369. The
[producer reference times](dash-live.md#producer-reference-times) of DASH `prft` boxes give a second, wall-clock
measurement of the same latency for the harness. The published edge is a step function, so the
machine smooths the latency as
[ADR-0060](../adr/0060-publish-one-live-timeline-from-the-source-and-decide-live-state-in-the-state-machine.md)
describes.

## What latency means

Latency is the distance from the playhead to the **latency origin** of the [live timeline](live-timeline.md#the-value).

| Stream | Origin | Latency |
|---|---|---|
| HLS and LL-HLS | The published edge | The end of the last listed segment or part minus the playhead |
| DASH without `availabilityTimeOffset` | The published edge | The end of the last complete segment minus the playhead |
| DASH with a positive or unbounded `availabilityTimeOffset` | The clock position | The synchronised wall clock minus the wall-clock time of the frame at the playhead |

The third row is the definition of DASH-IF and of #219. The edge of such a stream counts the offset, because it bounds
what may be requested, so it leads the clock and cannot measure latency. [ADR-0084](../adr/0084-measure-dash-latency-from-the-clock-when-segments-are-available-early.md) decides this, and
[live DASH](dash-live.md#the-edge-and-the-clock) describes what the source publishes. The target, the join, the seek to
live, `liveLatency` and the statistics all use the same origin.

## Inputs and decisions

The caller reports a `LiveLatencySample` on its own cadence: the current time, the latency (the latency origin minus
the playhead) and the forward buffer, all in milliseconds. `Update` returns a `LiveLatencyDecision`:

| Action | Meaning |
|---|---|
| `kHold` | Keep the current rate. |
| `kSetRate` | Apply `rate`. The controller never repeats a rate it has already emitted. |
| `kSeekToLive` | Seek so that the latency becomes `seek_latency_ms`, which is the current target, and play at normal speed. |

Every decision carries a reason that the caller can log or report in the statistics.

Pitch preservation is the port's job under [ADR-0024](../adr/0024-media-clock-and-av-sync.md). The controller only
chooses the rate. The reference player's time-stretcher tests hold a 1 kHz tone within 2 Hz at fixed rates across the default catch-up band (0.97 to 1.03) and within 3 Hz while the rate ramps up and back down in small steps.

The desktop conformance test `conformance.evidence.live_pitch` starts behind the target on a local live HLS
stream carrying a 440 Hz tone. It compares the media duration and sample count in the rendered audio evidence
to identify samples delivered at 1.03 times normal speed. At least two quarter-second windows of those samples
must stay within 5 Hz of the source tone in both channels of the SDL disk capture.

## Wiring

The state machine builds the configuration from the live timeline: the target, the latency band and the rate band are
those that `ResolveLiveLatencyConfig` resolved when the source published the timeline. A change of the band builds a
new controller. The remaining tolerances keep the defaults of `LiveLatencyConfig`.

- **Latency.** The sample is the latency origin minus the playhead, plus the time since the origin last moved, capped
  at one edge step. The sum removes the sawtooth of an origin that moves in steps. With a clock position the origin
  moves at every publication, so the elapsed time restarts each time, and the sum never passes the edge plus one edge
  step. A machine without a clock in its configuration, which the unit tests use, runs no controller. The player passes
  the default tick clock.
- **Cadence.** One sample per `timeupdate` tick, and only while the element is playing, not seeking or rebuffering,
  and has future data.
- **Rate.** The port receives the rate of the app multiplied by the catch-up rate. The controller is idle while the
  rate of the app is not 1, because the viewer chose a speed. A multiplier of 1 is restored whenever it goes idle.
- **Following.** The controller acts only while the viewer follows the live edge. See
  [live timeline](live-timeline.md#latency-control) for when that starts and stops.
- **Seek.** A decision to seek goes to the live position, as `SeekToLive()` does. The app sees `seeking` and `seeked`.
- **Rebuffer.** Each transition into rebuffering calls `OnRebuffer`, which grows the target as described below.
- **Port range.** A port declares the rates that it honours in `PortLimits::playback_rates`: a minimum, a maximum and
  a step. The machine narrows the band of the timeline to that range and never widens it. With a step, a catch-up rate
  other than 1 is a whole multiple of it. A port whose minimum and maximum are both 1 has no rate control, so only the
  seek rule applies. A declaration that is not finite or does not contain 1 counts as no rate control.
- **Port refusal.** A port that rejects a catch-up rate inside its declared range makes the machine fall back to
  normal speed for the rest of the load. The seek rule keeps working.

## Policy

The checks run in this order on every sample.

1. **Seek.** A latency over `live.max_latency_ms` seeks to the target. A cooldown (`seek_cooldown_ms`, 5 seconds)
   stops a seek storm when a seek does not bring the latency down, and the controller falls back to the maximum
   catch-up rate while it waits.
2. **No rate control.** When the port cannot change the rate, or catch-up is off, the controller holds normal
   speed and relies on the seek rule alone.
3. **Low buffer.** Below `low_buffer_ms` the controller plays at the minimum rate so that the buffer can refill, and it
   keeps doing so until the buffer reaches `low_buffer_resume_ms`. This is hysteresis, so a buffer that hovers near the
   threshold does not make the rate flap.
4. **Too close to the edge.** A latency below `live.min_latency_ms` plays at the minimum rate.
5. **Proportional catch-up with hysteresis.** The error is the latency minus the target. Correction starts when the
   error exceeds `enter_tolerance_ms` and stops when it falls below `exit_tolerance_ms`. While correcting, the rate is
   `1 + rate_per_second_of_error × error` in seconds, clamped to the band and quantised to the port's rate step. A
   band narrower than the step collapses to normal speed.

The target grows by `rebuffer_growth_ms` after each rebuffer, up to `live.max_latency_ms`, as ADR-0046 requires. It
does not shrink again within the same load. The ADR adds a PI controller only if the ABR simulator (#122) shows a
steady-state error, and the simulation tests here show none.

## Configuration

`ResolveLiveLatencyConfig` builds a `LiveLatencyConfig` from a settings snapshot and the signals of the manifest.
The precedence for each of the target, minimum and maximum latency is:

1. A value that differs from the schema default. This covers the app, the user and a per-source override. A value
   explicitly set to the default is indistinguishable from an unset one, so the manifest still wins in that case.
2. The manifest. `ReadLiveManifestSignals` takes the HLS `PART-HOLD-BACK` (only in low-latency mode), then
   `HOLD-BACK`, then the DASH `suggestedPresentationDelay`.
3. Three target durations, when the manifest gives only the segment duration.
4. The schema default.

A target taken from the manifest or from the schema is clamped into a minimum or maximum that was configured. A
minimum or maximum that was not configured widens around the target, so a manifest `HOLD-BACK` of 30 seconds does not
fail against the provisional 10 second maximum. A configured minimum, target and maximum that are out of order are
rejected with an invalid-argument status, as the settings descriptions promise.

The rate band comes from `live.catchup.min_rate_percent` and `live.catchup.max_rate_percent`. The manifest may narrow
the band but never widen it, and normal speed always stays inside it.

### DASH `ServiceDescription`

`ParseDashMpd` reads the first `ServiceDescription` of a dynamic MPD that applies to every client or carries the scope
`urn:dvb:dash:lowlatency:scope:2019`, and stores it in `LiveInfo::service_description`. `Latency` supplies the target,
minimum and maximum in milliseconds, and `referenceId`. `PlaybackRate` supplies the minimum and maximum rate. These are
hints, so the parser never rejects an MPD for them. It drops a `Latency` element whose values are not in the order
minimum ≤ target ≤ maximum, a `PlaybackRate` element whose minimum exceeds its maximum, and any value that is negative,
not a number, longer than 24 hours (latency) or outside 0.25 to 4 (rate), and logs a warning.

`ReadLiveManifestSignals` ranks the `ServiceDescription` target over `PART-HOLD-BACK`, `HOLD-BACK` and
`suggestedPresentationDelay`, and passes its bounds on as the manifest minimum and maximum latency and the manifest rate band. The setting
`dash.ll.use_service_description` (default on) turns this off. The configuration precedence stays as described earlier, so an
app setting that differs from the schema default still wins, and the manifest may only narrow the catch-up rate band.
`dash.ll.enabled` set to false removes the `ServiceDescription` before parsing, so the target then comes from
`suggestedPresentationDelay`.

### DASH `Resync`

The parser also keeps the `Resync` elements of a Representation, or of its Adaptation Set when the Representation has
none, as `DashTrackExtension::resyncs`: the SAP type (0 to 6), the interval `dT` converted with the `timescale` of the
`SegmentTemplate` or `SegmentBase` and the `marker` flag. The adaptive source uses them to start decoding at the
closest resync point before the start or seek position, as [live DASH](dash-live.md#resync-points) describes, unless
`dash.ll.resync.enabled` is false. The resync on large drift is not implemented yet and needs the live timeline of #218.

## Statistics

While live content plays, the state machine reports the smoothed distance to the latency origin on every time-update
tick as `StatisticsSnapshot::live_latency_ms`. It reports the effective target and the bounds of the latency band, as resolved
for the timeline, whenever they change and clears them on a new load. They appear in the unstable debug statistics as
`live_target_latency_ms`, `live_min_latency_ms` and `live_max_latency_ms`, so a `ServiceDescription` or an app setting
can be checked against what the controller actually uses.

## Tests

The live acceptance workflow measures per-frame latency for desktop HLS, LL-HLS, LL-DASH, UDP, RTP, RTMP, SRT and
RTSP over loopback. Run the HLS, LL-DASH, UDP and RTP measurements locally after building `lux-cli`.

```sh
python3 tools/live_acceptance/live_frame_latency.py \
  build/debug/antumbra/apps/lux-cli/lux-cli /tmp/lux-live-frame-latency
python3 tools/live_acceptance/live_frame_latency.py \
  build/debug/antumbra/apps/lux-cli/lux-cli /tmp/lux-udp-frame-latency --protocol udp
python3 tools/live_acceptance/live_frame_latency.py \
  build/debug/antumbra/apps/lux-cli/lux-cli /tmp/lux-rtp-frame-latency --protocol rtp
python3 tools/live_acceptance/live_frame_latency.py \
  build/debug/antumbra/apps/lux-cli/lux-cli /tmp/lux-ll-dash-frame-latency --protocol ll-dash
```

The RTMP case runs on the hosted Linux runner with the pinned MediaMTX instance. FFmpeg publishes H.264 and
AAC to its dedicated `live/frame-latency` path. The harness waits for the encoder to report output before opening
that path in Lux and requires audio and video playback to continue without a stall after startup. The SRT and RTSP
cases publish the same stream to that path and play it back from MediaMTX over the protocol under test, with the same
checks. FFmpeg reports its first frame before MediaMTX has the stream, so these two cases open Lux only after MediaMTX
describes the path over RTSP. MediaMTX offers RTSP only over TCP, so Lux's automatic transport selection falls back from UDP after the server
refuses it.

The UDP and RTP cases need no media server. FFmpeg sends an MPEG transport stream straight to the port Lux listens on,
as bare datagrams for UDP and in RTP packets for RTP.

The LL-HLS case also runs only on the hosted runner. FFmpeg publishes over RTMP to a second MediaMTX instance, which
packages segments of at least 1 s with 200 ms parts and serves them over TLS, so that the transport can use HTTP/2.
Lux plays with `live.low_latency.enabled` on and the rate band at 100%. The case fails if the reported target latency
exceeds four seconds, two of the two-second segments the encoder produces, or if playback waits after it starts. This
keeps a silent fall back to regular latency from passing as a low-latency measurement.

The LL-DASH case needs no media server. FFmpeg writes two-second segments in 200 ms CMAF chunks, and the harness
serves them over HTTP/1.1, sending each unfinished segment with chunked transfer encoding as FFmpeg writes it. The
harness also serves the `UTCTiming` clock. Lux plays with `live.low_latency.enabled` on and the rate band at 100%. The
case applies the LL-HLS limits on the target latency and on stalls, and it also fails unless at least five video segments
were requested before FFmpeg had finished them, so whole-segment loading cannot pass as low latency. The requests are
kept in `origin.jsonl`.

The producer draws a frame ID in the existing complementary luma grid and records the host monotonic time
immediately before sending the frame to FFmpeg. FFmpeg publishes a sliding HLS transport-stream playlist,
a continuous MPEG transport stream over UDP or RTP, or an FLV stream over RTMP. Lux reads the stamp from the frame
taken by the headless video sink. The harness joins the two logs by frame ID and subtracts the source time
from the sink observation time.
The measurement includes encoding, transport, decoding, and queuing. HLS transport includes the time to publish
and fetch segments. The workflow keeps both logs and `latency.json` with the measured
frame ages and their median and maximum in separate directories for each protocol.

The check requires at least 240 measured frames, intact evidence, increasing frame IDs and timestamps, and
ages between zero and 20 seconds. That range detects clock and correlation errors. The HLS origin keeps up to
seven two-second segments, and its measurement uses a 100% rate band. The UDP observation runs for 24 seconds to allow
for stream probing, buffering, and playback recovery. All the measurements use a shared host clock and end
at the software sink. Catch-up tolerance and physical display timing use separate experiments.

### Convergence from off target

`live_convergence.py` checks the controller against the frame stamps instead of the latency that Lux reports. It starts
desktop playback behind the target, or too close to the edge, plays with the default rate band for two minutes (HLS)
or two and a half (LL-DASH), and needs no media server.

```sh
python3 tools/live_acceptance/live_convergence.py \
  build/debug/antumbra/apps/lux-cli/lux-cli /tmp/lux-live-convergence
```

| Scenario | Origin | Target | Start | Set by |
|----------|--------|--------|-------|--------|
| `hls-behind` | HLS | 4 s | 5 s | `hls.live.start_offset_ms` |
| `hls-ahead` | HLS | 5 s | 3 s | `hls.live.start_offset_ms` |
| `ll-dash-behind` | LL-DASH | 3 s | 5.3 s behind the edge | `dash.live.start_delay_ms` |
| `ll-dash-ahead` | LL-DASH | 4 s | 3.3 s behind the edge | `dash.live.start_delay_ms` |

The LL-DASH target is measured from the clock and its start from the edge, which leads the clock by up to the 1.8 s
`availabilityTimeOffset` of the origin and trails it by up to 0.2 s. The join latency is therefore 3.5 to 5.5 s in
`ll-dash-behind` and 1.5 to 3.5 s in `ll-dash-ahead`, at least half a second off the target wherever the edge is when
playback joins.

A scenario passes when all of these hold:

- playback never waits or seeks after it starts, and the target does not grow;
- every clock rate stays between 97% and 103%, and every correction goes towards the target;
- playback returns to normal speed and stays there for at least 10 s before the end;
- the median frame latency moves at least 300 ms towards the target from its value in the first second of playback;
- the median frame latency of the last two 5 s windows differs by at most 100 ms;
- in the LL-DASH scenarios, the median frame latency of the last 5 s is within 500 ms of the target.

Pass `--scenario` to run one of them. Each writes the two medians and the time to the last correction to
`convergence.json` in the directory that holds its frame stamps and evidence log.

In HLS the frame latency is not the distance that the controller holds at the target, because the edge of a playlist
trails the encoder by the time to encode and publish a segment. The HLS scenarios therefore check movement and
stability, not the absolute value. In LL-DASH the controller holds the wall-clock latency, as
[what latency means](#what-latency-means) describes, so the frame latency must settle at the target. The 500 ms
tolerance covers the 300 ms inside which the controller does not correct, the encoder and the software sink.

`LiveCatchUpTest` in `test/umbra/pipeline/playback_state_machine_test.cc` covers the wiring. The controller tests live in
`test/umbra/pipeline/live_latency_controller_test.cc`.

`test/umbra/pipeline/live_latency_controller_test.cc` covers each rule in this note, the precedence of the configuration and
four closed-loop simulations. The simulations model a stream whose latency changes by `(1 − rate)` per second and check
convergence from behind the target and from too close to the edge, one seek when the start is far beyond the maximum,
few rate changes and convergence to a target that a rebuffer has grown.
