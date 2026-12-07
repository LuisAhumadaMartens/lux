#ifndef LUX_DESKTOP_UI_TEXT_WRAP_H_
#define LUX_DESKTOP_UI_TEXT_WRAP_H_

#include <string>
#include <string_view>
#include <vector>

#include "lux/desktop_ui/text_shaper.h"

namespace lux::desktop_ui {

[[nodiscard]] std::vector<std::string> WrapText(const TextShaper& shaper,
                                                TextDirection direction,
                                                std::string_view text,
                                                float font_size,
                                                float max_width);

}

#endif
