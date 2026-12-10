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
pitch preservation is enabled. When it is disabled, linear resampling changes
both duration and pitch with the playback rate. Display resampling is applied
after the playback-rate conversion, so its pitch change remains independent of
the selected playback-rate mode. `PlayerConfig` supplies the playback pitch mode and the `playback.rate.min` and
`playback.rate.max` settings to the desktop converter; the public player’s live `preserves_pitch` setter updates
existing converters. Rates outside the configured audible range
remain accepted by the player and mute converted audio.

The stereo downmix runs in `StereoDownmix` after libswresample has converted the format and rate, in the input's own channel order. The default stereo downmix deliberately excludes LFE. When FFmpeg supplies
downmix metadata with a decoded frame, its centre, surround and LFE coefficients
override those defaults.
