#ifndef PENUMBRA_INTERFACE_PORT_TYPES_H_
#define PENUMBRA_INTERFACE_PORT_TYPES_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "penumbra/interface/decoder_types.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/evidence.h"
#include "penumbra/interface/interface.h"

namespace penumbra {

using SeekTicket = uint64_t;

enum class OutputMode { kTexture, kPunchOut };

struct OutputModes {
  bool texture = false;
  bool punch_out = false;

  [[nodiscard]] constexpr bool Contains(OutputMode value) const {
    return value == OutputMode::kTexture ? texture : punch_out;
  }

  friend constexpr bool operator==(const OutputModes&,
                                   const OutputModes&) = default;
};

enum class InputMode { kSamples, kFragments };
enum class PlayerState { kReady, kPresenting, kEndOfStream, kStarved };
enum class RecoveryHint { kTransient, kRecreate, kFatal };
enum class PortErrorCategory {
  kDecode,
  kOutput,
  kCapability,
  kPlatform,
  kNetwork,
  kSource,
};
enum class MemoryPressure { kNormal, kModerate, kCritical };
enum class LogLevel { kVerbose, kDebug, kInfo, kWarning, kError };

struct BufferBudgets {
  std::optional<std::uint64_t> video_max_bytes;
  std::optional<std::uint64_t> audio_max_bytes;
};

enum class CaptionFontFamily {
  kDefault,
  kMonospaceSerif,
  kProportionalSerif,
  kMonospaceSans,
  kProportionalSans,
  kCasual,
  kCursive,
  kSmallCaps,
};

enum class CaptionEdgeStyle {
  kNone,
  kRaised,
  kDepressed,
  kUniform,
  kDropShadow,
};

struct CaptionColor {
  std::uint8_t red = 0;
  std::uint8_t green = 0;
  std::uint8_t blue = 0;
};

struct CaptionPreferences {
  std::optional<bool> enabled;
  std::optional<CaptionFontFamily> font_family;
  std::optional<double> font_size_scale;
  std::optional<CaptionColor> text_color;
  std::optional<double> text_opacity;
  std::optional<CaptionColor> background_color;
  std::optional<double> background_opacity;
  std::optional<CaptionColor> window_color;
  std::optional<double> window_opacity;
  std::optional<CaptionEdgeStyle> edge_style;
  std::optional<std::int32_t> position_offset_percent;
};

struct AudioPreferences {
  std::vector<std::string> preferred_languages;
  bool prefers_audio_descriptions = false;
};

struct OutputBounds {
  int32_t x = 0;
  int32_t y = 0;
  int32_t width = 0;
  int32_t height = 0;
  int32_t z_order = 0;
};

struct VideoCeiling {
  int32_t width = 0;
  int32_t height = 0;
  Rational frame_rate;
  int64_t bitrate = 0;
};

struct StreamConfig {
  StreamInfo info;
  std::optional<EncryptionScheme> encryption_scheme;
  OutputMode output_mode = OutputMode::kTexture;
};

struct SyncSettings {
  int32_t frame_drop_lateness_percent = 100;
  int32_t audio_offset_ms = 0;
};

enum class DisplayRateMatch : uint8_t {
  kOff,
  kSeamless,
  kAlways,
};

enum class HdrOutputMode : uint8_t {
  kAuto,
  kSdr,
};

enum class ToneMappingAlgorithm : uint8_t {
  kBt2390,
  kClip,
};

enum class VideoFit : uint8_t {
  kContain,
  kCover,
  kStretch,
};

enum class VideoFillMode : uint8_t {
  kSolid,
  kAmbient,
};

struct VideoColour {
  uint8_t red = 0;
  uint8_t green = 0;
  uint8_t blue = 0;
  uint8_t alpha = 255;

  friend constexpr bool operator==(const VideoColour&,
                                   const VideoColour&) = default;
};

enum class VideoFilterKind : uint8_t {
  kBrightness,
  kContrast,
  kSaturate,
  kTint,
  kOpacity,
  kVignette,
  kNoise,
};

struct VideoFilterOperation {
  VideoFilterKind kind = VideoFilterKind::kBrightness;
  float amount = 1.0F;
  VideoColour colour = {};

  friend constexpr bool operator==(const VideoFilterOperation&,
                                   const VideoFilterOperation&) = default;
};

inline constexpr uint8_t kMaxVideoFilterOperations = 8;
inline constexpr uint8_t kMaxVideoFilterEffectParameters = 16;

struct VideoFilterEffectParameter {
  std::string name;
  float value = 0.0F;

  friend constexpr bool operator==(const VideoFilterEffectParameter&,
                                   const VideoFilterEffectParameter&) = default;
};

struct VideoFilterEffect {
  std::string name;
  std::vector<VideoFilterEffectParameter> parameters;

  friend constexpr bool operator==(const VideoFilterEffect&,
                                   const VideoFilterEffect&) = default;
};

struct VideoFilterStack {
  float blur_percent = 0.0F;
  uint8_t operation_count = 0;
  std::array<VideoFilterOperation, kMaxVideoFilterOperations> operations = {};
  VideoFilterEffect effect = {};

