# Media clock components

ADR-0024 assigns shared clock and frame-selection policy to the Penumbra
reference player. The reusable timing components live in
`penumbra/reference_player/` and take monotonic time as an explicit argument,
so unit tests can drive them without sleeps or a platform clock.

## Media clock

`MediaClock` anchors media time to monotonic time, playback rate and resample
ratio. It freezes while paused and clamps reads to a monotonic value between
resets. In monotonic fallback, adding an elapsed-time increment to the anchor
saturates at the finite media-time bounds. Clock advancement, audio
interpolation and re-anchoring retain the full unsigned range of elapsed
monotonic intervals across signed timestamp boundaries. Latency and offset
compensation retains its full integer range through slew interpolation and
position calculations. Slew interpolation truncates the change from the
starting compensation towards zero. Audible and corrected clock positions
saturate at the finite media-time bounds after applying the compensation and
elapsed-time increment.
Audio updates carry the media
position of the most recently rendered sample, its observation time, output
latency and the configured audio offset.
The clock interpolates between updates and bounds its correction speed. A
large forward difference re-anchors immediately; a backward difference holds
the clock until audio catches up. A latency or offset change can be slewed over
an explicit interval.
The clock applies that transition to its anchor as well as to the raw audio
position, including across audio updates. Retargeting a transition starts
from the compensation already reached; hard resynchronisation remains
available after the transition ends. Slew progress uses elapsed monotonic time
and its duration, even when the end would exceed the timestamp range or a
later observation crosses the signed timestamp boundary. An audio observation
older than the current audio anchor or reset is ignored, so delayed reports
cannot undo newer timing or a seek.

The state is published through atomic fields and a sequence counter so readers
do not take a mutex. Mutations belong to the player's control sequence. A seek
uses `Reset` and is the only operation that permits media time to move
backwards.
The reference player retains its running or paused clock state across seeks and
flushes; a running clock resumes at the existing playback rate.

## Audio-master wiring in the reference player

The reference player feeds the media clock from the audio its sink actually
consumes. Decoded audio is converted and pushed into a per-track `AudioRing`
together with its source media time and the media time that one output frame
covers, so time stretching and resampling keep their mapping. The sink's
real-time `Read` call maps the first frame it takes to a media time, then
publishes that time, the frame count and the monotonic time of the call through
a sequence-protected record. The call takes no lock and posts no task.

`GetSnapshot` and the output poll read the latest record and pass it to
`MediaClock::UpdateAudio` together with the sink's reported output latency, so
`currentTime` follows the sound being heard rather than the system clock. The
clock is audio-driven only while playback is active and the rate lies inside
the audible range (`minimum_audible_rate` to `maximum_audible_rate`); outside it
the monotonic clock drives media time.

- **Start and underrun.** While the sink reads and finds no audio, the player
  holds the clock. It resumes when the next read returns audio, so the clock
  stays at the start position, or after a seek, until the first real sample
  reaches the sink. A sink that has never called `Read` does not hold the clock.
- **Latency changes.** A change of more than one millisecond in the reported
  output latency starts a 300 ms slew instead of a jump.
- **Pause.** Pausing fades the ring out over five milliseconds and stops
  consuming it, so buffered audio resumes where it stopped. Resuming fades in.
- **End of stream.** Once a sink is reading, the end of an audio track is
  reported when the ring has drained. After the audio ends the monotonic clock
  carries video to its end.
