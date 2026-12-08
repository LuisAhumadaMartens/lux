#ifndef UMBRA_PLAYER_UI_CAPTION_FRAME_H_
#define UMBRA_PLAYER_UI_CAPTION_FRAME_H_

#include <cstddef>
#include <cstdint>
#include <string>

#include "umbra/player/player.h"

namespace umbra::player_ui {

struct CaptionFrameInfo {
  std::uint64_t version = 0;
  bool changed = false;
  std::size_t showing = 0;
  std::size_t cue_count = 0;
};

class CaptionFrameProjector {
 public:
  explicit CaptionFrameProjector(player::Player& player);

  CaptionFrameInfo Take();

  [[nodiscard]] const std::string& Json() const { return json_; }

 private:
  player::Player* player_;
  std::uint64_t version_ = 0;
  std::size_t cue_count_ = 0;
  std::size_t showing_ = 0;
  std::string fingerprint_;
  std::string json_;
};

}

#endif
