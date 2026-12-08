#ifndef UMBRA_UI_PLAYER_MENU_H_
#define UMBRA_UI_PLAYER_MENU_H_

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

#include "umbra/ui/types.h"
#include "umbra/ui/ui_player.h"

namespace umbra::ui {

enum class PlayerMenuAction : std::uint8_t {
  kNone,
  kSelectAudio,
  kSelectQuality,
  kAutomaticQuality,
  kSelectText,
  kHideText,
  kSetRate
};

struct PlayerMenuChoice {
  PlayerMenuAction action = PlayerMenuAction::kNone;
  std::string track_id;
  double rate = 0;
  friend bool operator==(const PlayerMenuChoice&,
                         const PlayerMenuChoice&) = default;
};

[[nodiscard]] std::string QualityLabel(const QualityOption& option);
[[nodiscard]] std::shared_ptr<const MenuNode> BuildPlayerMenu(
    const TrackCatalogue& tracks, std::string_view manual_quality_id);
[[nodiscard]] PlayerMenuChoice ParsePlayerMenuChoice(std::string_view item_id);

}

#endif
