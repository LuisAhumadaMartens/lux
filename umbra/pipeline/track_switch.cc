#include "umbra/pipeline/track_switch.h"

#include <algorithm>
#include <cmath>
#include <optional>

#include "penumbra/interface/media_time.h"
#include "penumbra/interface/stream_info.h"
#include "umbra/pipeline/sample_source.h"

namespace umbra::pipeline {
namespace {

constexpr double kMaxLeadRate = 16.0;

penumbra::TimeDelta ScaledLead(penumbra::TimeDelta lead, double rate) {
  const double scaled =
      static_cast<double>(lead.InMicroseconds()) * std::min(rate, kMaxLeadRate);
  return penumbra::TimeDelta::FromMicroseconds(std::llround(scaled));
}

}

bool ValidSwitchPolicy(const SwitchPolicy& policy) {
  constexpr penumbra::TimeDelta max_lead = penumbra::TimeDelta::FromSeconds(60);
  if (!policy.video_lead.is_finite() ||
      policy.video_lead < penumbra::TimeDelta::Zero() ||
      policy.video_lead > max_lead) {
    return false;
  }
  return !policy.truncation_guard.has_value() ||
         (policy.truncation_guard->is_finite() &&
          *policy.truncation_guard >= penumbra::TimeDelta::Zero() &&
          *policy.truncation_guard <= max_lead);
}

std::optional<penumbra::MediaTime> RecallFloor(penumbra::MediaTime position,
                                               const SwitchPolicy& policy) {
  if (!position.is_finite() || !policy.truncation_guard.has_value() ||
      !ValidSwitchPolicy(policy)) {
    return std::nullopt;
  }
  return position + *policy.truncation_guard;
}

std::optional<penumbra::MediaTime> CommitPoint(const SwitchTrackState& state,
                                               const SwitchPolicy& policy) {
  if (!state.position.is_finite() || !ValidSwitchPolicy(policy) ||
      state.type == penumbra::StreamType::kText) {
    return std::nullopt;
  }
  const penumbra::MediaTime held =
      state.read_end.is_finite() ? std::max(state.read_end, state.position)
                                 : state.position;
  if (const std::optional<penumbra::MediaTime> recall =
          RecallFloor(state.position, policy);
      recall.has_value()) {
    return std::min(held, *recall);
  }
  if (state.end_written) {
    return std::nullopt;
  }
  return held;
}

std::optional<TrackRestart> PlanTrackRestart(const SwitchTrackState& state,
                                             const SwitchPolicy& policy) {
  if (!std::isfinite(state.rate) || state.rate < 0.0) {
    return std::nullopt;
  }
  const std::optional<penumbra::MediaTime> commit = CommitPoint(state, policy);
  if (!commit.has_value()) {
    return std::nullopt;
  }
  const penumbra::TimeDelta lead =
      state.type == penumbra::StreamType::kVideo
          ? ScaledLead(policy.video_lead, state.rate)
          : penumbra::TimeDelta::Zero();
  const penumbra::MediaTime latest = state.buffered_end.is_finite()
                                         ? std::max(state.buffered_end, *commit)
                                         : *commit;
  return TrackRestart{.earliest = std::min(*commit + lead, latest),
                      .latest = latest};
}

}
