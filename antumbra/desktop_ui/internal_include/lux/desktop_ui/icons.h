#ifndef LUX_DESKTOP_UI_ICONS_H_
#define LUX_DESKTOP_UI_ICONS_H_

#include <cstddef>
#include <cstdint>
#include <string_view>
#include <vector>

#include "lux/desktop_ui/generated/icon_ids.h"
#include "lux/desktop_ui/structure.h"

namespace lux::desktop_ui {

[[nodiscard]] IconId IconFromToken(std::string_view token);

struct IconAtlasCell {
  float u0 = 0;
  float v0 = 0;
  float u1 = 0;
  float v1 = 0;
};

class IconSdfAtlas {
 public:
  IconSdfAtlas();

  [[nodiscard]] static int Size() { return kIconAtlasSize; }
  [[nodiscard]] const std::vector<std::uint8_t>& Pixels() const {
    return pixels_;
  }
  [[nodiscard]] static IconAtlasCell Cell(IconId icon);
  [[nodiscard]] static float CellScale();

 private:
  std::vector<std::uint8_t> pixels_;
};

}

#endif
