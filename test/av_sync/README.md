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
      {"sample_position": 48000, "level": 0.42}
    ]
  }
}
```

Frame luminance and audio levels are in the range zero to one. Frames use the
`--flash-threshold` setting (default `0.8`); audio window levels use
`--beep-threshold` (default `0.1`). The desktop sink reads ten milliseconds
of PCM per callback and divides the samples into windows of about one
millisecond, one cycle of the test tone. Each window carries its starting
sample position, frame count and RMS level. Older captures omit the frame
count. Each loud window in those captures qualifies as a marker edge.
For windows with frame counts, the analyser sums the squared RMS levels of
consecutive windows above the beep threshold, weighted by the number of samples
in each window. It counts a pulse when its energy reaches that of ten
milliseconds at the threshold, and dates the onset to its first loud window.
This retains the energy sensitivity of a ten-millisecond measurement while
distinguishing short, weak crossings at the tail of a stretched tone from a
second beep. One quiet window separates two qualifying pulses. The analyser
pairs rising flashes and beeps by order and rejects a capture when their counts
differ. A detected frame may include the phase field. Otherwise, when
`metadata.startup_capture_ms` contains the first presented frame's capture-clock
timestamp, frames presented less than five wall-clock seconds after it are startup.
Later frames are steady state. Without it, the phase defaults to steady state. An explicit frame phase takes precedence.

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
steady-state evidence and enforce the tolerance bounds. The SVG plot draws the
target and hard-bound lines.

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
The weekly capture adds `--require-steady-state`, so a startup-only capture
fails rather than passing without evidence. It does not measure ten-minute
playback.

The CTest `av_sync_capture_integration` exercises the capture runner at 1.0x.
The same integration script accepts a final rate argument. CTest registers it
at 0.5x, 1.5x and 2.0x as `av_sync_capture_integration_rate_0.5`,
`av_sync_capture_integration_rate_1.5` and `av_sync_capture_integration_rate_2.0`.
The 0.5x run plays eight seconds of media in sixteen seconds. The 1.5x and
2.0x runs play eighteen and twenty-four seconds of media respectively in
twelve seconds. Each generated second starts with a flash and a 100 ms beep.
A longer beep survives the stretcher's window selection at 2.0x, where it
can skip the generator's default 10 ms beep.

The runner accepts `--rate <rate>` (default 1.0) before the clip and capture
paths and records the rate and the capture-clock time of the first presented
frame in metadata. Each explicit-rate check requires the requested rate, a
detected pair for each generated second, both startup and steady-state
observations, and the ADR-0024 bounds. The default CTest retains the eight-second
capture and `--enforce` behaviour. The checks skip with a diagnostic when
FFmpeg or an SDL GPU backend is unavailable.
The CI workflows pass `--require-gpu` so GPU availability is a hard requirement
there; their existing capture runs use the default rate.

Run strict real-playback checks explicitly:

```sh
TMPDIR="$PWD/build" python3 test/av_sync/capture_integration.py \
  "$PWD/build/debug/test/av_sync_capture_runner" "$PWD/tools/av_sync/av_sync.py" 0.5
TMPDIR="$PWD/build" python3 test/av_sync/capture_integration.py \
  "$PWD/build/debug/test/av_sync_capture_runner" "$PWD/tools/av_sync/av_sync.py" 2.0
```

The reference player holds decoding until its audio ring and frame queue have
room, reports `kReady` when output is presentable and reports end of playback
only after the sinks have taken the last frame and audio. Umbra creates the
port with its rate at zero, because a paused port has no stretch ratio, and
raises it once playback is ready. The desktop port keeps the playback rate
given to the player until a non-zero rate replaces it, so converters created
during preroll stretch at the requested rate. Before that fix the first second
of a 0.5x capture played unstretched and the clock and audio then disagreed by
up to 90 ms for the rest of the run.

The offscreen presenter checks for due frames at 1 ms intervals while idle.
It draws each new frame once and timestamps the presentation before readback.
It takes frames at the player's media time, which the runner
publishes from the main loop with `AvSyncCapture::SetPlayerMediaTime`. A port
without a published time falls back to a fixed-rate monotonic clock that starts
at the first frame. The short captures measure startup and steady-state
alignment. ADR-0024 specifies a ten-minute clip for the desktop acceptance run.
