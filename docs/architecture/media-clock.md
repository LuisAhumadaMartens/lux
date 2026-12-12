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
The clock interpolates between updates and bounds its correction speed.
It compares its position with the audio timeline 40 ms earlier and
60 ms later. These bounds use wall time, including when the interval crosses
a change in the audible rate. If audio leads by more than 40 ms the clock
advances to the audible position. If audio lags by more than 60 ms the clock
holds its position until audio catches up. A change in latency or offset can
be spread over an explicit interval.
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
the monotonic clock drives media time. `UpdateAudio` returns `true` only when the update takes the
resynchronisation branch: the clock is running at an audible rate, no latency slew is under way, and the audio and the clock differ by more than the resynchronisation
threshold. A difference inside a latency slew, and a continued hold for audio that is still behind, return `false`.
The player records such a jump as [playback evidence](playback-evidence.md).

- **Start and underrun.** The clock runs only while the presentation controller reports `kPresenting`. While the
  sink reads and finds no audio, the player holds the clock at once and the controller reports `kStarved` on the
  next update. After the preroll completes, the clock resumes when the next read returns audio, so the clock stays
  at the start position, or after a seek, until the first real sample reaches the sink. A sink that has never called
  `Read` does not hold the clock.
- **Latency changes.** A change of more than one millisecond in the reported
  output latency starts a 300 ms slew instead of a jump.
- **Pause.** The ring starts paused and is paused whenever the clock is held: before the preroll completes, while
  paused and while starved. It fades out over five milliseconds and stops consuming, so buffered audio resumes where
  it stopped. Resuming fades in, which includes the start of playback.
- **End of stream.** Once a sink is reading, the end of an audio track is
  reported when the ring has drained. After the audio ends the monotonic clock
  carries video to its end.
- **Backpressure.** See [output backpressure](#output-backpressure-and-readiness).
- **Flush.** A seek or flush clears the ring and ignores records taken before
  it. A read that races a flush is discarded.

The converter's own delay is not part of this wiring yet.

## Output backpressure and readiness

The reference player follows [presentation flow](presentation-flow.md#reference-player-rules). It owns one
`PresentationController` and ends every decoder event, rate change, seek, flush and output poll with one update on
the control sequence. Umbra's writes go straight to the decoder chain, and a decoder's `NeedsData` reaches Umbra only
for a track in the controller's `grantable` set, so the amount of decoded output bounds the amount of input.

- **Levels.** Each update measures every audio and video track against the media clock. `buffered` is the end of the
  last decoded output minus the clock, never below zero. `units` is the number of video frames in the staging list
  and the frame queue. `input_ended` is set when Umbra wrote the track's end of stream, `drained` when the decoder
  chain reported it, and `underrun` is the audio ring's starved flag.
- **Limits.** Audio holds one second, video eight frames or one second, whichever comes first. A paused player with
  `allow_preroll` therefore stops granting after about one second of audio and eight frames of video plus one
  grant, and drops nothing.
- **Staging.** A decoded frame or converted audio block that does not fit the frame queue (sixteen frames) or the
  ring (six seconds) waits in a per-track staging list on the control sequence and moves when the sink has made room.
  Nothing ahead of the clock is dropped.
- **Seek position.** After a seek or flush, video frames before the position are discarded on arrival and do not
  count towards a level. Audio before the position is trimmed by the continuity plan.
- **Expiry.** A frame that the clock has passed without a sink pull, by the lateness threshold of
  `playback.sync.frame_drop_lateness_percent` of its duration, is removed by the output poll and counted as dropped.
  A frame without a duration is judged against 100 ms. A sink that never pulls therefore cannot stop playback or the
  end of stream.
- **Polling.** The player polls every ten milliseconds while the clock runs or output waits in a staging list. A
  paused player with nothing staged does not poll.
- **Clock and ring.** The clock is held and the audio ring paused in every phase but presenting. A seek returns the
  player to prerolling with the clock at the seek position.

End of stream follows the levels. A track ends when its input has ended, its decoder has drained and the clock has
passed the end of its last output. The track-less end follows the last track, so a paused player that holds the tail
never ends, and every sample delivered is presented at the media clock's pace before `ended` can become true.

The controller reports `kReady` once the preroll of every stream is held (a video frame and 200 ms of audio), `kReady`
and `kPresenting` when a positive rate was already set, and `kStarved` when the clock master has no output left.
Umbra's ready state stays at `HAVE_METADATA` until the first `kReady` of a generation arrives.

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
- **Aligned start.** After `Seek`, discard every buffer that ends at or before
  the target, even if it starts more than two seconds early. Trim the buffer
  that crosses the target to the nearest sample. If the first output starts
  late, fill the gap with silence within the limits above. Jitter tolerance
  resumes once a buffer contributes audio. A `Flush` and the first load have
  no expected time because a stream may start at an arbitrary timestamp.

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
and latency slew. The clock subtracts the sink latency and the offset from the
age of the audio observation. It multiplies that wall-time difference by the
playback rate and the resample ratio before adding it to the observed media
position. At 2× speed, a 120 ms output delay is 240 ms of media time. The clock
uses the same conversion as it slews between latencies. A positive offset delays
audio against video.

The rate of that conversion is the rate of the audio that is queued, not the
current playback rate. `SetPlaybackRate` changes the converter at once, but the
ring and the sink's device queue keep the frames they already hold at the old
rate for the length of the output delay. Each read record therefore carries the
media rate of the first frame it took, taken from the ring segment (media
microseconds per frame times the sample rate). `MediaClock::UpdateAudio` takes
that rate as a third argument and keeps two linear segments of the audio
timeline: the latest observation, and the last observation at the previous rate
with the time at which the new rate was first read. The audible position is the
timeline at the wall time of the sample being heard, which is the clock time
minus the output delay and offset. A read inside the delay window before the rate
change is placed on the old segment, so the position does not jump when the
rate changes. The clock's own interpolation switches from the old rate to the new
one at the same moment, one output delay after the first read at the new rate.
Until a record reports a rate, or when the caller passes none, the clock falls
back to the playback rate and the resample ratio. A second rate change inside one
output delay discards the older segment; the next record corrects the difference.

The frame queue gives the threshold to its `VideoFrameSelector`. The reference
player refuses to start with a threshold outside 0 to 1000 percent or an offset
beyond 10 seconds in either direction.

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
