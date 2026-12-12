#ifndef PENUMBRA_REFERENCE_PLAYER_PLAYER_H_
#define PENUMBRA_REFERENCE_PLAYER_PLAYER_H_

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

#include "absl/status/statusor.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/reference_player/presentation_controller.h"

namespace penumbra {

class ReferencePlayerTestHooks {
 public:
  virtual ~ReferencePlayerTestHooks() = default;
  virtual absl::Status InjectError(PortError error) = 0;
};

struct ReferencePlayerOptions {
  std::optional<StreamFlowLimits> video_limits;
  std::optional<StreamFlowLimits> audio_limits;
  std::function<bool()> has_pending_audio;
};

absl::StatusOr<std::unique_ptr<Player>> CreateReferencePlayer(
    PlayerConfig config, std::shared_ptr<PlayerCallbacks> callbacks, Port& port,
    std::shared_ptr<ControlTaskRunner> control,
    std::function<int64_t()> monotonic_micros = {},
    ReferencePlayerOptions options = {});

}

#endif
