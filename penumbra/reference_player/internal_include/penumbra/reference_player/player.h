#ifndef PENUMBRA_REFERENCE_PLAYER_PLAYER_H_
#define PENUMBRA_REFERENCE_PLAYER_PLAYER_H_

#include <cstdint>
#include <functional>
#include <memory>

#include "absl/status/statusor.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port.h"
#include "penumbra/interface/port_types.h"

namespace penumbra {

class ReferencePlayerTestHooks {
 public:
  virtual ~ReferencePlayerTestHooks() = default;
  virtual absl::Status InjectError(PortError error) = 0;
};

absl::StatusOr<std::unique_ptr<Player>> CreateReferencePlayer(
    PlayerConfig config, std::shared_ptr<PlayerCallbacks> callbacks, Port& port,
    std::shared_ptr<ControlTaskRunner> control,
    std::function<int64_t()> monotonic_micros = {});

}

#endif
