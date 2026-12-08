#ifndef UMBRA_PLAYER_PORT_ACCESS_H_
#define UMBRA_PLAYER_PORT_ACCESS_H_

#include <functional>
#include <memory>

#include "absl/time/time.h"
#include "penumbra/interface/port.h"

namespace umbra::player {

class Player;

namespace internal {

[[nodiscard]] std::shared_ptr<penumbra::Port> GetPort(Player& player);
[[nodiscard]] bool RunsOnControlSequence(Player& player);
[[nodiscard]] bool PostControlTask(Player& player, std::function<void()> task,
                                   absl::Duration delay);

}

}

#endif
