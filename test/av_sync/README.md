# A/V synchronisation measurement

Run `av_sync_capture_runner` with a working directory containing its clip and
capture output. Paths must remain inside that directory after symlinks are
resolved; parent traversal and symlink output files are rejected.

`tools/av_sync/av_sync.py` analyses a capture produced by a real playback port or
by a deterministic test. The capture timestamps must use one monotonic clock.
`video_present_ms` is the instant a flash became visible, and
`audio_audible_ms` is the instant its matching beep became audible. Both are
wall-clock milliseconds from the same origin. `media_time_ms` is the marker's
media position and can reset after a seek. Events must be ordered by increasing
capture time. Drift uses the average of each event's video and audio capture
timestamps, so it measures wall-clock drift at any playback rate.

The capture JSON schema is version `1`. A real capture provides frame luminance
and audio level windows so the analyser can find rising flash and beep edges.
Each video frame carries its presentation time, normalised average luminance and
media position. Audio windows carry their captured sample position and
normalised level. The sample clock anchor maps audio sample positions to the
same wall-clock domain as the frame timestamps:

```json
{
  "schema": 1,
  "metadata": {
    "route": "wired output",
    "display": "display name and mode"
  },
  "calibration": {
    "offset_ms": 0.0,
    "uncertainty_ms": 0.5
  },
  "frames": [
    {
      "media_time_ms": 1000.0,
      "present_ms": 1024.0,
      "luma": 0.96,
      "phase": "steady_state"
    }
  ],
  "audio": {
    "sample_rate_hz": 48000,
    "first_sample_position": 0,
    "first_sample_capture_ms": 0.0,
    "windows": [
      {"sample_position": 48000, "capture_ms": 1000.0, "level": 0.42}
    ]
  }
}
```

Frame luminance and audio levels are in the range zero to one. Frames use the
`--flash-threshold` setting (default `0.8`); audio window levels use
`--beep-threshold` (default `0.1`). The audio capture reports a 1 kHz
band-limited RMS level per window rather than serialising every PCM sample. The
analyser finds rising threshold edges and pairs flashes and beeps by order. It
rejects a capture when their counts differ. Audio windows can carry measured
`capture_ms` timestamps on the same monotonic clock as the video. Supply a
timestamp for every window or omit them all. Older captures derive audio times
from the first sample timestamp and the sample rate. A detected frame may include the
phase field. Otherwise, when `metadata.startup_capture_ms` contains the first
presented frame's capture-clock timestamp, frames presented less than five
wall-clock seconds after it are startup; later frames are steady state. Without
it, the phase defaults to
steady state. An explicit frame phase takes precedence.

A producer that has already detected onsets can instead supply paired events,
as below. This form is used for injected-offset tests and lets a later port
write either form while keeping the same analyser and report:

```json
{
  "schema": 1,
  "metadata": {
    "route": "wired output",
    "display": "display name and mode"
  },
  "calibration": {
    "offset_ms": 0.0,
    "uncertainty_ms": 0.5
  },
  "events": [
    {
      "media_time_ms": 1000.0,
      "video_present_ms": 1024.0,
      "audio_audible_ms": 1000.0,
      "phase": "steady_state"
    }
  ]
}
```

`metadata` is optional and retained in the report. The calibration offset is
measured using a zero-offset reference through the same capture path and is
subtracted from every event. Its uncertainty is reported with the measurements.
Phases are `startup`, `after_seek`, `after_rate_change` and `steady_state`; an
omitted phase means steady state. Captures should omit the first five seconds
after the first frame, a completed seek or a rate change from steady state.

For an event, the signed offset is `video_present_ms - audio_audible_ms -
calibration.offset_ms`. A positive value means audio arrived first. The analyser
reports mean and median signed offset, the signed minimum and maximum, p95 and
maximum absolute offset, and a least-squares drift slope in milliseconds per
minute and parts per million for each phase and for the whole capture.
Transient phases also report the time from their first marker until all
remaining markers are within 20 ms. A phase is marked as drifting when its
absolute slope exceeds 50 ppm; pass `--drift-threshold-ppm` to set another
threshold. The default is a tooling threshold for detecting rate skew, not a
separate playback tolerance.

