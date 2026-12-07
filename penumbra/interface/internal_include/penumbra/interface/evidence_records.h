#ifndef PENUMBRA_INTERFACE_EVIDENCE_RECORDS_H_
#define PENUMBRA_INTERFACE_EVIDENCE_RECORDS_H_

#include <cmath>
#include <cstdint>
#include <optional>

#include "penumbra/interface/evidence.h"
#include "penumbra/interface/interface.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"

namespace penumbra {

[[nodiscard]] constexpr int64_t EvidenceMicros(MediaTime time) noexcept {
  return time.is_finite() ? time.InMicroseconds() : kEvidenceUnknown;
}

[[nodiscard]] constexpr int64_t EvidenceMicros(TimeDelta delta) noexcept {
  return delta.is_finite() ? delta.InMicroseconds() : kEvidenceUnknown;
}

[[nodiscard]] constexpr int64_t EvidenceStamp(
    std::optional<uint32_t> stamp) noexcept {
  return stamp.has_value() ? int64_t{*stamp} : kEvidenceUnknown;
}

[[nodiscard]] constexpr EvidenceRecord PortAttachedEvidence(
    SeekTicket ticket) noexcept {
  return {.kind = EvidenceKind::kPortAttached,
          .detail = 0,
          .track_id = 0,
          .ticket = ticket,
          .monotonic_ns = kEvidenceUnknown,
          .media_time_us = kEvidenceUnknown,
          .clock_time_us = kEvidenceUnknown,
          .duration_us = kEvidenceUnknown,
          .count = 0,
          .value = kApiVersion};
}

[[nodiscard]] constexpr EvidenceRecord PlayerStateEvidence(
    SeekTicket ticket, PlayerState state, std::optional<uint32_t> track_id,
    MediaTime clock) noexcept {
  return {.kind = EvidenceKind::kPlayerState,
          .detail = static_cast<uint8_t>(state),
          .track_id = track_id.value_or(0),
          .ticket = ticket,
          .monotonic_ns = kEvidenceUnknown,
          .media_time_us = kEvidenceUnknown,
          .clock_time_us = EvidenceMicros(clock),
          .duration_us = kEvidenceUnknown,
          .count = track_id.has_value() ? 1 : 0,
          .value = kEvidenceUnknown};
}

[[nodiscard]] inline EvidenceRecord ClockEvidence(SeekTicket ticket,
                                                  MediaTime clock,
                                                  double rate) noexcept {
  return {.kind = EvidenceKind::kClock,
          .detail = 0,
          .track_id = 0,
          .ticket = ticket,
          .monotonic_ns = kEvidenceUnknown,
          .media_time_us = kEvidenceUnknown,
          .clock_time_us = EvidenceMicros(clock),
          .duration_us = kEvidenceUnknown,
          .count = 0,
          .value = std::llround(rate * 1'000'000.0)};
}

[[nodiscard]] constexpr EvidenceRecord VideoPresentedEvidence(
    SeekTicket ticket, uint32_t track_id, MediaTime presentation_time,
    TimeDelta duration, MediaTime clock,
    std::optional<uint32_t> stamp) noexcept {
  return {.kind = EvidenceKind::kVideoPresented,
          .detail = 0,
          .track_id = track_id,
          .ticket = ticket,
          .monotonic_ns = kEvidenceUnknown,
          .media_time_us = EvidenceMicros(presentation_time),
          .clock_time_us = EvidenceMicros(clock),
          .duration_us = EvidenceMicros(duration),
          .count = 0,
          .value = EvidenceStamp(stamp)};
}

[[nodiscard]] constexpr EvidenceRecord VideoDroppedEvidence(
    SeekTicket ticket, uint32_t track_id, VideoDropReason reason,
    MediaTime presentation_time, TimeDelta duration, MediaTime clock,
    std::optional<uint32_t> stamp) noexcept {
  return {.kind = EvidenceKind::kVideoDropped,
          .detail = static_cast<uint8_t>(reason),
          .track_id = track_id,
          .ticket = ticket,
          .monotonic_ns = kEvidenceUnknown,
          .media_time_us = EvidenceMicros(presentation_time),
          .clock_time_us = EvidenceMicros(clock),
          .duration_us = EvidenceMicros(duration),
          .count = 0,
          .value = EvidenceStamp(stamp)};
}

[[nodiscard]] constexpr EvidenceRecord VideoDisplayedEvidence(
    SeekTicket ticket, uint32_t track_id, MediaTime presentation_time,
    int64_t displayed_monotonic_ns) noexcept {
  return {.kind = EvidenceKind::kVideoDisplayed,
          .detail = 0,
          .track_id = track_id,
          .ticket = ticket,
          .monotonic_ns = displayed_monotonic_ns,
          .media_time_us = EvidenceMicros(presentation_time),
          .clock_time_us = kEvidenceUnknown,
          .duration_us = kEvidenceUnknown,
          .count = 0,
          .value = kEvidenceUnknown};
}

[[nodiscard]] constexpr EvidenceRecord AudioRenderedEvidence(
    SeekTicket ticket, uint32_t track_id, MediaTime first_frame_time,
    TimeDelta media_duration, MediaTime clock, int64_t frames,
    int32_t sample_rate) noexcept {
  return {.kind = EvidenceKind::kAudioRendered,
          .detail = 0,
          .track_id = track_id,
          .ticket = ticket,
          .monotonic_ns = kEvidenceUnknown,
          .media_time_us = EvidenceMicros(first_frame_time),
          .clock_time_us = EvidenceMicros(clock),
          .duration_us = EvidenceMicros(media_duration),
          .count = frames,
          .value = sample_rate};
}

[[nodiscard]] constexpr EvidenceRecord AudioSilenceEvidence(
    SeekTicket ticket, uint32_t track_id, AudioSilenceReason reason,
    MediaTime due_time, MediaTime clock, int64_t frames,
    int32_t sample_rate) noexcept {
  return {.kind = EvidenceKind::kAudioSilence,
          .detail = static_cast<uint8_t>(reason),
          .track_id = track_id,
          .ticket = ticket,
          .monotonic_ns = kEvidenceUnknown,
          .media_time_us = EvidenceMicros(due_time),
          .clock_time_us = EvidenceMicros(clock),
          .duration_us = kEvidenceUnknown,
          .count = frames,
          .value = sample_rate};
}

[[nodiscard]] constexpr EvidenceRecord AudioSkippedEvidence(
    SeekTicket ticket, uint32_t track_id, MediaTime first_frame_time,
    int64_t frames, int32_t sample_rate) noexcept {
  return {.kind = EvidenceKind::kAudioSkipped,
          .detail = 0,
          .track_id = track_id,
          .ticket = ticket,
          .monotonic_ns = kEvidenceUnknown,
          .media_time_us = EvidenceMicros(first_frame_time),
          .clock_time_us = kEvidenceUnknown,
          .duration_us = kEvidenceUnknown,
          .count = frames,
          .value = sample_rate};
}

[[nodiscard]] constexpr EvidenceRecord AudioLatencyEvidence(
    SeekTicket ticket, uint32_t track_id, TimeDelta latency) noexcept {
  return {.kind = EvidenceKind::kAudioLatency,
          .detail = 0,
          .track_id = track_id,
          .ticket = ticket,
          .monotonic_ns = kEvidenceUnknown,
          .media_time_us = kEvidenceUnknown,
          .clock_time_us = kEvidenceUnknown,
          .duration_us = EvidenceMicros(latency),
          .count = 0,
          .value = kEvidenceUnknown};
}

}

#endif
