#ifndef PENUMBRA_REFERENCE_PLAYER_AUDIO_RATE_GAIN_H_
#define PENUMBRA_REFERENCE_PLAYER_AUDIO_RATE_GAIN_H_

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#include "absl/status/status.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/reference_player/time_stretcher.h"

namespace penumbra {

struct AudioRateGainConfig {
  float volume = 1.0F;
  bool muted = false;
  bool preserves_pitch = true;
  double minimum_audible_rate = 0.25;
  double maximum_audible_rate = 4.0;
  int32_t gain_ramp_frames = 128;
};

struct AudioCoverage {
  MediaTime start = MediaTime::Unknown();
  TimeDelta duration = TimeDelta::Zero();
};

class AudioRateGain final {
 public:
  static constexpr int32_t kMaxChannels = 8;

  static absl::Status Validate(const AudioRateGainConfig& config);

  explicit AudioRateGain(AudioRateGainConfig config);

  absl::Status SetVolume(float volume);
  void SetMuted(bool muted);
  absl::Status SetTimeStretchRatio(double ratio);
  void SetPreservesPitch(bool preserves_pitch);
  absl::Status SetDisplayResampleRatio(double ratio);
  void Reset();

  void Process(std::vector<float>& samples, int32_t& frame_count,
               int32_t channel_count, int32_t sample_rate);

  AudioCoverage ProcessStream(std::vector<float>& samples, int32_t& frame_count,
                              int32_t channel_count, int32_t sample_rate,
                              MediaTime input_time, bool end_of_stream);

  [[nodiscard]] bool HoldsAudio() const;
  [[nodiscard]] const AudioRateGainConfig& Config() const { return config_; }
  [[nodiscard]] double TimeStretchRatio() const { return time_stretch_ratio_; }

 private:
  void ApplyRate(std::vector<float>& samples, int32_t& frame_count,
                 int32_t channel_count, int32_t sample_rate) const;
  AudioCoverage ApplyStreamRate(std::vector<float>& samples,
                                int32_t& frame_count, int32_t channel_count,
                                int32_t sample_rate, MediaTime input_time,
                                bool end_of_stream);
  void ApplyGain(std::vector<float>& samples, int32_t frame_count,
                 int32_t channel_count);
  void ApplyGainRamp(std::vector<float>& samples, int32_t frame_count,
                     int32_t channel_count);
  void SmoothBoundary(std::vector<float>& samples, int32_t frame_count,
                      int32_t channel_count);

  AudioRateGainConfig config_;
  double time_stretch_ratio_ = 1.0;
  double display_resample_ratio_ = 1.0;
  float current_gain_;
  float target_gain_;
  int32_t ramp_remaining_ = 0;
  std::array<float, kMaxChannels> last_output_samples_{};
  bool has_last_output_ = false;
  bool boundary_smoothing_pending_ = false;
  std::unique_ptr<TimeStretcher> stretcher_;
  int32_t stretcher_rate_ = 0;
  int32_t stretcher_channels_ = 0;
};

}

#endif