ADR-0024 defines the steady-state target as ±20 ms and a hard failure above
+40 ms or below −60 ms in any phase. `--enforce` returns failure when a
steady-state target or hard bound is exceeded. Bluetooth measurements should
be recorded but are not used as a gating route. A route value in
`metadata.route` containing `Bluetooth` marks the run exempt from failure while
keeping measured threshold results in the report. The report includes the target
and hard-bound results, the calibration uncertainty, route and display metadata,
and drift metrics. The `steady_state_missing` field identifies captures without
steady-state markers. Legacy `--enforce` alone can pass such a capture and
therefore cannot establish the steady-state target. Add
`--require-steady-state` to reject it, including on Bluetooth routes; this flag
rejects missing steady state even without `--enforce`. Use both flags to require
steady-state evidence and enforce the tolerance bounds. Add
`--expected-markers <count>` to require that many flash and beep pairs over the
capture. The report includes the time span between the first and last pairs.
The SVG plot draws the target and hard-bound lines.

Generate a ten-minute clip by default. The supported combinations are MP4 with
H.264/AAC, MPEG-TS with H.264/AAC, and WebM with VP9/Vorbis. The flash and beep
repeat at the same media instants, with video frame counters supplied by
FFmpeg's `testsrc` source. The frame rates are 23.976, 25, 29.97, 50 and 59.94
fps; audio rates are 44.1 and 48 kHz.

```sh
python3 tools/av_sync/generate_clip.py /tmp/av-sync.mp4 \
  --container mp4 --fps 23.976 --sample-rate 48000
python3 tools/av_sync/av_sync.py analyse test/av_sync/capture.json \
  --json /tmp/av-sync-report.json --plot /tmp/av-sync-report.svg --enforce
```