- **Backpressure.** See [output backpressure](#output-backpressure-and-readiness).
- **Flush.** A seek or flush clears the ring and ignores records taken before
  it. A read that races a flush is discarded.

The ring drops audio that does not fit and counts it.
[Presentation flow](presentation-flow.md#reference-player-rules) replaces this backpressure and the drop with
watermarks and a staging list once the reference player adopts `PresentationController`. The converter's own delay
is not part of this wiring yet.

## Output backpressure and readiness

Umbra writes ahead of the clock, so the reference player separates the samples
it accepts from the samples it decodes. A write is appended to a per-track
input backlog, and the player grants the next write while the backlog holds
fewer than 8,192 samples and 128 MiB. The decoder chain receives samples from
that backlog only while the track's output has room:

- **Audio.** A sink that has called `Read` and holds more than one second of
  decoded audio holds decoding. The decoder resumes when the sink has drained below one
  second, so a clip longer than the six-second ring loses no audio during
  preroll or while paused.
- **Video.** The frame queue holds sixteen frames and the player stops decoding
  at eight queued frames. A sink that takes a frame frees room for the next
  decode.
- **Stalled sinks.** A sink that has not called `Read` or `TakeDueFrame` for
  fifty ten-millisecond polls no longer holds decoding or end of stream, so a
  headless port without a presenter still finishes. A sink that has never
  called reports end of stream at once, and holds decoding only for a video
  track, until the fifty polls pass.
- **Polling.** While playback is active and decoding is held, the player polls
  every ten milliseconds. While paused it resumes when playback starts, or at a
  seek, which discards the backlog.

End of stream follows the same order. The track's end is queued behind its
backlog, the decoder drains, and a reading sink then has to empty the ring or
the frame queue before the track reports its end. The aggregate end of stream
follows the last track. Every sample delivered is therefore decoded and
presented at the media clock's pace before `ended` can become true.

The player emits `kReady` when it is not presenting and every track holds
presentable output: a decoded frame for video, buffered audio for audio, or a
delivered end of stream. It emits `kReady` once per generation, so a load and
each seek or flush that leaves the player paused ends with one. Umbra's ready
state stays at `HAVE_METADATA` until that event arrives.

## Audio continuity and aligned start

`AudioContinuity` compares the media time of each decoded audio buffer with the
end of the previous one, using the buffer's duration in media time, so a
converter that stretches audio does not create false gaps. The reference player
applies its plan before pushing to the ring:

- **Gap.** A buffer that starts more than ten milliseconds after the expected
  time is preceded by silence for the missing interval, so the ring keeps one
  continuous media timeline and the clock does not jump when the gap is played.
  The silence carries the expected media time and never exceeds the ring
  capacity.
- **Overlap.** A buffer that starts more than ten milliseconds before the
  expected time loses the overlapping leading frames. A buffer that lies
  entirely before the expected time is discarded.
- **Discontinuity.** A difference of more than two seconds in either direction
  is not repaired. The buffer is pushed as it arrives and the clock
  resynchronises, as it does for any large audio jump.
- **Aligned start.** After `Seek` the expected time is the seek position, so
  audio decoded before the target is trimmed and audio that starts later is
  padded with silence up to the position. A `Flush` and the first load have no
  expected time and take the first buffer as it comes, because a stream may
  start at an arbitrary timestamp.

Differences below ten milliseconds are ignored and absorbed by the clock's own
correction.

## Synchronisation settings

`PlayerConfig::sync` carries the resolved `playback.sync.audio_offset_ms` and
`playback.sync.frame_drop_lateness_percent`. Umbra reads both when it loads a
source and the port applies them for the life of that player, so a change
applies from the next load. The defaults, an offset of zero and a threshold of
100 percent, reproduce the behaviour before the field existed, so the port
contract version is unchanged. Updating them during playback needs a new
`Player` method and a contract bump, which is follow-up work.

The reference player passes the offset to `MediaClock` with every audio update
and with every latency slew, so the audible position is the consumed position
minus the sink latency minus the offset. A positive offset delays audio against
video. The frame queue gives the threshold to its `VideoFrameSelector`. The
reference player refuses to start with a threshold outside 0 to 1000 percent or
an offset beyond 10 seconds in either direction.

## Verification

The reference-player tests run on a fake clock and a fake sink. They cover
audio-only and video-only timing, offsets in both directions, a decoder that
delivers frames late while the sink keeps receiving whole reads, and a seeded
property test that `currentTime` never decreases across latency changes, pauses,
resumes and underruns, and silence insertion, trimming and aligned start after
seeks. The ten-minute MP4, TS and WebM matrix on macOS and Linux
remains the job of the weekly sync harness.

## Cadence and frame selection

`VideoCadenceEstimator` searches repeating patterns of up to five refreshes per
frame. It prefers the lowest average drift, compacts repeating patterns, and
requires a candidate to remain unchanged for two seconds before switching.
This keeps boundary jitter from changing the pattern on every refresh.

`VideoFrameSelector` picks the newest due frame that is no more than the
configured percentage of one frame interval late. Older frames beyond that
threshold are counted as drops. The default threshold is 100 percent, matching
`playback.sync.frame_drop_lateness_percent` in the settings schema. The caller
removes the dropped prefix from its frame queue and keeps audio consumption
independent of video selection. A late prefix is removed even when the next
frame is still early, so it is counted only once and does not occupy queue
capacity. Late frames beyond the consumed prefix are counted when removed.
The bounded reference-player queue also counts decoded frames rejected when
it is full. This accounts for frames that were never presented, but does not
provide backpressure: early frames can still be lost when decoding outruns
presentation.

These components provide the clock, cadence and late-frame policy. The
vsync deadline source and the decoder keyframe-skip request remain integration
points for the full reference-player path. Platform present timing is also needed before desktop
display resampling can be enabled, as ADR-0024 and ADR-0030 specify.
