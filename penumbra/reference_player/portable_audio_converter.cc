#include "penumbra/reference_player/portable_audio_converter.h"

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <memory>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/reference_player/audio_channel_mixer.h"
#include "penumbra/reference_player/audio_rate_gain.h"

namespace penumbra {
namespace {

int64_t FramesToMicroseconds(int64_t frames, int32_t sample_rate) {
  const auto rate = static_cast<int64_t>(sample_rate);
  return ((frames * 1'000'000) + (rate / 2)) / rate;
}

}

PortableAudioConverter::PortableAudioConverter(
    PortableAudioConverterConfig config)
    : config_(config), rate_gain_(config.rate_gain) {}

absl::StatusOr<std::unique_ptr<PortableAudioConverter>>
PortableAudioConverter::Create(PortableAudioConverterConfig config) {
  if (config.output_channel_count <= 0 ||
      config.output_channel_count > AudioRateGain::kMaxChannels) {
    return absl::InvalidArgumentError(
        "Audio conversion configuration is invalid");
  }
  auto status = AudioRateGain::Validate(config.rate_gain);
  if (!status.ok()) {
    return status;
  }
  if (config.downmix_mode == PortableDownmixMode::kStereo) {
    config.output_channel_count = 2;
  }
  return std::unique_ptr<PortableAudioConverter>(
      new PortableAudioConverter(config));
}

absl::Status PortableAudioConverter::Interleave(const DecodedAudioBuffer& input,
                                                std::vector<float>& samples) {
  const auto channels = static_cast<size_t>(input.channel_count);
  const auto frames = static_cast<size_t>(input.frame_count);
  samples.assign(frames * channels, 0.0F);
  if (input.format == SampleFormat::kF32) {
    if (input.planes.at(0) == nullptr) {
      return absl::InvalidArgumentError("Decoded audio plane is missing");
    }
    std::memcpy(samples.data(), input.planes.at(0),
                samples.size() * sizeof(float));
    return absl::OkStatus();
  }
  for (size_t channel = 0; channel < channels; ++channel) {
    const uint8_t* plane = input.planes.at(channel);
    if (plane == nullptr) {
      return absl::InvalidArgumentError("Decoded audio plane is missing");
    }
    for (size_t frame = 0; frame < frames; ++frame) {
      float value = 0.0F;
      std::memcpy(
          &value,
          std::next(plane, static_cast<std::ptrdiff_t>(frame * sizeof(float))),
          sizeof(float));
      samples[(frame * channels) + channel] = value;
    }
  }
  return absl::OkStatus();
}

absl::StatusOr<PortableConvertedAudio> PortableAudioConverter::Convert(
    const DecodedAudioBuffer& input, uint64_t channel_mask) {
  if (input.sample_rate <= 0 || input.channel_count <= 0 ||
      input.channel_count > AudioRateGain::kMaxChannels ||
      input.frame_count < 0) {
    return absl::InvalidArgumentError("Decoded audio format is invalid");
  }
  const bool downmix = config_.output_channel_count == 2 &&
                       input.channel_count > 2 &&
                       config_.downmix_mode != PortableDownmixMode::kNone;
  if (!downmix && input.channel_count != config_.output_channel_count) {
    return absl::InvalidArgumentError(
        "Audio channel count differs from the output and cannot be mixed");
  }
  if (time_anchor_.is_unknown() && !input.presentation_time.is_unknown()) {
    time_anchor_ = input.presentation_time;
    total_output_frames_ = 0;
  }
  PortableConvertedAudio output;
  output.sample_rate = input.sample_rate;
  output.channel_count = config_.output_channel_count;
  output.presentation_time =
      time_anchor_.is_unknown()
          ? MediaTime::Unknown()
          : time_anchor_ + TimeDelta::FromMicroseconds(FramesToMicroseconds(
                               total_output_frames_, input.sample_rate));
  if (input.frame_count == 0) {
    return output;
  }
  if (input.format != SampleFormat::kF32 &&
      input.format != SampleFormat::kF32Planar) {
    return absl::InvalidArgumentError(
        "The portable audio converter takes 32-bit float samples");
  }
  std::vector<float> interleaved;
  auto status = Interleave(input, interleaved);
  if (!status.ok()) {
    return status;
  }
  if (downmix) {
    const uint64_t mask = channel_mask != 0 ? channel_mask : input.channel_mask;
    auto positions = ResolveChannelPositions(input.channel_count, mask,
                                             input.channel_layout);
    if (!positions.ok()) {
      return positions.status();
    }
    const StereoDownmix mixer(*positions, DownmixLevelsOf(input));
    output.samples.assign(static_cast<size_t>(input.frame_count) * 2U, 0.0F);
    mixer.Apply(interleaved, input.frame_count, output.samples);
  } else {
    output.samples = std::move(interleaved);
  }
  output.frame_count = input.frame_count;
  rate_gain_.Process(output.samples, output.frame_count, output.channel_count,
                     output.sample_rate);
  total_output_frames_ += output.frame_count;
  return output;
}

absl::Status PortableAudioConverter::SetVolume(float volume) {
  return rate_gain_.SetVolume(volume);
}

void PortableAudioConverter::SetMuted(bool muted) {
  rate_gain_.SetMuted(muted);
}

absl::Status PortableAudioConverter::SetTimeStretchRatio(double ratio) {
  return rate_gain_.SetTimeStretchRatio(ratio);
}

void PortableAudioConverter::SetPreservesPitch(bool preserves_pitch) {
  rate_gain_.SetPreservesPitch(preserves_pitch);
}

absl::Status PortableAudioConverter::SetDisplayResampleRatio(double ratio) {
  return rate_gain_.SetDisplayResampleRatio(ratio);
}

void PortableAudioConverter::Reset() {
  rate_gain_.Reset();
  time_anchor_ = MediaTime::Unknown();
  total_output_frames_ = 0;
}

absl::StatusOr<std::vector<float>> PortableAudioConverterProvider::ConvertAudio(
    const StreamConfig& stream, const DecodedAudioBuffer& buffer) {
  const auto* format = std::get_if<AudioInfo>(&stream.info.format);
  if (format == nullptr) {
    return absl::InvalidArgumentError("audio conversion needs an audio track");
  }
  auto found = converters_.find(stream.info.track_id);
  if (found == converters_.end()) {
    PortableAudioConverterConfig config;
    config.output_channel_count = format->channel_count;
    config.rate_gain.preserves_pitch = preserves_pitch_;
    config.rate_gain.minimum_audible_rate = minimum_audible_rate_;
    config.rate_gain.maximum_audible_rate = maximum_audible_rate_;
    auto converter = PortableAudioConverter::Create(config);
    if (!converter.ok()) {
      return converter.status();
    }
    auto status = (*converter)->SetVolume(static_cast<float>(volume_));
    if (!status.ok()) {
      return status;
    }
    status = (*converter)->SetTimeStretchRatio(rate_);
    if (!status.ok()) {
      return status;
    }
    found =
        converters_.emplace(stream.info.track_id, std::move(*converter)).first;
  }
  auto converted = found->second->Convert(buffer, format->channel_mask);
  if (!converted.ok()) {
    return converted.status();
  }
  return std::move(converted->samples);
}

absl::Status PortableAudioConverterProvider::SetAudioVolume(double volume) {
  volume_ = volume;
  for (auto& [track_id, converter] : converters_) {
    static_cast<void>(track_id);
    auto status = converter->SetVolume(static_cast<float>(volume));
    if (!status.ok()) {
      return status;
    }
  }
  return absl::OkStatus();
}

absl::Status PortableAudioConverterProvider::SetAudioRate(double rate) {
  if (rate == 0) {
    return absl::OkStatus();
  }
  rate_ = rate;
  for (auto& [track_id, converter] : converters_) {
    static_cast<void>(track_id);
    auto status = converter->SetTimeStretchRatio(rate);
    if (!status.ok()) {
      return status;
    }
  }
  return absl::OkStatus();
}

absl::Status PortableAudioConverterProvider::SetAudioPreservesPitch(
    bool preserves_pitch) {
  preserves_pitch_ = preserves_pitch;
  for (auto& [track_id, converter] : converters_) {
    static_cast<void>(track_id);
    converter->SetPreservesPitch(preserves_pitch);
  }
  return absl::OkStatus();
}

absl::Status PortableAudioConverterProvider::ConfigureAudioRateRange(
    double minimum_rate, double maximum_rate) {
  if (!std::isfinite(minimum_rate) || !std::isfinite(maximum_rate) ||
      minimum_rate < 0.25 || minimum_rate > maximum_rate ||
      maximum_rate > 4.0) {
    return absl::InvalidArgumentError("audio playback rate bounds invalid");
  }
  minimum_audible_rate_ = minimum_rate;
  maximum_audible_rate_ = maximum_rate;
  return absl::OkStatus();
}

void PortableAudioConverterProvider::ResetAudioConverters() {
  for (auto& [track_id, converter] : converters_) {
    static_cast<void>(track_id);
    converter->Reset();
  }
}

}
