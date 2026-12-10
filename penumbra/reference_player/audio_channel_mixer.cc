#include "penumbra/reference_player/audio_channel_mixer.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <span>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/stream_info.h"

namespace penumbra {
namespace {

constexpr double kHalfPower = 0.7071067811865476;

constexpr int kMaxMaskBit = 40;

AudioChannel ChannelOfMaskBit(int bit) {
  switch (bit) {
    case 0:
      return AudioChannel::kFrontLeft;
    case 1:
      return AudioChannel::kFrontRight;
    case 2:
      return AudioChannel::kFrontCenter;
    case 3:
      return AudioChannel::kLowFrequency;
    case 4:
      return AudioChannel::kBackLeft;
    case 5:
      return AudioChannel::kBackRight;
    case 6:
      return AudioChannel::kFrontLeftOfCenter;
    case 7:
      return AudioChannel::kFrontRightOfCenter;
    case 8:
      return AudioChannel::kBackCenter;
    case 9:
      return AudioChannel::kSideLeft;
    case 10:
      return AudioChannel::kSideRight;
    case 11:
      return AudioChannel::kTopCenter;
    case 12:
      return AudioChannel::kTopFrontLeft;
    case 13:
      return AudioChannel::kTopFrontCenter;
    case 14:
      return AudioChannel::kTopFrontRight;
    case 15:
      return AudioChannel::kTopBackLeft;
    case 16:
      return AudioChannel::kTopBackCenter;
    case 17:
      return AudioChannel::kTopBackRight;
    case 31:
      return AudioChannel::kWideLeft;
    case 32:
      return AudioChannel::kWideRight;
    case 33:
      return AudioChannel::kSurroundDirectLeft;
    case 34:
      return AudioChannel::kSurroundDirectRight;
    case 35:
      return AudioChannel::kLowFrequency2;
    case 36:
      return AudioChannel::kTopSideLeft;
    case 37:
      return AudioChannel::kTopSideRight;
    case 38:
      return AudioChannel::kBottomFrontCenter;
    case 39:
      return AudioChannel::kBottomFrontLeft;
    case 40:
      return AudioChannel::kBottomFrontRight;
    default:
      return AudioChannel::kUnknown;
  }
}

std::vector<AudioChannel> DefaultPositions(int32_t channel_count) {
  using enum AudioChannel;
  switch (channel_count) {
    case 1:
      return {kFrontCenter};
    case 2:
      return {kFrontLeft, kFrontRight};
    case 3:
      return {kFrontLeft, kFrontRight, kFrontCenter};
    case 4:
      return {kFrontLeft, kFrontRight, kFrontCenter, kBackCenter};
    case 5:
      return {kFrontLeft, kFrontRight, kFrontCenter, kSideLeft, kSideRight};
    case 6:
      return {kFrontLeft,    kFrontRight, kFrontCenter,
              kLowFrequency, kSideLeft,   kSideRight};
    case 7:
      return {kFrontLeft,  kFrontRight, kFrontCenter, kLowFrequency,
              kBackCenter, kSideLeft,   kSideRight};
    case 8:
      return {kFrontLeft, kFrontRight, kFrontCenter, kLowFrequency,
              kBackLeft,  kBackRight,  kSideLeft,    kSideRight};
    default:
      return {};
  }
}

double SafeLevel(float value, double fallback) {
  if (std::isfinite(value) && value >= 0.0F && value <= 1.0F) {
    return static_cast<double>(value);
  }
  return fallback;
}

std::pair<double, double> Coefficients(AudioChannel channel,
                                       const AudioDownmixLevels& levels) {
  switch (channel) {
    case AudioChannel::kFrontLeft:
      return {1.0, 0.0};
    case AudioChannel::kFrontRight:
      return {0.0, 1.0};
    case AudioChannel::kFrontLeftOfCenter:
      return {levels.center, 0.0};
    case AudioChannel::kFrontRightOfCenter:
      return {0.0, levels.center};
    case AudioChannel::kSideLeft:
    case AudioChannel::kBackLeft:
      return {levels.surround, 0.0};
    case AudioChannel::kSideRight:
    case AudioChannel::kBackRight:
      return {0.0, levels.surround};
    case AudioChannel::kFrontCenter:
      return {levels.center, levels.center};
    case AudioChannel::kBackCenter:
      return {levels.surround * kHalfPower, levels.surround * kHalfPower};
    case AudioChannel::kLowFrequency:
    case AudioChannel::kLowFrequency2:
      return {levels.lfe, levels.lfe};
    default:
      return {0.0, 0.0};
  }
}

}

AudioDownmixLevels DownmixLevelsOf(const DecodedAudioBuffer& buffer) {
  AudioDownmixLevels levels;
  if (buffer.has_downmix_metadata) {
    levels.center = SafeLevel(buffer.center_mix_level, levels.center);
    levels.surround = SafeLevel(buffer.surround_mix_level, levels.surround);
    levels.lfe = SafeLevel(buffer.lfe_mix_level, levels.lfe);
  }
  return levels;
}

absl::StatusOr<std::vector<AudioChannel>> ResolveChannelPositions(
    int32_t channel_count, uint64_t channel_mask,
    const std::array<AudioChannel, DecodedAudioBuffer::kMaxPlanes>& layout) {
  if (channel_count <= 0 ||
      std::cmp_greater(channel_count, DecodedAudioBuffer::kMaxPlanes)) {
    return absl::InvalidArgumentError("Audio channel count is unsupported");
  }
  const auto count = static_cast<size_t>(channel_count);
  bool has_order = false;
  for (size_t channel = 0; channel < count; ++channel) {
    has_order = has_order || layout.at(channel) != AudioChannel::kUnknown;
  }
  if (has_order && channel_mask == 0) {
    std::vector<AudioChannel> positions(
        layout.begin(), std::next(layout.begin(), channel_count));
    for (const AudioChannel position : positions) {
      if (position == AudioChannel::kUnknown) {
        return absl::InvalidArgumentError(
            "Audio channel order contains an unknown channel");
      }
    }
    return positions;
  }
  if (channel_mask != 0) {
    std::vector<AudioChannel> positions;
    for (int bit = 0; bit <= kMaxMaskBit; ++bit) {
      const AudioChannel channel = ChannelOfMaskBit(bit);
      if (channel != AudioChannel::kUnknown &&
          ((channel_mask >> bit) & 1U) != 0) {
        positions.push_back(channel);
      }
    }
    if (positions.size() != count) {
      return absl::InvalidArgumentError(
          "Audio channel mask does not match channel count");
    }
    return positions;
  }
  return DefaultPositions(channel_count);
}

StereoDownmix::StereoDownmix(const std::vector<AudioChannel>& positions,
                             const AudioDownmixLevels& levels)
    : input_channels_(static_cast<int32_t>(positions.size())) {
  left_.reserve(positions.size());
  right_.reserve(positions.size());
  for (const AudioChannel position : positions) {
    const auto [left, right] = Coefficients(position, levels);
    left_.push_back(static_cast<float>(left));
    right_.push_back(static_cast<float>(right));
  }
}

void StereoDownmix::Apply(std::span<const float> input, int32_t frame_count,
                          std::span<float> output) const {
  const auto channels = static_cast<size_t>(input_channels_);
  for (size_t frame = 0; std::cmp_less(frame, frame_count); ++frame) {
    float left = 0.0F;
    float right = 0.0F;
    for (size_t channel = 0; channel < channels; ++channel) {
      const float sample = input[(frame * channels) + channel];
      left += sample * left_[channel];
      right += sample * right_[channel];
    }
    output[frame * 2U] = left;
    output[(frame * 2U) + 1U] = right;
  }
}

}
