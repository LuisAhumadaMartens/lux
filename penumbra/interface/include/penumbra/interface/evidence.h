#ifndef PENUMBRA_INTERFACE_EVIDENCE_H_
#define PENUMBRA_INTERFACE_EVIDENCE_H_

#include <cstdint>
#include <limits>
#include <optional>

namespace penumbra {

inline constexpr int64_t kEvidenceUnknown = std::numeric_limits<int64_t>::min();

enum class EvidenceKind : uint8_t {
  kPortAttached,
  kPlayerState,
  kClock,
  kVideoPresented,
  kVideoDropped,
  kVideoDisplayed,
  kAudioRendered,
  kAudioSilence,
  kAudioSkipped,
  kAudioLatency,
  kMediaEvent,
  kSeek,
  kRendition,
  kLost,
};

enum class VideoDropReason : uint8_t { kLate, kSkippedToKeyframe, kRefused };

enum class AudioSilenceReason : uint8_t { kUnderrun, kGap };

enum class EvidenceSeekMode : uint8_t { kAccurate, kFast };

struct EvidenceRecord {
  EvidenceKind kind = EvidenceKind::kLost;
  uint8_t detail = 0;
  uint32_t track_id = 0;
  uint64_t ticket = 0;
  int64_t monotonic_ns = kEvidenceUnknown;
  int64_t media_time_us = kEvidenceUnknown;
  int64_t clock_time_us = kEvidenceUnknown;
  int64_t duration_us = kEvidenceUnknown;
  int64_t count = 0;
  int64_t value = kEvidenceUnknown;
};

struct FrameStamp {
  uint32_t stream = 0;
  uint32_t frame = 0;

  friend constexpr bool operator==(const FrameStamp&,
                                   const FrameStamp&) = default;
};

inline constexpr uint32_t kFrameStampMaxStream = 63;
inline constexpr uint32_t kFrameStampMaxFrame = 0xFFFFFF;
inline constexpr uint32_t kFrameStampMarker = 0x80000000U;

[[nodiscard]] constexpr std::optional<uint32_t> PackFrameStamp(
    FrameStamp stamp) noexcept {
  if (stamp.stream > kFrameStampMaxStream ||
      stamp.frame > kFrameStampMaxFrame) {
    return std::nullopt;
  }
  return kFrameStampMarker | (stamp.stream << 24U) | stamp.frame;
}

[[nodiscard]] constexpr std::optional<FrameStamp> UnpackFrameStamp(
    int64_t word) noexcept {
  if (word < 0 || word > int64_t{std::numeric_limits<uint32_t>::max()}) {
    return std::nullopt;
  }
  const auto bits = static_cast<uint32_t>(word);
  if ((bits >> 30U) != 2U) {
    return std::nullopt;
  }
  return FrameStamp{.stream = (bits >> 24U) & kFrameStampMaxStream,
                    .frame = bits & kFrameStampMaxFrame};
}

class EvidenceRecorder {
 public:
  virtual ~EvidenceRecorder() = default;
  virtual void Record(const EvidenceRecord& record) noexcept = 0;
  [[nodiscard]] virtual int64_t NowNs() const noexcept = 0;
};

}

#endif
