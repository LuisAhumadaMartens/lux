#ifndef PENUMBRA_REFERENCE_PLAYER_PORTABLE_AUDIO_CONVERTER_H_
#define PENUMBRA_REFERENCE_PLAYER_PORTABLE_AUDIO_CONVERTER_H_

#include <cstdint>
#include <map>
#include <memory>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/reference_player/audio_channel_mixer.h"
#include "penumbra/reference_player/audio_converter_provider.h"
#include "penumbra/reference_player/audio_rate_gain.h"

namespace penumbra {

enum class PortableDownmixMode : uint8_t {
  kAuto,
  kStereo,
  kNone,
};

struct PortableAudioConverterConfig {
  int32_t output_channel_count = 2;
  PortableDownmixMode downmix_mode = PortableDownmixMode::kAuto;
  AudioRateGainConfig rate_gain;
};

struct PortableConvertedAudio {
  MediaTime presentation_time = MediaTime::Unknown();
  int32_t frame_count = 0;
  int32_t sample_rate = 0;
  int32_t channel_count = 0;
  std::vector<float> samples;
};

class PortableAudioConverter final {
 public:
  static absl::StatusOr<std::unique_ptr<PortableAudioConverter>> Create(
      PortableAudioConverterConfig config);

  PortableAudioConverter(const PortableAudioConverter&) = delete;
  PortableAudioConverter& operator=(const PortableAudioConverter&) = delete;
  ~PortableAudioConverter() = default;

  absl::StatusOr<PortableConvertedAudio> Convert(
      const DecodedAudioBuffer& input, uint64_t channel_mask);
  absl::Status SetVolume(float volume);
  void SetMuted(bool muted);
  absl::Status SetTimeStretchRatio(double ratio);
  void SetPreservesPitch(bool preserves_pitch);
  absl::Status SetDisplayResampleRatio(double ratio);
  void Reset();

  [[nodiscard]] int32_t OutputChannelCount() const {
    return config_.output_channel_count;
  }

 private:
  explicit PortableAudioConverter(PortableAudioConverterConfig config);

  static absl::Status Interleave(const DecodedAudioBuffer& input,
                                 std::vector<float>& samples);

  PortableAudioConverterConfig config_;
  AudioRateGain rate_gain_;
  MediaTime time_anchor_ = MediaTime::Unknown();
  int64_t total_output_frames_ = 0;
};

class PortableAudioConverterProvider : public ReferenceAudioConverterProvider {
 public:
  absl::StatusOr<std::vector<float>> ConvertAudio(
      const StreamConfig& stream, const DecodedAudioBuffer& buffer) override;
  absl::Status SetAudioVolume(double volume) override;
  absl::Status SetAudioRate(double rate) override;
  absl::Status SetAudioPreservesPitch(bool preserves_pitch) override;
  absl::Status ConfigureAudioRateRange(double minimum_rate,
                                       double maximum_rate) override;
  void ResetAudioConverters() override;

 protected:
  void ClearAudioConverters() { converters_.clear(); }

 private:
  std::map<uint32_t, std::unique_ptr<PortableAudioConverter>> converters_;
  double volume_ = 1.0;
  double rate_ = 1.0;
  bool preserves_pitch_ = true;
  double minimum_audible_rate_ = 0.25;
  double maximum_audible_rate_ = 4.0;
};

}

#endif
