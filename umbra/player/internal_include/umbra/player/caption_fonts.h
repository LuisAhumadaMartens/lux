#ifndef UMBRA_PLAYER_CAPTION_FONTS_H_
#define UMBRA_PLAYER_CAPTION_FONTS_H_

#include <memory>
#include <vector>

#include "penumbra/interface/shared_bytes.h"

namespace umbra::player {

class Player;

namespace internal {

using CaptionFontSnapshot =
    std::shared_ptr<const std::vector<penumbra::SharedBytes>>;

struct CaptionFontResources {
  CaptionFontSnapshot attachments =
      std::make_shared<const std::vector<penumbra::SharedBytes>>();
};

[[nodiscard]] CaptionFontSnapshot GetCaptionFonts(Player& player);

}

}

#endif
