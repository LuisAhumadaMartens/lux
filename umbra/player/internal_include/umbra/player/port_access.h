#ifndef UMBRA_PLAYER_PORT_ACCESS_H_
#define UMBRA_PLAYER_PORT_ACCESS_H_

#include <cstdint>
#include <functional>
#include <memory>

#include "absl/time/time.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port.h"

namespace umbra::player {

class Player;

namespace internal {

struct PlaybackPressure {
  bool memory_constrained = false;
  std::uint64_t late_video_reports = 0;
};

[[nodiscard]] std::shared_ptr<penumbra::Port> GetPort(Player& player);
[[nodiscard]] penumbra::MediaTime PresentationTime(Player& player);
[[nodiscard]] bool RunsOnControlSequence(Player& player);
[[nodiscard]] PlaybackPressure ReadPlaybackPressure(Player& player);
[[nodiscard]] bool ShowsProtectedContent(Player& player);
[[nodiscard]] bool PostControlTask(Player& player, std::function<void()> task,
                                   absl::Duration delay);

}

}

#endif
