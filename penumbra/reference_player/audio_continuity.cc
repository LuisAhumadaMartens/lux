#include "penumbra/reference_player/audio_continuity.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

#include "penumbra/interface/media_time.h"

namespace penumbra {
namespace {

size_t FramesFor(int64_t microseconds, double microseconds_per_frame,
                 size_t limit) {
  const double frames =
      std::round(static_cast<double>(microseconds) / microseconds_per_frame);
  if (!(frames > 0.0)) {
    return 0;
  }
  if (frames >= static_cast<double>(limit)) {
    return limit;
  }
  return static_cast<size_t>(frames);
}

}

void AudioContinuity::Reset(MediaTime expected_start) noexcept {
  expected_ =
      expected_start.is_finite() ? expected_start : MediaTime::Unknown();
  exact_start_ = expected_.is_finite();
}

AudioContinuityPlan AudioContinuity::Plan(MediaTime start,
                                          int64_t duration_microseconds,
                                          size_t frames,
                                          double microseconds_per_frame,
                                          size_t max_silence_frames) noexcept {
  AudioContinuityPlan plan;
  if (!start.is_finite() || duration_microseconds <= 0) {
    return plan;
  }
  const MediaTime end =
      start + TimeDelta::FromMicroseconds(duration_microseconds);
  if (!expected_.is_finite() || frames == 0 ||
      !std::isfinite(microseconds_per_frame) || microseconds_per_frame <= 0.0) {
    expected_ = end;
    return plan;
  }
  const int64_t tolerance = exact_start_ ? 0 : kToleranceMicroseconds;
  exact_start_ = false;
  const TimeDelta gap = start - expected_;
  const int64_t gap_us = gap.InMicroseconds();
  const int64_t magnitude =
      gap_us < 0 ? -std::max(gap_us, -std::numeric_limits<int64_t>::max())
                 : gap_us;
  if (magnitude > kMaxCorrectionMicroseconds) {
    ++discontinuities_;
    expected_ = end;
    return plan;
  }
  if (magnitude > tolerance) {
    if (gap_us > 0) {
      plan.silence_frames =
          FramesFor(gap_us, microseconds_per_frame, max_silence_frames);
      silence_frames_ += plan.silence_frames;
      expected_ = end;
    } else {
      plan.skip_frames = FramesFor(magnitude, microseconds_per_frame, frames);
      skipped_frames_ += plan.skip_frames;
      expected_ = std::max(expected_, end);
    }
    return plan;
  }
  expected_ = end;
  return plan;
}

}
