#include "penumbra/desktop/audio_converter.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

extern "C" {
#include "libavutil/channel_layout.h"
#include "libavutil/mathematics.h"
#include "libavutil/opt.h"
#include "libavutil/rational.h"
#include "libavutil/samplefmt.h"
#include "libswresample/swresample.h"
}

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/reference_player/audio_channel_mixer.h"
#include "penumbra/reference_player/audio_rate_gain.h"

namespace penumbra::desktop {
namespace {

constexpr int32_t kMaxAudioChannels = 8;
constexpr int64_t kTimelineSlackMicroseconds = 1000;

struct SwrDeleter {
  void operator()(SwrContext* context) const { swr_free(&context); }
};

using SwrPtr = std::unique_ptr<SwrContext, SwrDeleter>;

AVSampleFormat ToAvFormat(SampleFormat format) {
  switch (format) {
    case SampleFormat::kU8:
      return AV_SAMPLE_FMT_U8;
    case SampleFormat::kS16:
      return AV_SAMPLE_FMT_S16;
    case SampleFormat::kS32:
      return AV_SAMPLE_FMT_S32;
    case SampleFormat::kF32:
      return AV_SAMPLE_FMT_FLT;
    case SampleFormat::kU8Planar:
      return AV_SAMPLE_FMT_U8P;
    case SampleFormat::kS16Planar:
      return AV_SAMPLE_FMT_S16P;
    case SampleFormat::kS32Planar:
      return AV_SAMPLE_FMT_S32P;
    case SampleFormat::kF32Planar:
      return AV_SAMPLE_FMT_FLTP;
    case SampleFormat::kUnknown:
      return AV_SAMPLE_FMT_NONE;
  }
  return AV_SAMPLE_FMT_NONE;
}

AVChannel ToAvChannel(AudioChannel channel) {
  switch (channel) {
    case AudioChannel::kFrontLeft:
      return AV_CHAN_FRONT_LEFT;
    case AudioChannel::kFrontRight:
      return AV_CHAN_FRONT_RIGHT;
    case AudioChannel::kFrontCenter:
      return AV_CHAN_FRONT_CENTER;
    case AudioChannel::kLowFrequency:
      return AV_CHAN_LOW_FREQUENCY;
    case AudioChannel::kBackLeft:
      return AV_CHAN_BACK_LEFT;
    case AudioChannel::kBackRight:
      return AV_CHAN_BACK_RIGHT;
    case AudioChannel::kFrontLeftOfCenter:
      return AV_CHAN_FRONT_LEFT_OF_CENTER;
    case AudioChannel::kFrontRightOfCenter:
      return AV_CHAN_FRONT_RIGHT_OF_CENTER;
    case AudioChannel::kBackCenter:
      return AV_CHAN_BACK_CENTER;
    case AudioChannel::kSideLeft:
      return AV_CHAN_SIDE_LEFT;
    case AudioChannel::kSideRight:
      return AV_CHAN_SIDE_RIGHT;
    case AudioChannel::kTopCenter:
      return AV_CHAN_TOP_CENTER;
    case AudioChannel::kTopFrontLeft:
      return AV_CHAN_TOP_FRONT_LEFT;
    case AudioChannel::kTopFrontCenter:
      return AV_CHAN_TOP_FRONT_CENTER;
    case AudioChannel::kTopFrontRight:
      return AV_CHAN_TOP_FRONT_RIGHT;
    case AudioChannel::kTopBackLeft:
      return AV_CHAN_TOP_BACK_LEFT;
    case AudioChannel::kTopBackCenter:
      return AV_CHAN_TOP_BACK_CENTER;
    case AudioChannel::kTopBackRight:
      return AV_CHAN_TOP_BACK_RIGHT;
    case AudioChannel::kWideLeft:
      return AV_CHAN_WIDE_LEFT;
    case AudioChannel::kWideRight:
      return AV_CHAN_WIDE_RIGHT;
    case AudioChannel::kSurroundDirectLeft:
      return AV_CHAN_SURROUND_DIRECT_LEFT;
    case AudioChannel::kSurroundDirectRight:
      return AV_CHAN_SURROUND_DIRECT_RIGHT;
    case AudioChannel::kLowFrequency2:
      return AV_CHAN_LOW_FREQUENCY_2;
    case AudioChannel::kTopSideLeft:
      return AV_CHAN_TOP_SIDE_LEFT;
    case AudioChannel::kTopSideRight:
      return AV_CHAN_TOP_SIDE_RIGHT;
    case AudioChannel::kBottomFrontCenter:
      return AV_CHAN_BOTTOM_FRONT_CENTER;
    case AudioChannel::kBottomFrontLeft:
      return AV_CHAN_BOTTOM_FRONT_LEFT;
    case AudioChannel::kBottomFrontRight:
      return AV_CHAN_BOTTOM_FRONT_RIGHT;
    case AudioChannel::kUnknown:
      return AV_CHAN_NONE;
  }
  return AV_CHAN_NONE;
}

absl::StatusOr<AVChannelLayout> MakeLayout(
    int32_t channels, uint64_t mask,
    const std::array<AudioChannel, DecodedAudioBuffer::kMaxPlanes>* order =
        nullptr) {
  AVChannelLayout layout{};
  bool has_order = false;
  if (order != nullptr) {
    for (int32_t channel = 0; channel < channels; ++channel) {
      has_order = has_order || order->at(static_cast<size_t>(channel)) !=
                                   AudioChannel::kUnknown;
    }
  }
  if (has_order && mask == 0) {
    std::string description;
    for (int32_t channel = 0; channel < channels; ++channel) {
      const AVChannel id = ToAvChannel(order->at(static_cast<size_t>(channel)));
      if (id == AV_CHAN_NONE) {
        return absl::InvalidArgumentError(
            "Audio channel order contains an unknown channel");
      }
      std::array<char, 64> channel_name{};
      if (av_channel_name(channel_name.data(), channel_name.size(), id) < 0) {
        return absl::InvalidArgumentError(
            "Audio channel order contains an unknown channel");
      }
      if (!description.empty()) {
        description.push_back('+');
      }
      description.append(channel_name.data());
    }
    if (av_channel_layout_from_string(&layout, description.c_str()) < 0) {
      return absl::InvalidArgumentError("Audio channel order is unsupported");
    }
  } else if (mask != 0) {
    const int result = av_channel_layout_from_mask(&layout, mask);
    if (result < 0 || layout.nb_channels != channels) {
      av_channel_layout_uninit(&layout);
      return absl::InvalidArgumentError(
          "Audio channel mask does not match channel count");
    }
  } else {
    av_channel_layout_default(&layout, channels);
  }
  if (layout.nb_channels != channels) {
    av_channel_layout_uninit(&layout);
    return absl::InvalidArgumentError("Audio channel layout is unsupported");
  }
  return layout;
}

int FilterSize(AudioResamplerQuality quality) {
  switch (quality) {
    case AudioResamplerQuality::kLow:
      return 16;
    case AudioResamplerQuality::kMedium:
      return 32;
    case AudioResamplerQuality::kHigh:
      return 64;
  }
  return 64;
}

int PhaseShift(AudioResamplerQuality quality) {
  return quality == AudioResamplerQuality::kLow ? 6 : 10;
}

AudioChannel FromAvChannel(AVChannel channel) {
  switch (channel) {
    case AV_CHAN_FRONT_LEFT:
      return AudioChannel::kFrontLeft;
    case AV_CHAN_FRONT_RIGHT:
      return AudioChannel::kFrontRight;
    case AV_CHAN_FRONT_CENTER:
      return AudioChannel::kFrontCenter;
    case AV_CHAN_LOW_FREQUENCY:
      return AudioChannel::kLowFrequency;
    case AV_CHAN_BACK_LEFT:
      return AudioChannel::kBackLeft;
    case AV_CHAN_BACK_RIGHT:
      return AudioChannel::kBackRight;
    case AV_CHAN_FRONT_LEFT_OF_CENTER:
      return AudioChannel::kFrontLeftOfCenter;
    case AV_CHAN_FRONT_RIGHT_OF_CENTER:
      return AudioChannel::kFrontRightOfCenter;
    case AV_CHAN_BACK_CENTER:
      return AudioChannel::kBackCenter;
    case AV_CHAN_SIDE_LEFT:
      return AudioChannel::kSideLeft;
    case AV_CHAN_SIDE_RIGHT:
      return AudioChannel::kSideRight;
    case AV_CHAN_LOW_FREQUENCY_2:
      return AudioChannel::kLowFrequency2;
    default:
      return AudioChannel::kUnknown;
  }
}

}

struct AudioConverter::State {
  explicit State(AudioConversionConfig value)
      : config(value), rate_gain(RateGainConfig(value)) {}

