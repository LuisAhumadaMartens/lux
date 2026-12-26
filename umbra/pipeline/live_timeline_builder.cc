#include "umbra/pipeline/live_timeline_builder.h"

#include <algorithm>
#include <cstdint>
#include <optional>

#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "penumbra/interface/media_time.h"
#include "umbra/manifest/dash_live.h"
#include "umbra/manifest/hls_low_latency.h"
#include "umbra/manifest/presentation.h"
#include "umbra/manifest/segment.h"
#include "umbra/manifest/segment_index.h"
#include "umbra/pipeline/live_latency_controller.h"
#include "umbra/pipeline/live_timeline.h"
#include "umbra/settings/settings_keys.h"
#include "umbra/settings/store.h"

namespace umbra::pipeline {
namespace {

constexpr std::int64_t kTargetDurationsBehindEdge = 3;

penumbra::TimeDelta PositiveOrZero(
    const std::optional<penumbra::TimeDelta>& delta) {
  if (!delta.has_value() || !delta->is_finite() ||
      delta->InMicroseconds() <= 0) {
    return penumbra::TimeDelta::Zero();
  }
  return *delta;
}

LiveLatencyConfig ResolveLatencyConfig(
    const manifest::LiveInfo& live,
    const std::optional<settings::Snapshot>& load_settings, bool low_latency) {
  const LiveManifestSignals signals =
      load_settings.has_value()
          ? ReadLiveManifestSignals(live, low_latency, *load_settings)
          : ReadLiveManifestSignals(live, low_latency);
  if (load_settings.has_value()) {
    absl::StatusOr<LiveLatencyConfig> resolved =
        ResolveLiveLatencyConfig(*load_settings, signals);
    if (resolved.ok()) {
      return *resolved;
    }
  }
  LiveLatencyConfig config;
  if (signals.target_latency_ms.has_value()) {
    config.target_latency_ms = *signals.target_latency_ms;
  } else if (signals.target_segment_duration_ms.has_value()) {
    config.target_latency_ms =
        *signals.target_segment_duration_ms * kTargetDurationsBehindEdge;
  }
  if (signals.min_latency_ms.has_value()) {
    config.min_latency_ms = *signals.min_latency_ms;
  }
  if (signals.max_latency_ms.has_value()) {
    config.max_latency_ms = *signals.max_latency_ms;
  }
  if (signals.min_rate.has_value()) {
    config.min_rate = *signals.min_rate;
  }
  if (signals.max_rate.has_value()) {
    config.max_rate = *signals.max_rate;
  }
  config.min_latency_ms =
      std::min(config.min_latency_ms, config.target_latency_ms);
  config.max_latency_ms =
      std::max(config.max_latency_ms, config.target_latency_ms);
  return config;
}

LiveTimeline MakeTimeline(
    const manifest::LiveInfo& live, penumbra::MediaTime window_start,
    penumbra::MediaTime edge,
    const std::optional<settings::Snapshot>& load_settings, bool low_latency) {
  const penumbra::TimeDelta segment =
      PositiveOrZero(live.target_segment_duration);
  const LiveLatencyConfig latency =
      ResolveLatencyConfig(live, load_settings, low_latency);
  return {.window_start = window_start,
          .edge = edge,
          .target_latency =
              penumbra::TimeDelta::FromMilliseconds(latency.target_latency_ms),
          .min_latency =
              penumbra::TimeDelta::FromMilliseconds(latency.min_latency_ms),
          .max_latency =
              penumbra::TimeDelta::FromMilliseconds(latency.max_latency_ms),
          .min_rate = latency.min_rate,
          .max_rate = latency.max_rate,
          .edge_step = segment,
          .segment_duration = segment,
          .clock_position = std::nullopt};
}

LiveBehindWindowRecovery ToRecovery(
    settings::LiveBehindWindowRecovery recovery) {
  switch (recovery) {
    case settings::LiveBehindWindowRecovery::kSeekToWindowStart:
      return LiveBehindWindowRecovery::kSeekToWindowStart;
    case settings::LiveBehindWindowRecovery::kSeekToLive:
      return LiveBehindWindowRecovery::kSeekToLive;
    case settings::LiveBehindWindowRecovery::kError:
      return LiveBehindWindowRecovery::kError;
  }
  return LiveBehindWindowRecovery::kSeekToWindowStart;
}

penumbra::TimeDelta LongestLastSegment(
    const manifest::Presentation& presentation) {
  penumbra::TimeDelta longest = penumbra::TimeDelta::Zero();
  for (const auto& period : presentation.periods) {
    if (period == nullptr) {
      continue;
    }
    for (const auto& set : period->switching_sets) {
      if (set == nullptr) {
        continue;
      }
      for (const auto& track : set->tracks) {
        if (track == nullptr || !track->segments.is_resolved() ||
            track->segments.Index() == nullptr ||
            track->segments.Index()->empty()) {
          continue;
        }
        const manifest::SegmentIndex& index = *track->segments.Index();
        longest = std::max(longest,
                           PositiveOrZero(index.At(index.size() - 1).duration));
      }
    }
  }
  return longest;
}

}

LivePolicy ReadLivePolicy(const settings::Snapshot& load_settings) {
  return {.dvr_enabled = load_settings.Get(settings::kLiveDvrEnabled),
          .live_edge_threshold =
              penumbra::TimeDelta::FromMilliseconds(absl::ToInt64Milliseconds(
                  load_settings.Get(settings::kLiveSeekToLiveThresholdMs))),
          .recovery = ToRecovery(
              load_settings.Get(settings::kLiveBehindWindowRecovery))};
}

penumbra::MediaTime HlsLiveWindowEnd(const manifest::LiveInfo& live,
                                     bool low_latency) {
  if (low_latency && live.partial_window_end.has_value() &&
      live.window_end.is_finite() &&
      *live.partial_window_end > live.window_end) {
    return *live.partial_window_end;
  }
  return live.window_end;
}

penumbra::TimeDelta ResolveLiveTargetLatency(
    const manifest::LiveInfo& live,
    const std::optional<settings::Snapshot>& load_settings, bool low_latency) {
  return penumbra::TimeDelta::FromMilliseconds(
      ResolveLatencyConfig(live, load_settings, low_latency).target_latency_ms);
}

std::optional<LiveTimeline> HlsLiveTimeline(
    const manifest::Presentation& presentation,
    const std::optional<settings::Snapshot>& load_settings) {
  if (presentation.protocol != manifest::Protocol::kHls ||
      presentation.type != manifest::PresentationType::kDynamic ||
      !presentation.live.has_value()) {
    return std::nullopt;
  }
  const manifest::LiveInfo& live = *presentation.live;
  if (!live.window_start.is_finite() || !live.window_end.is_finite() ||
      live.window_end < live.window_start) {
    return std::nullopt;
  }
  const bool enabled =
      !load_settings.has_value() || load_settings->Get(settings::kHlsLlEnabled);
  const bool low_latency =
      manifest::DecideHlsLowLatency(presentation, enabled).low_latency;
  return MakeTimeline(live, live.window_start,
                      HlsLiveWindowEnd(live, low_latency), load_settings,
                      low_latency);
}

std::optional<LiveTimeline> DashLiveTimeline(
    const manifest::Presentation& presentation, absl::Time utc_now,
    absl::Duration utc_offset,
    const std::optional<settings::Snapshot>& load_settings) {
  if (presentation.protocol != manifest::Protocol::kDash ||
      presentation.type != manifest::PresentationType::kDynamic ||
      !presentation.live.has_value()) {
    return std::nullopt;
  }
  const absl::StatusOr<manifest::DashAvailabilityWindow> window =
      manifest::DashAvailableWindow(presentation, utc_now, utc_offset);
  if (!window.ok() || !window->start.is_finite() ||
      !window->available_end.is_finite() ||
      window->available_end < window->start) {
    return std::nullopt;
  }
  manifest::LiveInfo live = *presentation.live;
  if (PositiveOrZero(live.target_segment_duration) ==
      penumbra::TimeDelta::Zero()) {
    const penumbra::TimeDelta segment = LongestLastSegment(presentation);
    if (segment > penumbra::TimeDelta::Zero()) {
      live.target_segment_duration = segment;
    }
  }
  LiveTimeline timeline = MakeTimeline(
      live, window->start, window->available_end, load_settings, false);
  if (window->available_early && window->clock.is_finite()) {
    timeline.clock_position = std::clamp(window->clock, timeline.window_start,
                                         timeline.edge + timeline.edge_step);
  }
  return timeline;
}

}
