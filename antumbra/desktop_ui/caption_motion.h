#ifndef LUX_DESKTOP_UI_CAPTION_MOTION_H_
#define LUX_DESKTOP_UI_CAPTION_MOTION_H_

#include <compare>
#include <cstdint>
#include <map>
#include <string>

#include "umbra/text/caption_avoidance.h"

namespace lux::desktop_ui {

struct CaptionMotions {
  struct Key {
    std::string track;
    std::string region;
    std::uint64_t cue = 0;
    double start = 0;
    const void* bitmap = nullptr;
    friend auto operator<=>(const Key&, const Key&) = default;
  };
  struct Entry {
    umbra::text::CaptionMotion motion;
    bool seen = false;
  };
  std::map<Key, Entry> entries;
  bool active = false;
};

}

#endif
