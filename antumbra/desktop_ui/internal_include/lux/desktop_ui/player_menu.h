#ifndef LUX_DESKTOP_UI_PLAYER_MENU_H_
#define LUX_DESKTOP_UI_PLAYER_MENU_H_

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "umbra/player/tracks.h"
#include "umbra/ui/types.h"

namespace lux::desktop_ui {

enum class PlayerMenuAction {
  kNone,
  kSelectAudio,
  kSelectQuality,
  kAutoQuality
};

struct PlayerMenuChoice {
  PlayerMenuAction action = PlayerMenuAction::kNone;
  std::string track_id;
  friend bool operator==(const PlayerMenuChoice&,
                         const PlayerMenuChoice&) = default;
};

[[nodiscard]] std::shared_ptr<const umbra::ui::MenuNode> BuildPlayerMenu(
    const std::vector<umbra::player::AudioTrack>& audio,
    const std::vector<umbra::player::VideoTrack>& video,
    std::string_view manual_quality_id);

[[nodiscard]] PlayerMenuChoice ParsePlayerMenuChoice(std::string_view item_id);

[[nodiscard]] std::string QualityLabel(const umbra::player::VideoTrack& track);

}

#endif
