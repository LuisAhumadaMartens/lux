#include "penumbra/reference_player/audio_rate_gain.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/reference_player/time_stretcher.h"

namespace penumbra {
namespace {

int32_t BestWsolaCandidate(const std::vector<float>& input,
                           const std::vector<float>& output,
                           int32_t output_frames, int32_t overlap,
                           int32_t channel_count, int32_t expected,
                           int32_t search, int32_t maximum_candidate) {
  const int32_t first_candidate =
      std::clamp(expected - search, 0, maximum_candidate);
  const int32_t last_candidate =
      std::clamp(expected + search, first_candidate, maximum_candidate);
  int32_t best_candidate = first_candidate;
  double best_score = -std::numeric_limits<double>::infinity();
  for (int32_t candidate = first_candidate; candidate <= last_candidate;
       ++candidate) {
    double score = 0.0;
    for (int32_t frame = 0; frame < overlap; ++frame) {
      const size_t output_base =
          static_cast<size_t>(output_frames - overlap + frame) *
          static_cast<size_t>(channel_count);
      const size_t input_base = static_cast<size_t>(candidate + frame) *
                                static_cast<size_t>(channel_count);
      for (int32_t channel = 0; channel < channel_count; ++channel) {
        const auto channel_index = static_cast<size_t>(channel);
        score += static_cast<double>(output.at(output_base + channel_index)) *
                 input.at(input_base + channel_index);
      }
    }
    if (score > best_score) {
      best_score = score;
      best_candidate = candidate;
    }
  }
  return best_candidate;
}

void CrossfadeWsola(std::vector<float>& input, std::vector<float>& output,
                    int32_t output_frames, int32_t crossfade,
                    int32_t channel_count, int32_t candidate, int32_t overlap) {
  for (int32_t frame = 0; frame < crossfade; ++frame) {
    const float incoming_weight =
        static_cast<float>(frame + 1) / static_cast<float>(overlap + 1);
    const float outgoing_weight = 1.0F - incoming_weight;
    const size_t output_base =
        static_cast<size_t>(output_frames - overlap + frame) *
        static_cast<size_t>(channel_count);
    const size_t input_base = static_cast<size_t>(candidate + frame) *
                              static_cast<size_t>(channel_count);
    for (int32_t channel = 0; channel < channel_count; ++channel) {
      const auto channel_index = static_cast<size_t>(channel);
      output.at(output_base + channel_index) =
          (output.at(output_base + channel_index) * outgoing_weight) +
          (input.at(input_base + channel_index) * incoming_weight);
    }
  }
}

void AppendWsolaFrames(const std::vector<float>& input,
                       std::vector<float>& output, int32_t append,
                       int32_t candidate, int32_t overlap,
                       int32_t channel_count) {
  const int32_t input_start = candidate + overlap;
  for (int32_t frame = 0; frame < append; ++frame) {
    const size_t input_base = static_cast<size_t>(input_start + frame) *
                              static_cast<size_t>(channel_count);
    output.insert(
        output.end(), input.begin() + static_cast<ptrdiff_t>(input_base),
        input.begin() + static_cast<ptrdiff_t>(input_base + channel_count));
  }
}

void ApplyWsola(std::vector<float>& samples, int32_t& frame_count,
                int32_t channel_count, int32_t sample_rate, double rate) {
  if (rate == 1.0 || frame_count < 64) {
    return;
  }
  const int32_t window =
      std::min(frame_count, std::max(64, (sample_rate / 50) & ~int32_t{1}));
  const int32_t overlap = window / 2;
  const int32_t hop = window - overlap;
  const auto target_frames = static_cast<int32_t>(
      std::llround(static_cast<double>(frame_count) / rate));
  if (target_frames <= 0) {
    samples.clear();
    frame_count = 0;
    return;
  }
  const int32_t search = std::max(1, sample_rate / 200);
  std::vector<float> stretched;
  stretched.reserve(static_cast<size_t>(target_frames) *
                    static_cast<size_t>(channel_count));
  const int32_t initial = std::min(window, target_frames);
  stretched.insert(
      stretched.end(), samples.begin(),
      samples.begin() + static_cast<ptrdiff_t>(initial) * channel_count);
  int32_t output_frames = initial;
  while (output_frames < target_frames) {
    const auto expected = static_cast<int32_t>(
        std::llround(static_cast<double>(output_frames - overlap) * rate));
    const int32_t maximum_candidate = frame_count - window;
    const int32_t best_candidate =
        BestWsolaCandidate(samples, stretched, output_frames, overlap,
                           channel_count, expected, search, maximum_candidate);
    const int32_t crossfade =
        std::min(overlap, target_frames - (output_frames - overlap));
    CrossfadeWsola(samples, stretched, output_frames, crossfade, channel_count,
                   best_candidate, overlap);
    const int32_t append = std::min(hop, target_frames - output_frames);
    AppendWsolaFrames(samples, stretched, append, best_candidate, overlap,
                      channel_count);
    output_frames += append;
    if (append == 0) {
      break;
    }
  }
  stretched.resize(static_cast<size_t>(target_frames) *
                   static_cast<size_t>(channel_count));
  samples = std::move(stretched);
  frame_count = target_frames;
}

void ApplyResampling(std::vector<float>& samples, int32_t& frame_count,
                     int32_t channel_count, double rate) {
  if (rate == 1.0 || frame_count == 0) {
    return;
  }
  const auto target_frames = static_cast<int32_t>(
      std::llround(static_cast<double>(frame_count) / rate));
  if (target_frames <= 0) {
    samples.clear();
    frame_count = 0;
    return;
  }
  std::vector<float> resampled(static_cast<size_t>(target_frames) *
                               static_cast<size_t>(channel_count));
  for (int32_t frame = 0; frame < target_frames; ++frame) {
    const double source_position = static_cast<double>(frame) * rate;
    const auto source_frame =
        std::min(static_cast<int32_t>(source_position), frame_count - 1);
    const int32_t next_frame = std::min(source_frame + 1, frame_count - 1);
    const auto fraction =
        static_cast<float>(source_position - static_cast<double>(source_frame));
    for (int32_t channel = 0; channel < channel_count; ++channel) {
      const size_t destination =
          (static_cast<size_t>(frame) * static_cast<size_t>(channel_count)) +
          static_cast<size_t>(channel);
      const size_t first = (static_cast<size_t>(source_frame) *
                            static_cast<size_t>(channel_count)) +
                           static_cast<size_t>(channel);
      const size_t second = (static_cast<size_t>(next_frame) *
                             static_cast<size_t>(channel_count)) +
                            static_cast<size_t>(channel);
      resampled.at(destination) =
          samples.at(first) +
          ((samples.at(second) - samples.at(first)) * fraction);
    }
  }
  samples = std::move(resampled);
  frame_count = target_frames;
}

}

absl::Status AudioRateGain::Validate(const AudioRateGainConfig& config) {
  if (!std::isfinite(config.volume) || config.volume < 0.0F ||
      config.volume > 1.0F || config.gain_ramp_frames < 0 ||
      !std::isfinite(config.minimum_audible_rate) ||
      !std::isfinite(config.maximum_audible_rate) ||
      config.minimum_audible_rate < 0.25 || config.maximum_audible_rate > 4.0 ||
      config.minimum_audible_rate > config.maximum_audible_rate) {
    return absl::InvalidArgumentError(
        "Audio conversion configuration is invalid");
  }
  return absl::OkStatus();
}

AudioRateGain::AudioRateGain(AudioRateGainConfig config)
    : config_(config),
      current_gain_(config.muted ? 0.0F : config.volume),
      target_gain_(current_gain_) {}

absl::Status AudioRateGain::SetVolume(float volume) {
  if (!std::isfinite(volume) || volume < 0.0F || volume > 1.0F) {
    return absl::InvalidArgumentError(
        "Audio volume must be in the range 0 to 1");
  }
  config_.volume = volume;
  return absl::OkStatus();
}

void AudioRateGain::SetMuted(bool muted) { config_.muted = muted; }

absl::Status AudioRateGain::SetTimeStretchRatio(double ratio) {
  if (!std::isfinite(ratio) || ratio < 0.0) {
    return absl::InvalidArgumentError("Audio playback rate is invalid");
  }
  boundary_smoothing_pending_ = ratio != time_stretch_ratio_;
  time_stretch_ratio_ = ratio;
  return absl::OkStatus();
}

void AudioRateGain::SetPreservesPitch(bool preserves_pitch) {
  boundary_smoothing_pending_ = preserves_pitch != config_.preserves_pitch;
  config_.preserves_pitch = preserves_pitch;
}

absl::Status AudioRateGain::SetDisplayResampleRatio(double ratio) {
  if (!std::isfinite(ratio) || ratio <= 0.0) {
    return absl::InvalidArgumentError("Display resample ratio is invalid");
  }
  boundary_smoothing_pending_ = ratio != display_resample_ratio_;
  display_resample_ratio_ = ratio;
  return absl::OkStatus();
}

void AudioRateGain::Reset() {
  current_gain_ = config_.muted ? 0.0F : config_.volume;
  target_gain_ = current_gain_;
  ramp_remaining_ = 0;
  last_output_samples_.fill(0.0F);
  has_last_output_ = false;
  boundary_smoothing_pending_ = false;
  if (stretcher_ != nullptr) {
    stretcher_->Reset();
  }
}

bool AudioRateGain::HoldsAudio() const {
  return stretcher_ != nullptr && stretcher_->Active();
}

void AudioRateGain::Process(std::vector<float>& samples, int32_t& frame_count,
                            int32_t channel_count, int32_t sample_rate) {
  ApplyRate(samples, frame_count, channel_count, sample_rate);
  ApplyGain(samples, frame_count, channel_count);
}

void AudioRateGain::ApplyRate(std::vector<float>& samples, int32_t& frame_count,
                              int32_t channel_count,
                              int32_t sample_rate) const {
  if (time_stretch_ratio_ < config_.minimum_audible_rate ||
      time_stretch_ratio_ > config_.maximum_audible_rate) {
    return;
  }
  if (config_.preserves_pitch) {
    ApplyWsola(samples, frame_count, channel_count, sample_rate,
               time_stretch_ratio_);
    ApplyResampling(samples, frame_count, channel_count,
                    display_resample_ratio_);
  } else {
    ApplyResampling(samples, frame_count, channel_count,
                    time_stretch_ratio_ * display_resample_ratio_);
  }
}

AudioCoverage AudioRateGain::ProcessStream(
    std::vector<float>& samples, int32_t& frame_count, int32_t channel_count,
    int32_t sample_rate, MediaTime input_time, bool end_of_stream) {
  const AudioCoverage coverage =
      ApplyStreamRate(samples, frame_count, channel_count, sample_rate,
                      input_time, end_of_stream);
  ApplyGain(samples, frame_count, channel_count);
  return coverage;
}

AudioCoverage AudioRateGain::ApplyStreamRate(
    std::vector<float>& samples, int32_t& frame_count, int32_t channel_count,
    int32_t sample_rate, MediaTime input_time, bool end_of_stream) {
  AudioCoverage coverage;
  const bool audible = time_stretch_ratio_ >= config_.minimum_audible_rate &&
                       time_stretch_ratio_ <= config_.maximum_audible_rate;
  const bool stretching =
      config_.preserves_pitch && audible && time_stretch_ratio_ != 1.0;
  if (stretching || HoldsAudio()) {
    if (stretcher_ == nullptr || stretcher_rate_ != sample_rate ||
        stretcher_channels_ != channel_count) {
      stretcher_ = std::make_unique<TimeStretcher>(sample_rate, channel_count);
      stretcher_rate_ = sample_rate;
      stretcher_channels_ = channel_count;
    }
    stretcher_->SetRate(time_stretch_ratio_);
    stretcher_->Push(samples, input_time);
    StretchedBlock block;
    if (!stretching) {
      block = stretcher_->Finish(StretchFinish::kContinueRaw);
    } else if (end_of_stream) {
      block = stretcher_->Finish(StretchFinish::kZeroPad);
    } else {
      block = stretcher_->Pull();
    }
    samples = std::move(block.samples);
    frame_count = static_cast<int32_t>(samples.size() /
                                       static_cast<size_t>(channel_count));
    coverage.start = block.content_start;
    coverage.duration = block.content_duration;
  }
  if (config_.preserves_pitch && audible) {
    ApplyResampling(samples, frame_count, channel_count,
                    display_resample_ratio_);
  } else if (audible) {
    ApplyResampling(samples, frame_count, channel_count,
                    time_stretch_ratio_ * display_resample_ratio_);
  }
  return coverage;
}

void AudioRateGain::ApplyGain(std::vector<float>& samples, int32_t frame_count,
                              int32_t channel_count) {
  const bool outside_preserved_range =
      (time_stretch_ratio_ < config_.minimum_audible_rate ||
       time_stretch_ratio_ > config_.maximum_audible_rate);
  target_gain_ =
      config_.muted || outside_preserved_range ? 0.0F : config_.volume;
  if (ramp_remaining_ == 0 && current_gain_ != target_gain_) {
    ramp_remaining_ = config_.gain_ramp_frames;
    if (ramp_remaining_ == 0) {
      current_gain_ = target_gain_;
    }
  }
  ApplyGainRamp(samples, frame_count, channel_count);
  SmoothBoundary(samples, frame_count, channel_count);
}

void AudioRateGain::ApplyGainRamp(std::vector<float>& samples,
                                  int32_t frame_count, int32_t channel_count) {
  for (int32_t frame = 0; frame < frame_count; ++frame) {
    if (ramp_remaining_ > 0) {
      current_gain_ +=
          (target_gain_ - current_gain_) / static_cast<float>(ramp_remaining_);
      --ramp_remaining_;
    }
    for (int32_t channel = 0; channel < channel_count; ++channel) {
      const size_t index =
          (static_cast<size_t>(frame) * static_cast<size_t>(channel_count)) +
          static_cast<size_t>(channel);
      samples.at(index) *= current_gain_;
    }
  }
}

void AudioRateGain::SmoothBoundary(std::vector<float>& samples,
                                   int32_t frame_count, int32_t channel_count) {
  if (frame_count <= 0) {
    return;
  }
  if (has_last_output_ && boundary_smoothing_pending_) {
    const int32_t ramp_frames = std::min(128, frame_count);
    for (int32_t channel = 0; channel < channel_count; ++channel) {
      const auto channel_index = static_cast<size_t>(channel);
      const float correction =
          last_output_samples_.at(channel_index) - samples.at(channel_index);
      for (int32_t frame = 0; frame < ramp_frames; ++frame) {
        const float weight = 1.0F - (static_cast<float>(frame) /
                                     static_cast<float>(ramp_frames));
        const size_t index =
            (static_cast<size_t>(frame) * static_cast<size_t>(channel_count)) +
            channel_index;
        samples.at(index) += correction * weight;
      }
    }
  }
  for (int32_t channel = 0; channel < channel_count; ++channel) {
    const size_t index = (static_cast<size_t>(frame_count - 1) *
                          static_cast<size_t>(channel_count)) +
                         static_cast<size_t>(channel);
    last_output_samples_.at(static_cast<size_t>(channel)) = samples.at(index);
  }
  has_last_output_ = true;
  boundary_smoothing_pending_ = false;
}

}
