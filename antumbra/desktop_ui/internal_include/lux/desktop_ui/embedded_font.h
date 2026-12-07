#ifndef LUX_DESKTOP_UI_EMBEDDED_FONT_H_
#define LUX_DESKTOP_UI_EMBEDDED_FONT_H_

#include <cstdint>
#include <span>

namespace lux::desktop_ui {

std::span<const std::uint8_t> EmbeddedFontData();

}

#endif
