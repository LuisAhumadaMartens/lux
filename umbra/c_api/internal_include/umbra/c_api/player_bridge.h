#ifndef UMBRA_C_API_PLAYER_BRIDGE_H_
#define UMBRA_C_API_PLAYER_BRIDGE_H_

#include <chrono>
#include <functional>

#include "umbra/c_api/c_api.h"
#include "umbra/player/player.h"

namespace umbra::c_api::internal {

struct PlayerBridge {
  player::Player* player = nullptr;
  std::function<void(std::function<void()> task,
                     std::chrono::microseconds delay)>
      post_task;
  std::function<void()> notify;
};

[[nodiscard]] lux_status AcquirePlayer(lux_handle player, PlayerBridge* bridge);
[[nodiscard]] lux_status PumpPlayer(lux_handle player);
void ReleasePlayerUi(lux_handle player);
void ReleasePlayerCaptions(lux_handle player);

}

#endif