  static AudioRateGainConfig RateGainConfig(
      const AudioConversionConfig& value) {
    AudioRateGainConfig rate_gain_config;
    rate_gain_config.volume = value.volume;
    rate_gain_config.muted = value.muted;
    rate_gain_config.preserves_pitch = value.preserves_pitch;
    rate_gain_config.minimum_audible_rate = value.minimum_audible_rate;
    rate_gain_config.maximum_audible_rate = value.maximum_audible_rate;
    rate_gain_config.gain_ramp_frames = value.gain_ramp_frames;
    return rate_gain_config;
  }

  AudioConversionConfig config;
  AudioRateGain rate_gain;
  SwrPtr resampler;
  std::optional<StereoDownmix> downmix;
  AVChannelLayout input_layout{};
  AVSampleFormat input_format = AV_SAMPLE_FMT_NONE;
  int32_t input_rate = 0;
  int32_t resampler_channels = 0;
  MediaTime time_anchor = MediaTime::Unknown();
  int64_t resampled_frames = 0;
  MediaTime next_time = MediaTime::Unknown();
};

AudioConverter::AudioConverter(AudioConversionConfig config)
    : state_(std::make_unique<State>(config)) {}

AudioConverter::~AudioConverter() {
  av_channel_layout_uninit(&state_->input_layout);
}

absl::StatusOr<std::unique_ptr<AudioConverter>> AudioConverter::Create(
    AudioConversionConfig config) {
  if (config.output_sample_rate <= 0 || config.output_channel_count <= 0 ||
      config.output_channel_count > 8 ||
      !AudioRateGain::Validate(State::RateGainConfig(config)).ok()) {
    return absl::InvalidArgumentError(
        "Audio conversion configuration is invalid");
  }
  if (config.downmix_mode == AudioDownmixMode::kStereo) {
    config.output_channel_count = 2;
    config.output_channel_mask = 0;
  }
  return std::unique_ptr<AudioConverter>(new AudioConverter(config));
}

absl::Status AudioConverter::ValidateInput(
    const DecodedAudioBuffer& input) const {
  const AVSampleFormat input_format = ToAvFormat(input.format);
  if (input.sample_rate <= 0 || input.channel_count <= 0 ||
      input.channel_count > kMaxAudioChannels || input.frame_count < 0 ||
      (input.frame_count > 0 && input_format == AV_SAMPLE_FMT_NONE)) {
    return absl::InvalidArgumentError("Decoded audio format is invalid");
  }
  if (state_->config.downmix_mode == AudioDownmixMode::kNone &&
      input.channel_count != state_->config.output_channel_count) {
    return absl::InvalidArgumentError(
        "Audio downmix is disabled for differing channel counts");
  }
  return absl::OkStatus();
}

absl::Status AudioConverter::ConfigureResampler(const DecodedAudioBuffer& input,
                                                uint64_t input_channel_mask) {
  const AVSampleFormat input_format = ToAvFormat(input.format);
  auto input_layout = MakeLayout(input.channel_count, input_channel_mask,
                                 &input.channel_layout);
  if (!input_layout.ok()) {
    return input_layout.status();
  }
  SwrContext* raw = nullptr;
  auto output_layout = MakeLayout(state_->config.output_channel_count,
                                  state_->config.output_channel_mask);
  if (!output_layout.ok()) {
    av_channel_layout_uninit(&*input_layout);
    return output_layout.status();
  }
  const bool downmix = state_->config.output_channel_count == 2 &&
                       input_layout->nb_channels > 2 &&
                       state_->config.downmix_mode != AudioDownmixMode::kNone;
  const int allocated = swr_alloc_set_opts2(
      &raw, downmix ? &*input_layout : &*output_layout, AV_SAMPLE_FMT_FLT,
      state_->config.output_sample_rate, &*input_layout, input_format,
      input.sample_rate, SWR_FLAG_RESAMPLE, nullptr);
  if (allocated < 0 || raw == nullptr) {
    av_channel_layout_uninit(&*output_layout);
    av_channel_layout_uninit(&*input_layout);
    return absl::InternalError("Could not allocate audio resampler");
  }
  SwrPtr replacement(raw);
  av_opt_set_int(replacement.get(), "filter_size",
                 FilterSize(state_->config.quality), 0);
  av_opt_set_int(replacement.get(), "phase_shift",
                 PhaseShift(state_->config.quality), 0);
  std::optional<StereoDownmix> replacement_downmix;
  if (downmix) {
    std::vector<AudioChannel> positions;
    positions.reserve(static_cast<size_t>(input_layout->nb_channels));
    for (int channel = 0; channel < input_layout->nb_channels; ++channel) {
      positions.push_back(FromAvChannel(
          av_channel_layout_channel_from_index(&*input_layout, channel)));
    }
    replacement_downmix.emplace(positions, DownmixLevelsOf(input));
  }
  av_channel_layout_uninit(&*output_layout);
  if (swr_init(replacement.get()) < 0) {
    av_channel_layout_uninit(&*input_layout);
    return absl::InvalidArgumentError("Could not initialise audio resampler");
  }
  state_->resampler = std::move(replacement);
  state_->downmix = std::move(replacement_downmix);
  state_->resampler_channels =
      downmix ? input_layout->nb_channels : state_->config.output_channel_count;
  av_channel_layout_uninit(&state_->input_layout);
  if (av_channel_layout_copy(&state_->input_layout, &*input_layout) < 0) {
    av_channel_layout_uninit(&*input_layout);
    return absl::InternalError("Could not retain input channel layout");
  }
  av_channel_layout_uninit(&*input_layout);
  state_->input_rate = input.sample_rate;
  state_->input_format = input_format;
  state_->time_anchor = input.presentation_time;
  state_->resampled_frames = 0;
  state_->next_time = input.presentation_time;
  return absl::OkStatus();
}

void AudioConverter::SetContentSpan(ConvertedAudio& output) {
  const AVRational samples{1, output.sample_rate};
  const AVRational microseconds{1, 1'000'000};
  const int64_t start =
      av_rescale_q(state_->resampled_frames, samples, microseconds);
  state_->resampled_frames += output.frame_count;
  const int64_t end =
      av_rescale_q(state_->resampled_frames, samples, microseconds);
  output.presentation_time = state_->next_time;
  output.content_duration = TimeDelta::FromMicroseconds(end - start);
  state_->next_time = state_->time_anchor + TimeDelta::FromMicroseconds(end);
}

void AudioConverter::PostProcess(ConvertedAudio& output, bool end_of_stream) {
  if (state_->downmix.has_value()) {
    std::vector<float> stereo(static_cast<size_t>(output.frame_count) * 2U);
    state_->downmix->Apply(output.samples, output.frame_count, stereo);
    output.samples = std::move(stereo);
  }
  const AudioCoverage coverage = state_->rate_gain.ProcessStream(
      output.samples, output.frame_count, output.channel_count,
      output.sample_rate, output.presentation_time, end_of_stream);
  if (coverage.duration > TimeDelta::Zero()) {
    output.presentation_time = coverage.start;
    output.content_duration = coverage.duration;
  }
}

absl::StatusOr<ConvertedAudio> AudioConverter::Convert(
    const DecodedAudioBuffer& input, uint64_t input_channel_mask) {
  auto validation = ValidateInput(input);
  if (!validation.ok()) {
    return validation;
  }
  const AVSampleFormat input_format = ToAvFormat(input.format);
  if (input.frame_count == 0) {
    return ConvertedAudio{.presentation_time = input.presentation_time,
                          .frame_count = 0,
                          .sample_rate = state_->config.output_sample_rate,
                          .channel_count = state_->config.output_channel_count,
                          .samples = {},
                          .content_duration = TimeDelta::Zero()};
  }
  auto input_layout = MakeLayout(input.channel_count, input_channel_mask,
                                 &input.channel_layout);
  if (!input_layout.ok()) {
    return input_layout.status();
  }
  if (state_->resampler == nullptr || state_->input_rate != input.sample_rate ||
      state_->input_format != input_format ||
      av_channel_layout_compare(&state_->input_layout, &*input_layout) != 0) {
    av_channel_layout_uninit(&*input_layout);
    auto status = ConfigureResampler(input, input_channel_mask);
    if (!status.ok()) {
      return status;
    }
    input_layout = MakeLayout(input.channel_count, input_channel_mask,
                              &input.channel_layout);
    if (!input_layout.ok()) {
      return input_layout.status();
    }
  }
  av_channel_layout_uninit(&*input_layout);
  if (state_->next_time.is_unknown() && !input.presentation_time.is_unknown()) {
    const int64_t delay =
        swr_get_delay(state_->resampler.get(), input.sample_rate);
    const int64_t delay_us =
        av_rescale_rnd(delay, 1'000'000, input.sample_rate, AV_ROUND_NEAR_INF);
    state_->next_time =
        input.presentation_time - TimeDelta::FromMicroseconds(delay_us);
    state_->time_anchor = state_->next_time;
    state_->resampled_frames = 0;
  }
  const int64_t delay =
      swr_get_delay(state_->resampler.get(), input.sample_rate);
  if (state_->next_time.is_finite() && input.presentation_time.is_finite()) {
    const int64_t delay_us =
        av_rescale_rnd(delay, 1'000'000, input.sample_rate, AV_ROUND_NEAR_INF);
    const MediaTime source_time =
        input.presentation_time - TimeDelta::FromMicroseconds(delay_us);
    const int64_t divergence =
        (source_time - state_->next_time).InMicroseconds();
    if (divergence > kTimelineSlackMicroseconds ||
        divergence < -kTimelineSlackMicroseconds) {
      state_->time_anchor = source_time;
      state_->next_time = source_time;
      state_->resampled_frames = 0;
    }
  }
  const int64_t capacity = av_rescale_rnd(delay + input.frame_count,
                                          state_->config.output_sample_rate,
                                          input.sample_rate, AV_ROUND_UP);
  if (capacity < 0 || capacity > std::numeric_limits<int32_t>::max()) {
    return absl::ResourceExhaustedError("Audio conversion buffer is too large");
  }
  ConvertedAudio output{.presentation_time = state_->next_time,
                        .frame_count = 0,
                        .sample_rate = state_->config.output_sample_rate,
                        .channel_count = state_->config.output_channel_count,
                        .samples = std::vector<float>(
                            static_cast<size_t>(capacity) *
                            static_cast<size_t>(state_->resampler_channels)),
                        .content_duration = TimeDelta::Zero()};
  std::array<const uint8_t*, DecodedAudioBuffer::kMaxPlanes> input_planes{};
  const bool planar = av_sample_fmt_is_planar(input_format) != 0;
  const size_t plane_count =
      planar ? static_cast<size_t>(input.channel_count) : 1U;
  for (size_t plane = 0; plane < plane_count; ++plane) {
    if (input.planes.at(plane) == nullptr) {
      return absl::InvalidArgumentError("Decoded audio plane is missing");
    }
    input_planes.at(plane) = input.planes.at(plane);
  }
  std::array<uint8_t*, 1> output_planes = {
      reinterpret_cast<uint8_t*>(output.samples.data())};
  const int converted = swr_convert(
      state_->resampler.get(), output_planes.data(), static_cast<int>(capacity),
      input_planes.data(), input.frame_count);
  if (converted < 0) {
    return absl::InternalError("Audio resampling failed");
  }
  output.frame_count = converted;
  output.samples.resize(static_cast<size_t>(converted) *
                        static_cast<size_t>(state_->resampler_channels));
  SetContentSpan(output);
  PostProcess(output, false);
  return output;
}

absl::StatusOr<ConvertedAudio> AudioConverter::Drain() {
  ConvertedAudio output{.presentation_time = state_->next_time,
                        .frame_count = 0,
                        .sample_rate = state_->config.output_sample_rate,
                        .channel_count = state_->config.output_channel_count,
                        .samples = {},
                        .content_duration = TimeDelta::Zero()};
  if (state_->resampler == nullptr) {
    return output;
  }
  const int64_t delay =
      swr_get_delay(state_->resampler.get(), state_->config.output_sample_rate);
  if (delay > std::numeric_limits<int32_t>::max()) {
    return absl::ResourceExhaustedError("Audio drain buffer is too large");
  }
  if (delay > 0) {
    output.samples.resize(static_cast<size_t>(delay) *
                          static_cast<size_t>(state_->resampler_channels));
    std::array<uint8_t*, 1> output_planes = {
        {reinterpret_cast<uint8_t*>(output.samples.data())}};
    const int converted =
        swr_convert(state_->resampler.get(), output_planes.data(),
                    static_cast<int>(delay), nullptr, 0);
    if (converted < 0) {
      return absl::InternalError("Audio resampler drain failed");
    }
    output.frame_count = converted;
    output.samples.resize(static_cast<size_t>(converted) *
                          static_cast<size_t>(state_->resampler_channels));
  }
  if (output.frame_count == 0 && !state_->rate_gain.HoldsAudio()) {
    return output;
  }
  SetContentSpan(output);
  PostProcess(output, true);
  return output;
}

absl::Status AudioConverter::SetVolume(float volume) {
  return state_->rate_gain.SetVolume(volume);
}

void AudioConverter::SetMuted(bool muted) { state_->rate_gain.SetMuted(muted); }

absl::Status AudioConverter::SetTimeStretchRatio(double ratio) {
  return state_->rate_gain.SetTimeStretchRatio(ratio);
}

void AudioConverter::SetPreservesPitch(bool preserves_pitch) {
  state_->rate_gain.SetPreservesPitch(preserves_pitch);
}

absl::Status AudioConverter::SetDisplayResampleRatio(double ratio) {
  return state_->rate_gain.SetDisplayResampleRatio(ratio);
}

void AudioConverter::Reset() {
  if (state_->resampler != nullptr) {
    swr_close(state_->resampler.get());
    swr_init(state_->resampler.get());
  }
  state_->next_time = MediaTime::Unknown();
  state_->time_anchor = MediaTime::Unknown();
  state_->resampled_frames = 0;
  state_->rate_gain.Reset();
}

}
