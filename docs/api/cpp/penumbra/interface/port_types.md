\file penumbra/interface/port_types.h
Value types of the port contract: player configuration, capability queries, limits and playback reports.

Caption accessibility settings are optional snapshots. An unset field means the port has no active preference for
that field, so Umbra can retain author styling.

The abstract interfaces that exchange these values are internal and not installed; the
[port contract](https://github.com/LuisAhumadaMartens/Lux/blob/main/docs/architecture/port-contract.md)
documents each call, its thread and its errors.

\typedef penumbra::SeekTicket
Generation number of a player, carried by writes, events and callbacks.

The first ticket is nonzero and every Seek or Flush carries a strictly larger one. Older tickets are discarded
without effect and future ones are rejected. The ticket never wraps: at exhaustion the player is stopped and
recreated.

\enum penumbra::OutputMode
How a port presents a video stream.

\var penumbra::OutputMode::kTexture
The port returns decoded frames to Umbra for composition.

\var penumbra::OutputMode::kPunchOut
The port presents the video itself in a platform layer that Umbra positions with OutputBounds.

\struct penumbra::OutputModes
Set of output modes.

\var bool penumbra::OutputModes::texture
Whether the set holds OutputMode::kTexture.

\var bool penumbra::OutputModes::punch_out
Whether the set holds OutputMode::kPunchOut.

\fn constexpr bool penumbra::OutputModes::Contains(OutputMode value) const
Whether the set holds an output mode.
\param value Output mode to look for.
\return True when the set holds it.

\fn constexpr bool penumbra::OutputModes::operator==(const OutputModes&, const OutputModes&)
Compares both modes.

\enum penumbra::InputMode
How Umbra feeds a player, chosen for the whole player.

\var penumbra::InputMode::kSamples
Demuxed access units, as EncodedSample values.

\var penumbra::InputMode::kFragments
Original fMP4 or CMAF fragments, as MediaFragment values, when every stream supports it and no transform is
needed.

\enum penumbra::PlayerState
State reported by a player event.

\var penumbra::PlayerState::kReady
Every stream holds its preroll of decoded output, or has drained, and the clock is held. Reported when prerolling
completes and when the rate returns to zero while presenting.

\var penumbra::PlayerState::kPresenting
The clock advances. It only follows kReady.

\var penumbra::PlayerState::kEndOfStream
Output has drained after end of stream: for one stream when the event names a track, otherwise for every stream.

\var penumbra::PlayerState::kStarved
The player held the clock because the clock master ran out of decoded output before its input ended. The player
prerolls again and reports kReady when it has recovered.

\enum penumbra::RecoveryHint
Recovery that a port suggests with a runtime error.

\var penumbra::RecoveryHint::kTransient
The failure is temporary, and the operation can be retried on the same player.

\var penumbra::RecoveryHint::kRecreate
The player must be stopped and created again.

\var penumbra::RecoveryHint::kFatal
The player cannot recover.

\enum penumbra::PortErrorCategory
Area of a port runtime error.

\var penumbra::PortErrorCategory::kDecode
Decoding failed.

\var penumbra::PortErrorCategory::kOutput
Presenting the output failed.

\var penumbra::PortErrorCategory::kCapability
A capability of the platform changed; usually reported with RecoveryHint::kRecreate.

\var penumbra::PortErrorCategory::kPlatform
Another platform failure.

\var penumbra::PortErrorCategory::kNetwork
The port could not reach or read the media. Reported by a URL player, whose platform fetches the media itself.

\var penumbra::PortErrorCategory::kSource
The media or its playlist cannot be used. Reported by a URL player, whose platform parses the media itself.

\enum penumbra::MemoryPressure
Severity of a memory-pressure signal from the platform.

\enum penumbra::CaptionFontFamily
Platform-independent caption font family choices exposed by accessibility preferences.

\var penumbra::CaptionFontFamily::kDefault
The platform's default caption font.

\var penumbra::CaptionFontFamily::kMonospaceSerif
A monospaced serif font.

\var penumbra::CaptionFontFamily::kProportionalSerif
A proportional serif font.

\var penumbra::CaptionFontFamily::kMonospaceSans
A monospaced sans-serif font.

\var penumbra::CaptionFontFamily::kProportionalSans
A proportional sans-serif font.

\var penumbra::CaptionFontFamily::kCasual
A casual display font.

\var penumbra::CaptionFontFamily::kCursive
A cursive font.

\var penumbra::CaptionFontFamily::kSmallCaps
A small-capitals font.

\enum penumbra::CaptionEdgeStyle
Caption text edge effects exposed by accessibility preferences.

\var penumbra::CaptionEdgeStyle::kNone
No text edge effect.

\var penumbra::CaptionEdgeStyle::kRaised
A raised text edge.

\var penumbra::CaptionEdgeStyle::kDepressed
A depressed text edge.

\var penumbra::CaptionEdgeStyle::kUniform
A uniform text outline.

\var penumbra::CaptionEdgeStyle::kDropShadow
A drop shadow.

\struct penumbra::CaptionColor
An RGB caption colour with 8-bit channels.

\var penumbra::CaptionColor::red
Red channel.

\var penumbra::CaptionColor::green
Green channel.

\var penumbra::CaptionColor::blue
Blue channel.

\struct penumbra::CaptionPreferences
Current platform caption preferences. Opacity values are finite fractions from zero to one, and position offset is a
percentage of the caption safe area.

\var penumbra::CaptionPreferences::enabled
Whether the platform requests captions to be presented.

\var penumbra::CaptionPreferences::font_family
Preferred platform caption font family.

\var penumbra::CaptionPreferences::font_size_scale
Preferred caption font scale relative to the platform's normal size.

\var penumbra::CaptionPreferences::text_color
Preferred caption foreground colour.

\var penumbra::CaptionPreferences::text_opacity
Preferred caption foreground opacity.

\var penumbra::CaptionPreferences::background_color
Preferred caption background colour.

\var penumbra::CaptionPreferences::background_opacity
Preferred caption background opacity.

\var penumbra::CaptionPreferences::window_color
Preferred caption window colour.

\var penumbra::CaptionPreferences::window_opacity
Preferred caption window opacity.

\var penumbra::CaptionPreferences::edge_style
Preferred caption text edge effect.

\var penumbra::CaptionPreferences::position_offset_percent
Preferred vertical position offset in percent.

\struct penumbra::AudioPreferences
Current platform audio track preferences, consulted when a source loads.

\var penumbra::AudioPreferences::preferred_languages
Preferred audio language tags in priority order, taken from the platform locale settings. An empty list means the
platform expressed no preference.

\var penumbra::AudioPreferences::prefers_audio_descriptions
Whether the platform accessibility settings request audio description tracks.

\var penumbra::MemoryPressure::kNormal
Memory pressure has cleared.

\var penumbra::MemoryPressure::kModerate
Memory is low.

\var penumbra::MemoryPressure::kCritical
Memory is critically low.

\struct penumbra::BufferBudgets
Optional port-provided byte limits for retained audio and video samples. An absent value leaves the configured
Umbra budget in effect.

\var std::optional<uint64_t> penumbra::BufferBudgets::video_max_bytes
Optional maximum bytes for video samples.

\var std::optional<uint64_t> penumbra::BufferBudgets::audio_max_bytes
Optional maximum bytes for audio samples.

\enum penumbra::LogLevel
Severity of a port log message, preserved into Umbra's logging (ADR-0020).

Messages are already redacted: they never contain secrets, URL queries, fragments or user information, or
credential bodies. Formatted log records escape carriage returns and newlines so each record remains on one
physical line.

\var penumbra::LogLevel::kVerbose
The most detailed level.

\var penumbra::LogLevel::kDebug
Diagnostic detail for developers.

\var penumbra::LogLevel::kInfo
Normal operation.

\var penumbra::LogLevel::kWarning
An unexpected condition.

\var penumbra::LogLevel::kError
A failure.

\struct penumbra::OutputBounds
Position, size and stacking order of a punch-out video layer.

Updates can arrive on every display frame and apply at the next presentation.

\var int32_t penumbra::OutputBounds::x
Horizontal position of the left edge.

\var int32_t penumbra::OutputBounds::y
Vertical position of the top edge.

\var int32_t penumbra::OutputBounds::width
Width; it must not be negative, and zero hides the layer.

\var int32_t penumbra::OutputBounds::height
Height; it must not be negative, and zero hides the layer.

\var int32_t penumbra::OutputBounds::z_order
Stacking order of the layer relative to the platform's other layers.

\struct penumbra::VideoCeiling
Largest video that adaptive bitrate selection will request, passed before the player allocates resources.

Each field is zero when unspecified.

\var int32_t penumbra::VideoCeiling::width
Maximum width in pixels.

\var int32_t penumbra::VideoCeiling::height
Maximum height in pixels.

\var Rational penumbra::VideoCeiling::frame_rate
Maximum frames per second.

\var int64_t penumbra::VideoCeiling::bitrate
Maximum bitrate in bits per second.

\struct penumbra::StreamConfig
Configuration of one stream of a player.

\var StreamInfo penumbra::StreamConfig::info
Description of the stream.

\var std::optional<EncryptionScheme> penumbra::StreamConfig::encryption_scheme
Encryption scheme of the stream, or empty when it is clear.

\var OutputMode penumbra::StreamConfig::output_mode
Presentation mode of a video stream; OutputMode::kTexture by default. It equals PlayerConfig::output_mode when that
is set.

\struct penumbra::SyncSettings
Resolved audio and video synchronisation settings that a player applies from creation.

The defaults apply no audio offset and drop a frame once it is a whole frame interval late, which matches ADR-0024.

\var int32_t penumbra::SyncSettings::frame_drop_lateness_percent
Lateness, as a percentage of the frame interval, beyond which a video frame is dropped; 100 by default.

\var int32_t penumbra::SyncSettings::audio_offset_ms
User audio offset against video in milliseconds; a positive value delays audio. 0 by default.

\enum penumbra::DisplayRateMatch
Value of the setting `playback.display.rate_match`.

\var penumbra::DisplayRateMatch::kOff
The port makes no display-rate request.

\var penumbra::DisplayRateMatch::kSeamless
The port requests an exact multiple of the content frame rate only where the change does not blank the screen.

\var penumbra::DisplayRateMatch::kAlways
The port may also switch display modes in a way that blanks the screen.

\enum penumbra::HdrOutputMode
Value of the setting `video.hdr.mode`.

\var penumbra::HdrOutputMode::kAuto
The port shows PQ and HLG video as HDR where the display supports it, and tone-maps it to SDR otherwise.

\var penumbra::HdrOutputMode::kSdr
The port always tone-maps PQ and HLG video to SDR.

\enum penumbra::ToneMappingAlgorithm
Value of the setting `video.tone_mapping.algorithm`.

\var penumbra::ToneMappingAlgorithm::kBt2390
Highlights roll off with the ITU-R BT.2390 EETF.

\var penumbra::ToneMappingAlgorithm::kClip
Light above the SDR peak is clipped.

\enum penumbra::VideoFit
Value of the setting `ui.video.fit`.

\var penumbra::VideoFit::kContain
The whole picture is shown inside the output box, and the rest of the box is left to the fill.

\var penumbra::VideoFit::kCover
The picture fills the output box, and what falls outside the box is cropped.

\var penumbra::VideoFit::kStretch
The picture is distorted to the output box.

\enum penumbra::VideoFillMode
Value of the setting `ui.video.fill.mode`.

\var penumbra::VideoFillMode::kSolid
The area that the picture does not cover is drawn with the fill colour.

\var penumbra::VideoFillMode::kAmbient
The area is drawn with a filtered copy of the picture where `FrameSampling` allows it, and with the fill colour otherwise. A presenter without the ambient pass draws the fill colour.

\struct penumbra::VideoColour
An 8-bit sRGB colour with straight alpha.

\var uint8_t penumbra::VideoColour::red
Red channel; zero by default.

\var uint8_t penumbra::VideoColour::green
Green channel; zero by default.

\var uint8_t penumbra::VideoColour::blue
Blue channel; zero by default.

\var uint8_t penumbra::VideoColour::alpha
Opacity; 255 by default.

\fn constexpr bool penumbra::VideoColour::operator==(const VideoColour&, const VideoColour&)
Compares the four channels.

\enum penumbra::VideoFilterKind
The built-in operations of a filter stack that act on one pixel.

\var penumbra::VideoFilterKind::kBrightness
Multiplies the colour by the amount.

\var penumbra::VideoFilterKind::kContrast
Scales the colour about mid grey by the amount.

\var penumbra::VideoFilterKind::kSaturate
Scales the distance of the colour from its luma by the amount.

\var penumbra::VideoFilterKind::kTint
Composites the tint colour over the pixel with the amount times the alpha of the tint as coverage.

\var penumbra::VideoFilterKind::kOpacity
Multiplies the alpha by the amount.

\var penumbra::VideoFilterKind::kVignette
Darkens towards the corners by the amount.

\var penumbra::VideoFilterKind::kNoise
Adds static monochrome noise whose largest offset is the amount.

\struct penumbra::VideoFilterOperation
One operation of a filter stack.

\var VideoFilterKind penumbra::VideoFilterOperation::kind
The operation; VideoFilterKind::kBrightness by default.

\var float penumbra::VideoFilterOperation::amount
The strength of the operation, in the range ADR-0070 gives for its kind; one by default.

\var VideoColour penumbra::VideoFilterOperation::colour
The tint colour; opaque black and unused for every other kind.

\fn constexpr bool penumbra::VideoFilterOperation::operator==(const VideoFilterOperation&, const VideoFilterOperation&)
Compares the kind, the amount and the colour.

\var uint8_t penumbra::kMaxVideoFilterOperations
The largest number of operations in a filter stack.

\var uint8_t penumbra::kMaxVideoFilterEffectParameters
The largest number of parameters a registered effect declares and a theme sets.

\struct penumbra::VideoFilterEffectParameter
One number that a theme passes to a registered effect.

\var std::string penumbra::VideoFilterEffectParameter::name
The name of the parameter in the theme.

\var float penumbra::VideoFilterEffectParameter::value
The value the theme sets; zero by default.

\fn constexpr bool penumbra::VideoFilterEffectParameter::operator==(const VideoFilterEffectParameter&, const VideoFilterEffectParameter&)
Compares the name and the value.

\struct penumbra::VideoFilterEffect
The registered effect that a filter stack names, as ADR-0083 defines it. A presenter that has an effect of this name draws it
in place of the stack's operations, and every other presenter draws the stack's built-in members, which are the effect's
fallback.

\var std::string penumbra::VideoFilterEffect::name
The name of the effect in the theme; empty when the stack names none.

\var std::vector<VideoFilterEffectParameter> penumbra::VideoFilterEffect::parameters
The parameters the theme sets, in name order; at most kMaxVideoFilterEffectParameters entries.

\fn constexpr bool penumbra::VideoFilterEffect::operator==(const VideoFilterEffect&, const VideoFilterEffect&)
Compares the name and every parameter.

\struct penumbra::VideoFilterStack
A resolved filter stack: an optional leading blur and the operations that run after it in one pass, in list order.

\var float penumbra::VideoFilterStack::blur_percent
Standard deviation of the leading blur in hundredths of the shorter side of the target; zero for none.

\var uint8_t penumbra::VideoFilterStack::operation_count
How many entries of the operation list are in use; zero by default.

\var std::array<VideoFilterOperation, kMaxVideoFilterOperations> penumbra::VideoFilterStack::operations
The operations in list order; entries at and after the count keep their defaults.

\var VideoFilterEffect penumbra::VideoFilterStack::effect
The registered effect the stack names; no effect by default. The other members are then its built-in fallback.

\fn constexpr bool penumbra::VideoFilterStack::operator==(const VideoFilterStack&, const VideoFilterStack&)
Compares the blur, the count, every entry and the effect.

\struct penumbra::VideoFill
What shows where the picture does not: the resolved value of `ui.video.fill.mode` and `ui.video.fill.color`.

\var VideoFillMode penumbra::VideoFill::mode
Solid or ambient fill; VideoFillMode::kSolid by default.

\var VideoColour penumbra::VideoFill::colour
The colour of the solid fill and the fallback of the ambient fill, resolved by Umbra from the theme; opaque black until Umbra sends a value.

\var VideoFilterStack penumbra::VideoFill::filter
The stack an ambient fill applies to its copy of the picture; empty with a solid fill.

\fn constexpr bool penumbra::VideoFill::operator==(const VideoFill&, const VideoFill&)
Compares the mode, the colour and the filter stack.

\enum penumbra::FrameSampling
Whether Umbra can read the presented picture back for an ambient fill or a glass surface, for the current load.

\var penumbra::FrameSampling::kNone
The picture cannot be read back. Every protected load reports it.

\var penumbra::FrameSampling::kThrottled
The picture can be read back at a low rate only.

\var penumbra::FrameSampling::kEveryFrame
Every presented frame can be read back.

\struct penumbra::DisplaySettings
Resolved display settings that a player applies from creation and that `Player::SetDisplaySettings` replaces later.

The settings are a request: a port that cannot honour one keeps playing and reports the outcome with its display state.

\var DisplayRateMatch penumbra::DisplaySettings::rate_match
Display refresh-rate matching policy; DisplayRateMatch::kSeamless by default.

\var HdrOutputMode penumbra::DisplaySettings::hdr_output
Whether PQ and HLG video may be shown as HDR; HdrOutputMode::kAuto by default.

\var ToneMappingAlgorithm penumbra::DisplaySettings::tone_mapping
How PQ and HLG video is tone-mapped to SDR; ToneMappingAlgorithm::kBt2390 by default.

\var VideoFit penumbra::DisplaySettings::fit
How the picture sits in the output box; VideoFit::kContain by default.

\var VideoFill penumbra::DisplaySettings::fill
What shows where the picture does not; a solid opaque black by default.

\fn constexpr bool penumbra::DisplaySettings::operator==(const DisplaySettings&, const DisplaySettings&)
Compares the rate-matching, HDR, fit and fill policies.

\enum penumbra::AudioSessionCategory
Value of the setting `audio.session.category`.

\var penumbra::AudioSessionCategory::kPlayback
The playback category: audio continues with the screen locked and the silent switch on.

\var penumbra::AudioSessionCategory::kAmbient
The ambient category: audio mixes with other apps and follows the silent switch.

\enum penumbra::AudioSessionMode
Value of the setting `audio.session.mode`.

\var penumbra::AudioSessionMode::kMoviePlayback
The movie playback mode, which suits video with a soundtrack.

\var penumbra::AudioSessionMode::kDefault
The default mode.

\var penumbra::AudioSessionMode::kSpokenAudio
The spoken audio mode, which pauses other spoken audio while it plays.

\enum penumbra::AudioRouteSharingPolicy
Value of the setting `audio.session.route_sharing_policy`.

\var penumbra::AudioRouteSharingPolicy::kDefault
The default policy.

\var penumbra::AudioRouteSharingPolicy::kLongFormVideo
The long-form video policy. It needs the playback category and exists on iOS only.

\struct penumbra::AudioSessionSettings
Resolved audio session settings that a player applies from creation and that `PlaybackControl::SetAudioSessionSettings` replaces later.

A port without an audio session ignores them. The first four fields apply from creation only.

\var bool penumbra::AudioSessionSettings::manage
Whether the port configures and activates the shared audio session; true by default. When false, the port never calls `setCategory` or `setActive`.

\var AudioSessionCategory penumbra::AudioSessionSettings::category
Category that a managed session uses; AudioSessionCategory::kPlayback by default.

\var AudioSessionMode penumbra::AudioSessionSettings::mode
Mode that a managed session uses; AudioSessionMode::kMoviePlayback by default.

\var AudioRouteSharingPolicy penumbra::AudioSessionSettings::route_sharing_policy
Route sharing policy that a managed session uses; AudioRouteSharingPolicy::kLongFormVideo by default.

\var bool penumbra::AudioSessionSettings::resume_after_interruption
Whether playback resumes when an interruption ends and the system allows it; true by default.

\var bool penumbra::AudioSessionSettings::pause_on_route_loss
Whether playback pauses when the previous output device disappears; true by default.

\fn constexpr bool penumbra::AudioSessionSettings::operator==(const AudioSessionSettings&, const AudioSessionSettings&)
Compares every field.

\struct penumbra::TimeRange
A span of presentation time with a start and an end.

\var MediaTime penumbra::TimeRange::start
Start of the span.

\var MediaTime penumbra::TimeRange::end
End of the span.

\fn constexpr bool penumbra::TimeRange::operator==(const TimeRange&, const TimeRange&)
Compares the start and the end.

\struct penumbra::Timeline
What a port is told about the extent of the presentation (contract version 18, ADR-0055). A port that plays
through a media element uses it to make positions seekable before their media is buffered; a port that decodes
itself ignores it.

\var MediaTime penumbra::Timeline::duration
Duration of the presentation; unknown when it has none, as for a live stream.

\var std::optional<TimeRange> penumbra::Timeline::seekable
Range that can be sought to when the duration is unknown; empty when the source gives none.

\fn constexpr bool penumbra::Timeline::operator==(const Timeline&, const Timeline&)
Compares the duration and the seekable range.

\struct penumbra::PlayerConfig
Configuration from which a port creates a player.

\var int penumbra::PlayerConfig::api_version
Contract version of the caller, which must equal kApiVersion.

\var SeekTicket penumbra::PlayerConfig::initial_ticket
First generation of the player, which must be nonzero; 1 by default.

\var std::vector<StreamConfig> penumbra::PlayerConfig::streams
Configurations of the player's streams, each with a distinct track.

\var InputMode penumbra::PlayerConfig::input_mode
Whether the player receives samples or fragments.

\var std::optional<OutputMode> penumbra::PlayerConfig::output_mode
Output mode that Umbra committed for the load, if any. A port presents every audio and video stream of the player
through it, or fails the creation with `kUnimplemented`. When it is empty the port chooses.

\var std::optional<VideoCeiling> penumbra::PlayerConfig::video_ceiling
Largest video that will be requested, if known.

\var DecoderSettings penumbra::PlayerConfig::decoder
Resolved decoder settings, which the reference player uses to order candidates and to fall back.

\var SyncSettings penumbra::PlayerConfig::sync
Resolved synchronisation settings, which the reference player applies to its media clock and frame queue.

\var DisplaySettings penumbra::PlayerConfig::display
Resolved display settings when the player is created, which the reference player gives to its video sink before
the sink starts. Later changes arrive through `Player::SetDisplaySettings`.

\var std::optional<TimeDelta> penumbra::PlayerConfig::enqueue_ahead
Media time to queue ahead of the render clock, from `playback.enqueue_ahead_ms`. A port that hands compressed
samples to a platform renderer asks for samples until it holds this much; unset leaves the port's own default. Such a
port accepts every value from 100 ms to 5 s, the range of the key, and refuses one it cannot honour with
`kInvalidArgument`. A port that decodes and schedules frames itself ignores the field.

\var AudioSessionSettings penumbra::PlayerConfig::audio_session
Resolved audio session settings when the player is created. Later changes to the two live fields arrive through
`PlaybackControl::SetAudioSessionSettings`.

\var bool penumbra::PlayerConfig::allow_preroll
Whether Umbra may request decoded samples before playback becomes active.

\var bool penumbra::PlayerConfig::preserves_pitch
Whether the port preserves audio pitch during playback-rate conversion; true by default.

\var double penumbra::PlayerConfig::playback_rate
Initial playback rate used when converting audio before the first live rate update; 1.0 by default.

\var double penumbra::PlayerConfig::minimum_audible_rate
Lowest rate at which audio is audible. Defaults to 0.25.

\var double penumbra::PlayerConfig::maximum_audible_rate
Highest rate at which audio is audible. Defaults to 4.0.

\var Timeline penumbra::PlayerConfig::timeline
Timeline of the presentation when the player is created; an unknown duration and no range by default. Later
changes arrive through `Player::SetTimeline`.

\var std::shared_ptr<EvidenceRecorder> penumbra::PlayerConfig::evidence
Recorder for playback evidence, or null, which is the default. A port that records writes what it presents to it
for the lifetime of the player; a port that does not record ignores it.

\struct penumbra::MediaFragment
Original fMP4 or CMAF fragment passed through to a player in fragment mode.

Umbra still parses the fragment for timing and adaptive bitrate selection. A fragment that multiplexes several
tracks is written once, under the grant of one of them.

\var SharedBytes penumbra::MediaFragment::data
Bytes of the fragment, retained without copying once the port accepts it.

\var std::vector<uint32_t> penumbra::MediaFragment::track_ids
Tracks that the fragment contains.

\var MediaTime penumbra::MediaFragment::presentation_time
Parsed presentation time; can be unknown for an initialisation fragment.

\var TimeDelta penumbra::MediaFragment::duration
Parsed duration; can be unknown for an initialisation fragment.

\var bool penumbra::MediaFragment::initialization
Whether this is an initialisation fragment.

\struct penumbra::CapabilityRequest
Decoding capability query, shaped like the web's `MediaCapabilities.decodingInfo()`.

\var StreamInfo penumbra::CapabilityRequest::stream
Stream to decode, including its codec string, geometry and frame rate.

\var std::string penumbra::CapabilityRequest::mime_type
MIME type, including codec parameters.

\var std::string penumbra::CapabilityRequest::key_system
Key system, or empty for clear content.

\var std::optional<EncryptionScheme> penumbra::CapabilityRequest::encryption_scheme
Encryption scheme, or empty for clear content.

\var std::string penumbra::CapabilityRequest::hdr_format
HDR format, or empty for none.

\var int64_t penumbra::CapabilityRequest::bitrate
Bitrate in bits per second.

\struct penumbra::DecodingCapability
Answer to a CapabilityRequest.

Support that a port cannot determine is reported as unsupported.

\var bool penumbra::DecodingCapability::supported
Whether the port can decode the stream.

\var bool penumbra::DecodingCapability::smooth
Whether playback is expected to be smooth.

\var bool penumbra::DecodingCapability::power_efficient
Whether decoding is expected to be power-efficient.

\var OutputMode penumbra::DecodingCapability::preferred_output_mode
Output mode that the port would choose for the stream on its own.

\var OutputModes penumbra::DecodingCapability::output_modes
Every output mode that can present the stream. A supported answer includes preferred_output_mode. Umbra reads an
answer that names no mode as the preferred mode alone.

\var bool penumbra::DecodingCapability::accepts_fragments
Whether the port accepts the stream as passed-through fragments.

\struct penumbra::PlaybackRateSupport
Playback rates that the players of a port honour, besides a rate of 0, which pauses.

\var double penumbra::PlaybackRateSupport::minimum
Lowest rate, from 0 to 1. 0.25 by default.

\var double penumbra::PlaybackRateSupport::maximum
Highest rate, at least 1. 4 by default. A port without rate control sets minimum and maximum to 1.

\var double penumbra::PlaybackRateSupport::step
Granularity of the rates between the bounds: a rate other than 1 is honoured as given when it is a whole multiple
of the step. 0, the default, means that every rate between the bounds is honoured.

\fn constexpr bool penumbra::PlaybackRateSupport::operator==(const PlaybackRateSupport&, const PlaybackRateSupport&)
Whether two declarations are equal.

\struct penumbra::PortLimits
Limits of a port.

\var int penumbra::PortLimits::api_version
Contract version of the port, which must equal kApiVersion.

\var size_t penumbra::PortLimits::max_players
Maximum number of concurrent players, at least 1.

\var std::optional<TimeDelta> penumbra::PortLimits::truncation_guard
Shortest distance ahead of the media time from which a player of the port can discard one track's samples.
Unset when the port cannot give samples back, which is the default.

\var bool penumbra::PortLimits::may_refuse_start
Whether the platform can refuse to start playback, as a browser does for audible playback that no user gesture
asked for. A port that sets it reports a refused start as a PortError with `kPermissionDenied`,
PortErrorCategory::kPlatform and RecoveryHint::kTransient, holds the clock and does not report
PlayerState::kPresenting for that start. Umbra then holds the completions of `Play()` until the port presents.
False by default.

\var PlaybackRateSupport penumbra::PortLimits::playback_rates
Rates that every player of the port honours. Umbra narrows the live catch-up band to them.

\struct penumbra::FrameCounters
Video frame counters of a player, reset with each generation.

\var uint64_t penumbra::FrameCounters::decoded
Frames decoded.

\var uint64_t penumbra::FrameCounters::dropped
Frames dropped instead of presented.

\var uint64_t penumbra::FrameCounters::corrupted
Frames decoded with errors.

\struct penumbra::OutputConditions
What a player's video output can show and decode, published as levels for adaptation (ADR-0054).

\var int32_t penumbra::OutputConditions::display_width
Width in device pixels of the box that the video is fitted into; zero when unknown, together with the height.

\var int32_t penumbra::OutputConditions::display_height
Height in device pixels of the box that the video is fitted into; zero when unknown, together with the width.

\var int32_t penumbra::OutputConditions::overload_height
Smallest coded height that was being decoded when the dropped-frame trigger fired; zero until it fires, and it
never rises afterwards.

\fn constexpr bool penumbra::OutputConditions::operator==(const OutputConditions&, const OutputConditions&)
Compares the three values.

\struct penumbra::PlaybackSnapshot
Media clock, audio latency, frame counters and output conditions of a player at one moment.

\var MediaTime penumbra::PlaybackSnapshot::media_time
Current media time; unknown when not available.

\var TimeDelta penumbra::PlaybackSnapshot::audio_output_latency
Latency of the local or remote audio output; unknown when not available.

\var FrameCounters penumbra::PlaybackSnapshot::frames
Video frame counters.

\var OutputConditions penumbra::PlaybackSnapshot::output
Display size and decode overload of the video output, kept across Seek and Flush.

\var FrameSampling penumbra::PlaybackSnapshot::frame_sampling
Whether the presented picture can be read back for the current load; FrameSampling::kNone by default and for every protected load.
