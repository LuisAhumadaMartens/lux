#ifndef PENUMBRA_WEB_MSE_MSE_PLAYER_H_
#define PENUMBRA_WEB_MSE_MSE_PLAYER_H_

#include <cstddef>
#include <functional>
#include <memory>

#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/task_runner.h"
#include "penumbra/web/mse/fragment_muxer.h"
#include "penumbra/web/mse/media_source_driver.h"

namespace penumbra::web {

struct MsePlayerOptions {
  TimeDelta back_buffer_goal = TimeDelta::FromSeconds(10);
  TimeDelta eviction_step = TimeDelta::FromSeconds(2);
  TimeDelta decode_bias = TimeDelta::FromSeconds(10);
  TimeDelta gap_tolerance = TimeDelta::FromMilliseconds(500);
  absl::Duration max_extrapolation = absl::Milliseconds(500);
  size_t video_samples_per_grant = 30;
  size_t audio_samples_per_grant = 48;
  size_t max_unsettled_segments = 2;
  TimeDelta truncation_guard = TimeDelta::FromSeconds(1);
};

struct MsePlayerDependencies {
  std::unique_ptr<MediaSourceDriver> driver;
  std::shared_ptr<FragmentMuxerFactory> muxers;
  std::shared_ptr<ControlTaskRunner> control;
  std::function<absl::Duration()> now;
  MsePlayerOptions options;
};

[[nodiscard]] absl::StatusOr<std::unique_ptr<Player>> CreateMsePlayer(
    const PlayerConfig& config, std::shared_ptr<PlayerCallbacks> callbacks,
    MsePlayerDependencies dependencies);

}

#endif
