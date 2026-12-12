#ifndef PENUMBRA_DESKTOP_AV_SYNC_CAPTURE_H_
#define PENUMBRA_DESKTOP_AV_SYNC_CAPTURE_H_

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "penumbra/interface/media_time.h"

namespace penumbra::desktop {

struct AvSyncVideoObservation {
  int64_t media_time_us = 0;
  double present_ms = 0;
  double luma = 0;
};

struct AvSyncAudioObservation {
  int64_t sample_position = 0;
  double capture_ms = 0;
  double level = 0;
};

struct AvSyncPresenterTiming {
  size_t iterations = 0;
  size_t presented = 0;
  double oversleep_p95_ms = 0;
  double oversleep_max_ms = 0;
  double present_cost_p95_ms = 0;
  double present_cost_max_ms = 0;
};

class AvSyncCapture final {
 public:
  explicit AvSyncCapture(double playback_rate = 1.0);

  void RecordVideo(MediaTime media_time, std::span<const uint8_t> rgba,
                   int32_t width, int32_t height, double present_ms);
  void RecordAudio(int64_t sample_position, std::span<const float> samples,
                   int32_t channels, double capture_ms);
  void RecordPresenterIteration(double oversleep_ms);
  void RecordPresenterCost(double cost_ms);
  [[nodiscard]] AvSyncPresenterTiming PresenterTiming() const;
  [[nodiscard]] double CaptureTimeMilliseconds() const;
  [[nodiscard]] MediaTime PlaybackMediaTime(
      std::chrono::microseconds elapsed) const;
  [[nodiscard]] std::optional<MediaTime> AudioStartMediaTime(
      double capture_ms) const;
  void SetPlayerMediaTime(MediaTime time);
  [[nodiscard]] std::optional<MediaTime> PlayerMediaTime() const;
  [[nodiscard]] std::vector<AvSyncVideoObservation> Video() const;
  [[nodiscard]] std::vector<AvSyncAudioObservation> Audio() const;
  [[nodiscard]] int32_t SampleRate() const;
  void SetSampleRate(int32_t sample_rate);
  void SetFailure(std::string failure);
  [[nodiscard]] std::string Failure() const;

 private:
  static constexpr int64_t kNoPlayerMediaTime =
      std::numeric_limits<int64_t>::min();
  static constexpr int64_t kNoAudioCapture =
      std::numeric_limits<int64_t>::min();

  std::chrono::steady_clock::time_point start_;
  double playback_rate_;
  std::atomic<int64_t> player_media_time_us_{kNoPlayerMediaTime};
  std::atomic<int64_t> first_audio_capture_us_{kNoAudioCapture};
  mutable std::mutex mutex_;
  std::vector<AvSyncVideoObservation> video_;
  std::vector<AvSyncAudioObservation> audio_;
  int32_t sample_rate_ = 0;
  std::string failure_;
  mutable std::mutex timing_mutex_;
  std::vector<double> oversleeps_ms_;
  std::vector<double> present_costs_ms_;
};

}

#endif
