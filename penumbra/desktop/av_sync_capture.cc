#include "penumbra/desktop/av_sync_capture.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <optional>
#include <ratio>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "penumbra/interface/media_time.h"

namespace penumbra::desktop {

AvSyncCapture::AvSyncCapture(double playback_rate)
    : start_(std::chrono::steady_clock::now()), playback_rate_(playback_rate) {}

MediaTime AvSyncCapture::PlaybackMediaTime(
    std::chrono::microseconds elapsed) const {
  const double media_us = static_cast<double>(elapsed.count()) * playback_rate_;
  if (media_us >= static_cast<double>(std::numeric_limits<int64_t>::max())) {
    return MediaTime::Infinite();
  }
  return MediaTime::FromMicroseconds(static_cast<int64_t>(media_us));
}

void AvSyncCapture::SetPlayerMediaTime(MediaTime time) {
  if (time.is_finite()) {
    player_media_time_us_.store(time.InMicroseconds(),
                                std::memory_order_release);
  }
}

std::optional<MediaTime> AvSyncCapture::PlayerMediaTime() const {
  const int64_t value = player_media_time_us_.load(std::memory_order_acquire);
  if (value == kNoPlayerMediaTime) {
    return std::nullopt;
  }
  return MediaTime::FromMicroseconds(value);
}

std::optional<MediaTime> AvSyncCapture::AudioStartMediaTime(
    double capture_ms) const {
  const int64_t first_us =
      first_audio_capture_us_.load(std::memory_order_acquire);
  if (first_us == kNoAudioCapture) {
    return std::nullopt;
  }
  const double elapsed_us =
      std::max((capture_ms * 1000.0) - static_cast<double>(first_us), 0.0);
  return PlaybackMediaTime(
      std::chrono::microseconds(static_cast<int64_t>(elapsed_us)));
}

double AvSyncCapture::CaptureTimeMilliseconds() const {
  return std::chrono::duration<double, std::milli>(
             std::chrono::steady_clock::now() - start_)
      .count();
}

void AvSyncCapture::RecordVideo(MediaTime media_time,
                                std::span<const uint8_t> rgba, int32_t width,
                                int32_t height, double present_ms) {
  if (media_time.is_unknown() || width <= 0 || height <= 0 || rgba.empty()) {
    return;
  }
  const size_t pixels =
      std::min(rgba.size() / 4,
               static_cast<size_t>(width) * static_cast<size_t>(height));
  if (pixels == 0) {
    return;
  }
  double sum = 0;
  for (size_t index = 0; index < pixels; ++index) {
    const size_t offset = index * 4;
    sum += (0.2126 * rgba[offset]) + (0.7152 * rgba[offset + 1]) +
           (0.0722 * rgba[offset + 2]);
  }
  const double luma = sum / (static_cast<double>(pixels) * 255.0);
  const std::scoped_lock lock(mutex_);
  video_.push_back({.media_time_us = media_time.InMicroseconds(),
                    .present_ms = present_ms,
                    .luma = luma});
}

void AvSyncCapture::RecordAudio(int64_t sample_position,
                                std::span<const float> samples,
                                int32_t channels, double capture_ms) {
  if (samples.empty() || channels <= 0) {
    return;
  }
  double sum = 0;
  for (const float sample : samples) {
    const double value = std::clamp(static_cast<double>(sample), -1.0, 1.0);
    sum += value * value;
  }
  const double level = std::sqrt(sum / static_cast<double>(samples.size()));
  const std::scoped_lock lock(mutex_);
  if (audio_.empty()) {
    first_audio_capture_us_.store(std::llround(capture_ms * 1000.0),
                                  std::memory_order_release);
  }
  audio_.push_back({.sample_position = sample_position,
                    .capture_ms = capture_ms,
                    .level = level});
}

void AvSyncCapture::RecordPresenterIteration(double oversleep_ms) {
  const std::scoped_lock lock(timing_mutex_);
  oversleeps_ms_.push_back(std::max(oversleep_ms, 0.0));
}

void AvSyncCapture::RecordPresenterCost(double cost_ms) {
  const std::scoped_lock lock(timing_mutex_);
  present_costs_ms_.push_back(std::max(cost_ms, 0.0));
}

namespace {

void Summarise(std::vector<double> values, double& p95, double& maximum) {
  if (values.empty()) {
    return;
  }
  std::ranges::sort(values);
  const size_t rank = (values.size() * 95 + 99) / 100;
  p95 = values[rank - 1];
  maximum = values.back();
}

}

AvSyncPresenterTiming AvSyncCapture::PresenterTiming() const {
  std::vector<double> oversleeps;
  std::vector<double> costs;
  {
    const std::scoped_lock lock(timing_mutex_);
    oversleeps = oversleeps_ms_;
    costs = present_costs_ms_;
  }
  AvSyncPresenterTiming timing;
  timing.iterations = oversleeps.size();
  timing.presented = costs.size();
  Summarise(std::move(oversleeps), timing.oversleep_p95_ms,
            timing.oversleep_max_ms);
  Summarise(std::move(costs), timing.present_cost_p95_ms,
            timing.present_cost_max_ms);
  return timing;
}

std::vector<AvSyncVideoObservation> AvSyncCapture::Video() const {
  const std::scoped_lock lock(mutex_);
  return video_;
}

std::vector<AvSyncAudioObservation> AvSyncCapture::Audio() const {
  const std::scoped_lock lock(mutex_);
  return audio_;
}

int32_t AvSyncCapture::SampleRate() const {
  const std::scoped_lock lock(mutex_);
  return sample_rate_;
}

void AvSyncCapture::SetSampleRate(int32_t sample_rate) {
  const std::scoped_lock lock(mutex_);
  sample_rate_ = sample_rate;
}

void AvSyncCapture::SetFailure(std::string failure) {
  const std::scoped_lock lock(mutex_);
  failure_ = std::move(failure);
}

std::string AvSyncCapture::Failure() const {
  const std::scoped_lock lock(mutex_);
  return failure_;
}

}
