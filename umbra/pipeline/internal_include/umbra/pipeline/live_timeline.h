#ifndef UMBRA_PIPELINE_LIVE_TIMELINE_H_
#define UMBRA_PIPELINE_LIVE_TIMELINE_H_

#include <optional>

#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"

namespace umbra::pipeline {

struct LiveTimeline {
  penumbra::MediaTime window_start;
  penumbra::MediaTime edge;
  penumbra::TimeDelta target_latency;
  penumbra::TimeDelta min_latency;
  penumbra::TimeDelta max_latency;
  double min_rate = 1.0;
  double max_rate = 1.0;
  penumbra::TimeDelta edge_step;
  penumbra::TimeDelta segment_duration;
  std::optional<penumbra::MediaTime> clock_position;

  friend bool operator==(const LiveTimeline&, const LiveTimeline&) = default;
};

enum class LiveBehindWindowRecovery { kSeekToWindowStart, kSeekToLive, kError };

struct LivePolicy {
  bool dvr_enabled = true;
  penumbra::TimeDelta live_edge_threshold =
      penumbra::TimeDelta::FromMilliseconds(5000);
  LiveBehindWindowRecovery recovery =
      LiveBehindWindowRecovery::kSeekToWindowStart;
};

[[nodiscard]] penumbra::MediaTime LiveLatencyOrigin(
    const LiveTimeline& timeline);

[[nodiscard]] penumbra::MediaTime LivePosition(const LiveTimeline& timeline);

[[nodiscard]] penumbra::TimeDelta LiveEdgeAllowance(
    const LiveTimeline& timeline, const LivePolicy& policy);

[[nodiscard]] penumbra::TimeRange LiveSeekableRange(
    const LiveTimeline& timeline, const LivePolicy& policy);

[[nodiscard]] bool IsAtLiveEdge(const LiveTimeline& timeline,
                                const LivePolicy& policy,
                                penumbra::MediaTime position);

[[nodiscard]] bool IsBehindLiveWindow(const LiveTimeline& timeline,
                                      const LivePolicy& policy,
                                      penumbra::MediaTime position);

[[nodiscard]] std::optional<penumbra::MediaTime> BehindWindowDestination(
    const LiveTimeline& timeline, const LivePolicy& policy);

[[nodiscard]] penumbra::TimeDelta LiveLatency(const LiveTimeline& timeline,
                                              penumbra::MediaTime position);

[[nodiscard]] penumbra::TimeDelta SmoothedLiveLatency(
    const LiveTimeline& timeline, penumbra::MediaTime position,
    penumbra::TimeDelta since_origin_moved);

}

#endif