The regular CI workflow runs the analyser self-tests, generates and probes a
short clip for each container, then plays a short MP4 clip through the default
desktop port on Linux. The headless capture uses the offscreen GPU presenter for
frame luminance and a paced audio capture sink for sample windows. The analyser
runs with `--enforce`, and CI uploads its JSON and SVG report. The weekly/manual
workflow runs the same real playback capture for each Linux and macOS runner and
each MP4, MPEG-TS and WebM container, alongside the full clip-generation matrix.
The weekly capture adds `--require-steady-state`. A separate step plays the
600-second, 25 fps, 48 kHz variant through the same runner with `--timeout 900`.
It requires all 600 flash and beep pairs and enforces the same bounds across
the whole capture. The workflow uploads the long capture with the reports.
These measurements cover the offscreen GPU and paced audio sink. The hardware
acceptance criterion requires a calibrated built-in or wired output.
[ADR-0024](../../docs/adr/0024-media-clock-and-av-sync.md#sync-tolerance-and-measurement)

The CTest `av_sync_capture_integration` exercises the capture runner at 1.0x.
The same integration script accepts a final rate argument. CTest registers it
at 0.5x, 1.5x and 2.0x as `av_sync_capture_integration_rate_0.5`,
`av_sync_capture_integration_rate_1.5` and `av_sync_capture_integration_rate_2.0`. A rated run generates a clip whose
length is twelve seconds multiplied by the larger of one and the rate. It uses
a 100 ms beep so the marker survives time stretching at 2.0x. The clip generator
uses a 10 ms beep by default (`generate_clip.py --beep-ms`). The runner accepts
`--rate <rate>` (default 1.0) and `--timeout <seconds>` (an integer from 1 to 7200, default 30, the wall-clock
limit for the clip to reach its end) before the clip and capture paths and records the
rate and the capture-clock time of the first presented frame in metadata. The
explicit-rate integration checks require startup and steady-state markers and
enforce the measured tolerances. The default CTest retains the legacy
eight-second capture and `--enforce` behaviour. The checks skip with a
diagnostic when FFmpeg or an SDL GPU backend is unavailable.
The CI workflows pass `--require-gpu` so GPU availability is a hard requirement
there; their existing capture runs use the default rate.

The capture metadata records the cost of the offscreen presenter. It polls the
player's clock at 2 ms intervals and submits GPU work only when a new frame is
due. `presenter_iterations` counts the polls that slept.
`presenter_oversleep_p95_ms` and `presenter_oversleep_max_ms` measure how late
those polls woke. `presenter_frames` counts completed frame captures.
`presenter_cost_p95_ms` and `presenter_cost_max_ms` measure the time to prepare,
submit, read back, and measure a frame. Compare both timings with the clip's
frame interval when investigating missing flashes or late video.

Run strict real-playback checks explicitly:

```sh
TMPDIR="$PWD/build" python3 test/av_sync/capture_integration.py \
  "$PWD/build/debug/test/av_sync_capture_runner" "$PWD/tools/av_sync/av_sync.py" 0.5
TMPDIR="$PWD/build" python3 test/av_sync/capture_integration.py \
  "$PWD/build/debug/test/av_sync_capture_runner" "$PWD/tools/av_sync/av_sync.py" 2.0
```

For ten minutes of media, pass `--long` at either rate. The run requires an
offscreen GPU backend and uses the paced audio sink. The analyser requires all
600 flash and beep pairs and enforces the same startup and steady-state bounds
as the short rated checks. Budget about 20 minutes for 0.5x and five minutes
for 2.0x, plus clip generation.

```sh
cmake --build --preset debug --target av_sync_capture_runner
TMPDIR="$PWD/build" python3 test/av_sync/capture_integration.py --long \
  "$PWD/build/debug/test/av_sync_capture_runner" "$PWD/tools/av_sync/av_sync.py" 0.5
TMPDIR="$PWD/build" python3 test/av_sync/capture_integration.py --long \
  "$PWD/build/debug/test/av_sync_capture_runner" "$PWD/tools/av_sync/av_sync.py" 2.0
```

The `--container ts` variant of the same script plays an MPEG-TS clip whose
first video frame starts 21.333 ms after the audio. The opening frame is due
only once the clock passes that start, and the frame after it becomes due 40 ms
later, so the presenter has a 40 ms window to take the opening flash. The audio
sink reads its first windows in a burst while it fills the ring, so the
player's clock runs ahead of the capture clock by tens of milliseconds at that
moment. A presenter that followed the player's clock found the second frame
already due, dropped the opening flash and left 599 flashes against 600 beeps.
The presenter waits for the first audio window and times the opening frame
from that window's capture time. After presenting the opening frame, it follows
the player's clock when available. The runner also publishes
the player's media time after every task it runs, because startup decoding
posts tasks back to back. The variant fails when the first captured frame is
not the opening flash or when the analyser does not find every marker.

The reference player holds decoding until its audio ring and frame queue have
room, reports `kReady` when output is presentable and reports end of playback
only after the sinks have taken the last frame and audio. Umbra creates the
port with its rate at zero, because a paused port has no stretch ratio, and
raises it once playback is ready. The desktop port keeps the playback rate
given to the player until a non-zero rate replaces it, so converters created
during preroll stretch at the requested rate. Before that fix the first second
of a 0.5x capture played unstretched and the clock and audio then disagreed by
up to 90 ms for the rest of the run.

At 0.5x, 1.0x, 1.5x and 2.0x the strict check passes with steady-state offsets
inside the ADR-0024 bounds. At 0.5x the flashes and beeps keep the correct 2 s
spacing, because the desktop audio converter stretches the decoded audio as one
stream across buffers.

The capture presenter takes frames at the player's media time, which the runner
publishes from the main loop with `AvSyncCapture::SetPlayerMediaTime`. A port
without a published time falls back to a fixed-rate monotonic clock that starts
at the first frame. The short captures prove startup and steady-state alignment of twelve-second
clips at 0.5x, 1.0x, 1.5x and 2.0x. The conformance evidence tests
`half_speed` and `double_speed` play a whole clip at each rate and check the
presented frames, audio continuity and the clock rate; the
[conformance README](../conformance/README.md#ten-minute-playback-at-half-and-double-speed)
describes their ten-minute variants. A capture across buffering, pause, seek or
rate changes does not exist yet.