  friend constexpr bool operator==(const VideoFilterStack&,
                                   const VideoFilterStack&) = default;
};

struct VideoFill {
  VideoFillMode mode = VideoFillMode::kSolid;
  VideoColour colour = {};
  VideoFilterStack filter = {};

  friend constexpr bool operator==(const VideoFill&,
                                   const VideoFill&) = default;
};

enum class FrameSampling : uint8_t {
  kNone,
  kThrottled,
  kEveryFrame,
};

struct DisplaySettings {
  DisplayRateMatch rate_match = DisplayRateMatch::kSeamless;
  HdrOutputMode hdr_output = HdrOutputMode::kAuto;
  ToneMappingAlgorithm tone_mapping = ToneMappingAlgorithm::kBt2390;
  VideoFit fit = VideoFit::kContain;
  VideoFill fill = {};

  friend constexpr bool operator==(const DisplaySettings&,
                                   const DisplaySettings&) = default;
};

enum class AudioSessionCategory : uint8_t {
  kPlayback,
  kAmbient,
};

enum class AudioSessionMode : uint8_t {
  kMoviePlayback,
  kDefault,
  kSpokenAudio,
};

enum class AudioRouteSharingPolicy : uint8_t {
  kDefault,
  kLongFormVideo,
};

struct AudioSessionSettings {
  bool manage = true;
  AudioSessionCategory category = AudioSessionCategory::kPlayback;
  AudioSessionMode mode = AudioSessionMode::kMoviePlayback;
  AudioRouteSharingPolicy route_sharing_policy =
      AudioRouteSharingPolicy::kLongFormVideo;
  bool resume_after_interruption = true;
  bool pause_on_route_loss = true;

  friend constexpr bool operator==(const AudioSessionSettings&,
                                   const AudioSessionSettings&) = default;
};

struct TimeRange {
  MediaTime start;
  MediaTime end;

  friend constexpr bool operator==(const TimeRange&,
                                   const TimeRange&) = default;
};

struct Timeline {
  MediaTime duration = MediaTime::Unknown();
  std::optional<TimeRange> seekable;

  friend constexpr bool operator==(const Timeline&, const Timeline&) = default;
};

struct PlayerConfig {
  int api_version = kApiVersion;
  SeekTicket initial_ticket = 1;
  std::vector<StreamConfig> streams;
  InputMode input_mode = InputMode::kSamples;
  std::optional<OutputMode> output_mode;
  std::optional<VideoCeiling> video_ceiling;
  DecoderSettings decoder;
  SyncSettings sync;
  DisplaySettings display;
  AudioSessionSettings audio_session;
  std::optional<TimeDelta> enqueue_ahead;
  bool allow_preroll = false;
  bool preserves_pitch = true;
  double playback_rate = 1.0;
  double minimum_audible_rate = 0.25;
  double maximum_audible_rate = 4.0;
  Timeline timeline;
  std::shared_ptr<EvidenceRecorder> evidence;
};

struct MediaFragment {
  SharedBytes data;
  std::vector<uint32_t> track_ids;
  MediaTime presentation_time = MediaTime::Unknown();
  TimeDelta duration = TimeDelta::Unknown();
  bool initialization = false;
};

struct CapabilityRequest {
  StreamInfo stream;
  std::string mime_type;
  std::string key_system;
  std::optional<EncryptionScheme> encryption_scheme;
  std::string hdr_format;
  int64_t bitrate = 0;
};

struct DecodingCapability {
  bool supported = false;
  bool smooth = false;
  bool power_efficient = false;
  OutputMode preferred_output_mode = OutputMode::kTexture;
  OutputModes output_modes = {};
  bool accepts_fragments = false;
};

struct PlaybackRateSupport {
  double minimum = 0.25;
  double maximum = 4.0;
  double step = 0.0;

  friend constexpr bool operator==(const PlaybackRateSupport&,
                                   const PlaybackRateSupport&) = default;
};

struct PortLimits {
  int api_version = kApiVersion;
  size_t max_players = 1;
  std::optional<TimeDelta> truncation_guard;
  bool may_refuse_start = false;
  PlaybackRateSupport playback_rates;
};

struct FrameCounters {
  uint64_t decoded = 0;
  uint64_t dropped = 0;
  uint64_t corrupted = 0;
};

struct OutputConditions {
  int32_t display_width = 0;
  int32_t display_height = 0;
  int32_t overload_height = 0;

  friend constexpr bool operator==(const OutputConditions&,
                                   const OutputConditions&) = default;
};

struct PlaybackSnapshot {
  MediaTime media_time = MediaTime::Unknown();
  TimeDelta audio_output_latency = TimeDelta::Unknown();
  FrameCounters frames;
  OutputConditions output;
  FrameSampling frame_sampling = FrameSampling::kNone;
};

}

#endif
