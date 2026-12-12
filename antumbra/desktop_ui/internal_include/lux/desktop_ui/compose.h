#ifndef LUX_DESKTOP_UI_COMPOSE_H_
#define LUX_DESKTOP_UI_COMPOSE_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "lux/design_tokens/design_tokens.h"
#include "lux/desktop_ui/caption_fonts.h"
#include "lux/desktop_ui/draw_list.h"
#include "lux/desktop_ui/geometry.h"
#include "lux/desktop_ui/layout.h"
#include "lux/desktop_ui/strings.h"
#include "lux/desktop_ui/style.h"
#include "lux/desktop_ui/text_shaper.h"
#include "penumbra/interface/port_types.h"
#include "umbra/player/text_track.h"
#include "umbra/ui/types.h"
#include "umbra/ui/view_model.h"

namespace lux::desktop_ui {

struct Interaction {
  std::optional<umbra::ui::ControlId> hover;
  std::optional<umbra::ui::ControlId> pressed;
  std::optional<std::size_t> menu_row;
};

struct CaptionLayoutOptions {
  bool avoid_controls = true;
  int safe_area_percent = 100;
};

struct FrameInput {
  const umbra::ui::ViewModel* view_model = nullptr;
  const Layout* layout = nullptr;
  const design_tokens::Tokens* tokens = nullptr;
  const TextShaper* shaper = nullptr;
  const StringCatalogue* catalogue = nullptr;
  std::int64_t now_us = 0;
  Interaction interaction;
  float chrome_alpha = 0;
  Size viewport;
  Rect video_rect;
  float pixel_density = 1;
  const CaptionFonts* caption_fonts = nullptr;
  const std::vector<umbra::player::TextCue>* captions = nullptr;
  std::int64_t media_time_us = 0;
  penumbra::CaptionPreferences caption_preferences;
  CaptionLayoutOptions caption_layout;
};

[[nodiscard]] DrawList Compose(const FrameInput& input);

void PaintMenu(DrawList& list, const MenuLayout& menu, const Style& style,
               const Interaction& interaction, float alpha);

[[nodiscard]] std::int64_t ExtrapolatedPosition(
    const umbra::ui::SeekBarSection& seek_bar, std::int64_t now_us);
[[nodiscard]] double PlayheadFraction(const umbra::ui::SeekBarSection& seek_bar,
                                      std::int64_t position_us);

}

#endif
