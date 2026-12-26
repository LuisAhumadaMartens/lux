#include "umbra/pipeline/live_timeline.h"

#include <algorithm>
#include <optional>

#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"

namespace umbra::pipeline {

penumbra::MediaTime LiveLatencyOrigin(const LiveTimeline& timeline) {
  return timeline.clock_position.value_or(timeline.edge);
}

penumbra::MediaTime LivePosition(const LiveTimeline& timeline) {
  return std::max(timeline.window_start,
                  std::min(timeline.edge, LiveLatencyOrigin(timeline) -
                                              timeline.target_latency));
}

penumbra::TimeDelta LiveEdgeAllowance(const LiveTimeline& timeline,
                                      const LivePolicy& policy) {
  return timeline.edge_step + policy.live_edge_threshold;
}

penumbra::TimeRange LiveSeekableRange(const LiveTimeline& timeline,
                                      const LivePolicy& policy) {
  if (policy.dvr_enabled) {
    return {.start = timeline.window_start, .end = timeline.edge};
  }
  return {.start = std::max(
              timeline.window_start,
              LivePosition(timeline) - LiveEdgeAllowance(timeline, policy)),
          .end = timeline.edge};
}

bool IsAtLiveEdge(const LiveTimeline& timeline, const LivePolicy& policy,
                  penumbra::MediaTime position) {
  return position.is_finite() &&
         position >=
             LivePosition(timeline) - LiveEdgeAllowance(timeline, policy);
}

bool IsBehindLiveWindow(const LiveTimeline& timeline, const LivePolicy& policy,
                        penumbra::MediaTime position) {
  return position.is_finite() &&
         position < LiveSeekableRange(timeline, policy).start;
}

std::optional<penumbra::MediaTime> BehindWindowDestination(
    const LiveTimeline& timeline, const LivePolicy& policy) {
  const penumbra::MediaTime live_position = LivePosition(timeline);
  switch (policy.recovery) {
    case LiveBehindWindowRecovery::kSeekToWindowStart: {
      const penumbra::TimeRange range = LiveSeekableRange(timeline, policy);
      return std::clamp(range.start + timeline.segment_duration, range.start,
                        std::max(range.start, live_position));
    }
    case LiveBehindWindowRecovery::kSeekToLive:
      return live_position;
    case LiveBehindWindowRecovery::kError:
      return std::nullopt;
  }
  return live_position;
}

penumbra::TimeDelta LiveLatency(const LiveTimeline& timeline,
                                penumbra::MediaTime position) {
  return LiveLatencyOrigin(timeline) - position;
}

penumbra::TimeDelta SmoothedLiveLatency(
    const LiveTimeline& timeline, penumbra::MediaTime position,
    penumbra::TimeDelta since_origin_moved) {
  const penumbra::TimeDelta step =
      std::max(penumbra::TimeDelta::Zero(), timeline.edge_step);
  const penumbra::TimeDelta elapsed =
      std::clamp(since_origin_moved, penumbra::TimeDelta::Zero(), step);
  return std::min(LiveLatencyOrigin(timeline) + elapsed, timeline.edge + step) -
         position;
}

}
