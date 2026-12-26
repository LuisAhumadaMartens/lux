#ifndef PENUMBRA_ANDROID_PLATFORM_PROBE_H_
#define PENUMBRA_ANDROID_PLATFORM_PROBE_H_

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "penumbra/reference_player/decoder_blocklist.h"

namespace penumbra::android {

struct ProfileLevel {
  int32_t profile = 0;
  int32_t level = 0;

  friend constexpr bool operator==(const ProfileLevel&,
                                   const ProfileLevel&) = default;
};

struct SampleRateRange {
  int32_t minimum_hz = 0;
  int32_t maximum_hz = 0;

  friend constexpr bool operator==(const SampleRateRange&,
                                   const SampleRateRange&) = default;
};

struct ChannelCountRange {
  int32_t minimum = 0;
  int32_t maximum = 0;

  friend constexpr bool operator==(const ChannelCountRange&,
                                   const ChannelCountRange&) = default;
};

struct DecoderDescription {
  std::string name;
  std::string mime_type;
  bool hardware_accelerated = false;
  bool software_only = false;
  bool adaptive_playback = false;
  bool secure_only = false;
  bool tunneled_only = false;
  std::vector<ChannelCountRange> input_channels;
  std::vector<ProfileLevel> profile_levels;
  std::vector<SampleRateRange> sample_rates;
};

struct VideoFormatQuery {
  std::string decoder_name;
  std::string mime_type;
  int32_t width = 0;
  int32_t height = 0;
  double frame_rate = 0;
  std::vector<int32_t> profiles;
  int32_t level = 0;
};

struct VideoSupport {
  bool size_supported = false;
  bool rate_supported = false;
  std::optional<bool> covered_by_performance_point;
};

struct DisplayMode {
  int32_t width = 0;
  int32_t height = 0;
  int32_t refresh_rate_millihertz = 0;

  friend constexpr bool operator==(const DisplayMode&,
                                   const DisplayMode&) = default;
};

struct DisplayDescription {
  std::vector<DisplayMode> modes;
  bool hdr10 = false;
  bool hlg = false;
  bool hdr10_plus = false;
  bool dolby_vision = false;

  friend bool operator==(const DisplayDescription&,
                         const DisplayDescription&) = default;
};

struct AudioOutputDescription {
  int32_t maximum_channels = 0;
  std::vector<int32_t> encodings;

  friend bool operator==(const AudioOutputDescription&,
                         const AudioOutputDescription&) = default;
};

class PlatformProbe {
 public:
  virtual ~PlatformProbe() = default;
  [[nodiscard]] virtual absl::StatusOr<std::vector<DecoderDescription>>
  ListDecoders() const = 0;
  [[nodiscard]] virtual absl::StatusOr<DeviceProfile> DescribeDevice()
      const = 0;
  [[nodiscard]] virtual absl::StatusOr<VideoSupport> QueryVideoSupport(
      const VideoFormatQuery& query) const = 0;
  [[nodiscard]] virtual absl::StatusOr<DisplayDescription> DescribeDisplay()
      const = 0;
  [[nodiscard]] virtual absl::StatusOr<AudioOutputDescription>
  DescribeAudioOutput() const = 0;
  virtual void SetPlatformChangeListener(std::function<void()> listener) = 0;
};

}

#endif
