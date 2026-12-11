#ifndef PENUMBRA_REFERENCE_PLAYER_AUDIO_CONVERTER_PROVIDER_H_
#define PENUMBRA_REFERENCE_PLAYER_AUDIO_CONVERTER_PROVIDER_H_

#include <cstdint>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"

namespace penumbra {

struct ConvertedAudioBlock {
  std::vector<float> samples;
  MediaTime content_start = MediaTime::Unknown();
  TimeDelta content_duration = TimeDelta::Zero();
};

enum class AudioDrainMode : uint8_t { kEndOfStream, kDiscontinuity };

class ReferenceAudioConverterProvider {
 public:
  virtual ~ReferenceAudioConverterProvider() = default;
  virtual absl::StatusOr<std::vector<float>> ConvertAudio(
      const StreamConfig& stream, const DecodedAudioBuffer& buffer) = 0;
  virtual absl::StatusOr<ConvertedAudioBlock> ConvertAudioBlock(
      const StreamConfig& stream, const DecodedAudioBuffer& buffer) {
    auto samples = ConvertAudio(stream, buffer);
    if (!samples.ok()) {
      return samples.status();
    }
    return ConvertedAudioBlock{.samples = std::move(*samples),
                               .content_start = MediaTime::Unknown(),
                               .content_duration = TimeDelta::Zero()};
  }
  virtual absl::StatusOr<ConvertedAudioBlock> DrainAudio(
      const StreamConfig& stream, AudioDrainMode mode) {
    static_cast<void>(stream);
    static_cast<void>(mode);
    return ConvertedAudioBlock{.samples = {},
                               .content_start = MediaTime::Unknown(),
                               .content_duration = TimeDelta::Zero()};
  }
  virtual absl::Status SetAudioVolume(double volume) = 0;
  virtual absl::Status SetAudioRate(double rate) = 0;
  virtual absl::Status SetAudioPreservesPitch(bool preserves_pitch) = 0;
  virtual absl::Status ConfigureAudioRateRange(double minimum_rate,
                                               double maximum_rate) = 0;
  virtual void ResetAudioConverters() = 0;
};

}

#endif
