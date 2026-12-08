#ifndef PENUMBRA_REFERENCE_PLAYER_AUDIO_CONTINUITY_H_
#define PENUMBRA_REFERENCE_PLAYER_AUDIO_CONTINUITY_H_

#include <cstddef>
#include <cstdint>

#include "penumbra/interface/media_time.h"

namespace penumbra {

struct AudioContinuityPlan {
  size_t silence_frames = 0;
  size_t skip_frames = 0;
};

class AudioContinuity final {
 public:
  static constexpr int64_t kToleranceMicroseconds = 10'000;
  static constexpr int64_t kMaxCorrectionMicroseconds = 2'000'000;

  void Reset(MediaTime expected_start) noexcept;

  [[nodiscard]] AudioContinuityPlan Plan(MediaTime start,
                                         int64_t duration_microseconds,
                                         size_t frames,
                                         double microseconds_per_frame,
                                         size_t max_silence_frames) noexcept;

  [[nodiscard]] MediaTime ExpectedStart() const noexcept { return expected_; }
  [[nodiscard]] uint64_t SilenceFrames() const noexcept {
    return silence_frames_;
  }
  [[nodiscard]] uint64_t SkippedFrames() const noexcept {
    return skipped_frames_;
  }
  [[nodiscard]] uint64_t Discontinuities() const noexcept {
    return discontinuities_;
  }

 private:
  MediaTime expected_ = MediaTime::Unknown();
  bool exact_start_ = false;
  uint64_t silence_frames_ = 0;
  uint64_t skipped_frames_ = 0;
  uint64_t discontinuities_ = 0;
};

}

#endif
