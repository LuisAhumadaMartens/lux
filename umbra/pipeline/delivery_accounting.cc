#include "umbra/pipeline/delivery_accounting.h"

#include <cstdint>
#include <limits>
#include <vector>

#include "penumbra/interface/stream_info.h"
#include "umbra/observability/metrics.h"
#include "umbra/pipeline/sample_source.h"

namespace umbra::pipeline {

namespace {

int64_t BitsOf(uint64_t bytes) {
  constexpr auto kMaximumBytes =
      static_cast<uint64_t>(std::numeric_limits<int64_t>::max() / 8);
  return bytes > kMaximumBytes ? std::numeric_limits<int64_t>::max()
                               : static_cast<int64_t>(bytes) * 8;
}

}

DeliveryAccounting::DeliveryAccounting(bool has_video)
    : has_video_(has_video) {}

std::vector<observability::MetricsEvent> DeliveryAccounting::Account(
    uint32_t track_id, const DeliveredMedia& media) {
  std::vector<observability::MetricsEvent> events;
  if (media.type != penumbra::StreamType::kVideo &&
      media.type != penumbra::StreamType::kAudio) {
    return events;
  }
  const auto [found, inserted] =
      last_.try_emplace(track_id, Delivered{.rendition_id = media.rendition_id,
                                            .bitrate_bps = media.bitrate_bps});
  if (!inserted && found->second.rendition_id != media.rendition_id) {
    events.emplace_back(observability::RenditionUpdate{
        .from_bitrate_bps = found->second.bitrate_bps,
        .to_bitrate_bps = media.bitrate_bps});
    found->second = Delivered{.rendition_id = media.rendition_id,
                              .bitrate_bps = media.bitrate_bps};
  }
  const bool counts =
      media.type == penumbra::StreamType::kVideo ||
      (!has_video_ && media.type == penumbra::StreamType::kAudio);
  const int64_t duration_ms = media.duration.InMicroseconds() / 1000;
  if (counts && duration_ms > 0) {
    events.emplace_back(observability::BitrateSample{
        .bits_played = BitsOf(media.bytes), .media_time_ms = duration_ms});
  }
  return events;
}

void DeliveryAccounting::Reset(bool has_video) {
  has_video_ = has_video;
  last_.clear();
}

}
