#ifndef UMBRA_PIPELINE_TRACK_SWITCH_H_
#define UMBRA_PIPELINE_TRACK_SWITCH_H_

#include <optional>

#include "penumbra/interface/media_time.h"
#include "penumbra/interface/stream_info.h"
#include "umbra/pipeline/sample_source.h"

namespace umbra::pipeline {

struct SwitchPolicy {
  penumbra::TimeDelta video_lead = penumbra::TimeDelta::FromMilliseconds(1000);
  std::optional<penumbra::TimeDelta> truncation_guard;
};

struct SwitchTrackState {
  penumbra::StreamType type = penumbra::StreamType::kVideo;
  penumbra::MediaTime position = penumbra::MediaTime::Unknown();
  penumbra::MediaTime read_end = penumbra::MediaTime::Unknown();
  penumbra::MediaTime buffered_end = penumbra::MediaTime::Unknown();
  double rate = 1.0;
  bool end_written = false;
};

[[nodiscard]] bool ValidSwitchPolicy(const SwitchPolicy& policy);

[[nodiscard]] std::optional<penumbra::MediaTime> CommitPoint(
    const SwitchTrackState& state, const SwitchPolicy& policy);

[[nodiscard]] std::optional<TrackRestart> PlanTrackRestart(
    const SwitchTrackState& state, const SwitchPolicy& policy);

[[nodiscard]] std::optional<penumbra::MediaTime> RecallFloor(
    penumbra::MediaTime position, const SwitchPolicy& policy);

}

#endif
