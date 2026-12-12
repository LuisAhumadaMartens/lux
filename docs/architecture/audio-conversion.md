# Audio conversion

Conversion is split in two. The portable part lives in `penumbra/reference_player` and links no FFmpeg library:
`StereoDownmix` with `ResolveChannelPositions` (channel positions and the stereo downmix) and `AudioRateGain` (playback rate, pitch, gain ramps and
boundary smoothing). A test of the reference player target fails when it links or includes an FFmpeg library. The
desktop port converts decoded audio in penumbra/desktop/audio_converter.* and keeps FFmpeg's shared libswresample library
only for sample format and sample-rate conversion; it calls the portable parts for the rest. Umbra and installed public
headers do not depend on FFmpeg. Other ports may implement the same conversion contract with native converters.

## Portable converter

`PortableAudioConverter` is the whole path for a port that has no libswresample, such as the web port. Its input is
32-bit float, planar or interleaved, at the stream's rate, which is what `AudioData.copyTo` produces. Its output is
interleaved float at the same rate. It interleaves the planes, downmixes to stereo when the output has two channels and
the input more (unless the none policy is selected), then applies rate, pitch and gain as described below. An input whose
channel count differs from the output and that cannot be downmixed is an error. It keeps a timeline that begins at the
first buffer's presentation time and advances by the converted frames, and `Reset` clears the timeline, the gain ramp
and the boundary smoothing on a seek.

The portable converter still stretches each buffer on its own, so it keeps a seam at every buffer boundary at rates other than 1.0; moving it to the streaming stretcher is future work.

`PortableAudioConverterProvider` implements `ReferenceAudioConverterProvider` over one converter per track. A port
inherits it to let the reference player play audio; a port that does not implement the provider has its audio dropped.

## Desktop converter

The converter accepts signed 16-bit, signed 32-bit and float samples in planar
or interleaved form and produces interleaved float output. It retains channel
order from native masks or explicit channel-position descriptors, including
the Opus mapping-family-1 5.1 order. A missing layout uses FFmpeg's default
layout for the channel count. Downmix to stereo uses the
ITU-R BS.775 coefficients: centre and surround channels contribute at
approximately −3 dB, and the LFE channel is omitted. The none policy requires
the output channel count to match the input. The stereo policy always selects
two output channels.

Resampler presets select filter sizes of 16, 32 and 64 taps for low, medium and
high quality. Output timestamps begin at the input presentation time and
advance by the number of converted sample frames at the output rate. A caller
must keep a single converter for a continuous stream, drain its delayed samples
at end of stream and reset it on seek or flush.

Volume, mute and out-of-range playback-rate changes apply a linear sample-frame
gain ramp (`AudioRateGain`, shared with the portable converter). Playback-rate changes from 0.25 to 4.0 use WSOLA time stretching when
pitch preservation is enabled.

The desktop converter stretches the whole stream, not each decoded buffer.
`AudioRateGain::ProcessStream` hands the converted audio to a
`penumbra::TimeStretcher` (penumbra/reference_player/time_stretcher.*), which
keeps the input it has not yet consumed and the tail of the last window between
buffers. The output therefore does not depend on how the decoder chunked the
stream, and no seam appears at a buffer boundary, which at 0.5x would otherwise
drift the audio away from the clock because a 1024-frame decoder buffer is
nearly as long as the WSOLA window. Below 1.0x, the search narrows with the
playback rate when the first half of the outgoing overlap has at most one
sixteenth of the second half's energy. This limits how far the search can
advance a sound that follows quiet audio. At 0.5x, the narrower search spans
2.5 ms on either side in the source, equivalent to 5 ms at the output.
Sustained signals such as a 100 Hz tone keep the full search so the windows
can align in phase. The crossfade length stays fixed. The stretcher holds
back at most two windows plus its search range.
`AudioConverter::Drain` flushes that remainder, with the
resampler's delay, at end of stream, and a discontinuity in decoded timestamps
drains and resets the converter so the reference player's audio continuity
logic sees the gap or overlap between the two segments. When the rate returns to
1.0 the stretcher plays out what it holds before the converter passes samples
through.

Every `ConvertedAudio` block reports the span of media time it covers in
`presentation_time` and `content_duration`, whatever the rate, the display
resampling, or the pitch mode. At 1.0 the span is the block's own duration. A
stretched block starts where its first window starts in the source, which the
crossfade moves earlier than the first output sample, so a feature in the source
is located within ten milliseconds of its source time at every rate from 0.25 to
4.0. A span never reaches past the input the stretcher has received: a step waits
until the media time it would report has arrived, so a stream that changes rate
or ends always continues from the media time its last span reached. At end of
stream the stretcher keeps stepping over zero padding until the reported media
time reaches the end of the source, then ends the final span exactly there. A
fast stretch plays the held-back audio in those steps, so it lasts up to one
overlap (10 ms at 48 kHz, scaled by the rate) longer than the source duration
divided by the rate. A slow stretch lasts exactly that long. The reference player
stages the audio ring on this timeline, so the ring's media clock stays correct
at any rate. The [desktop A/V capture](../../test/av_sync/README.md) compares
flash and beep onsets in wall-clock time. At 0.5x the one-second spacing in
the source corresponds to two seconds of playback, and at 2.0x it corresponds
to half a second.

When the rate returns to 1.0, the stretcher hands over at the media time its last
span reached. It fades its pending window into the received waveform over one
millisecond and plays every received sample from there unstretched, with no
waveform search, so the block holds exactly as many frames as the media time it
reports, ends exactly where the next unstretched block starts, and drops no
sample received since the stretcher last consumed input. Audio the stretcher
skipped at a fast rate before it was received is not replayed.

Blocks without stretching start at the decoded presentation time of their input
buffer, less the resampler's delay, so the source timeline is preserved. The
converter keeps its own running timeline only while it stays within one
millisecond of the decoded one, which keeps blocks exactly adjacent in the
ordinary case and stops small gaps in decoded timestamps from accumulating.

`DesktopPort` discards its converters when it creates a player, so a new player
never inherits the resampler anchor or held-back audio of the previous one, even
when its tracks reuse the same identifiers.

A port that does not report a span (`content_duration` of zero)
gets the earlier behaviour: the span is the decoded buffer's own duration.

When pitch preservation is disabled, linear resampling changes
both duration and pitch with the playback rate. Display resampling is applied
after the playback-rate conversion, so its pitch change remains independent of
the selected playback-rate mode. `PlayerConfig` supplies the playback pitch mode and the `playback.rate.min` and
`playback.rate.max` settings to the desktop converter; the public player’s live `preserves_pitch` setter updates
existing converters. Rates outside the configured audible range
remain accepted by the player and mute converted audio.

The stereo downmix runs in `StereoDownmix` after libswresample has converted the format and rate, in the input's own channel order. The default stereo downmix deliberately excludes LFE. When FFmpeg supplies
downmix metadata with a decoded frame, its centre, surround and LFE coefficients
override those defaults.
