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
platform player's audio callback, vsync deadline source, decoder keyframe-skip
request and snapshot publication remain integration points for the full
reference-player path. Platform present timing is also needed before desktop
display resampling can be enabled, as ADR-0024 and ADR-0030 specify.
