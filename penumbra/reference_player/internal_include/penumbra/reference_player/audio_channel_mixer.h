#ifndef PENUMBRA_REFERENCE_PLAYER_AUDIO_CHANNEL_MIXER_H_
#define PENUMBRA_REFERENCE_PLAYER_AUDIO_CHANNEL_MIXER_H_

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "absl/status/statusor.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/stream_info.h"

namespace penumbra {

struct AudioDownmixLevels {
  double center = 0.7071067811865476;
  double surround = 0.7071067811865476;
  double lfe = 0.0;
};

AudioDownmixLevels DownmixLevelsOf(const DecodedAudioBuffer& buffer);

absl::StatusOr<std::vector<AudioChannel>> ResolveChannelPositions(
    int32_t channel_count, uint64_t channel_mask,
    const std::array<AudioChannel, DecodedAudioBuffer::kMaxPlanes>& layout);

class StereoDownmix final {
 public:
  StereoDownmix(const std::vector<AudioChannel>& positions,
                const AudioDownmixLevels& levels);

  void Apply(std::span<const float> input, int32_t frame_count,
             std::span<float> output) const;

  [[nodiscard]] int32_t InputChannels() const { return input_channels_; }

 private:
  int32_t input_channels_ = 0;
  std::vector<float> left_;
  std::vector<float> right_;
};

}

#endif
