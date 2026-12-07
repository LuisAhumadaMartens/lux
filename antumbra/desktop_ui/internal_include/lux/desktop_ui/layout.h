#ifndef LUX_DESKTOP_UI_LAYOUT_H_
#define LUX_DESKTOP_UI_LAYOUT_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "lux/design_tokens/design_tokens.h"
#include "lux/desktop_ui/geometry.h"
#include "lux/desktop_ui/icons.h"
#include "lux/desktop_ui/strings.h"
#include "lux/desktop_ui/text_shaper.h"
#include "umbra/ui/types.h"
#include "umbra/ui/view_model.h"

namespace lux::desktop_ui {

struct ControlLayout {
  umbra::ui::ControlId id = umbra::ui::ControlId::kPlayPause;
  umbra::ui::ControlKind kind = umbra::ui::ControlKind::kButton;
  Rect hit;
  Rect icon;
  Rect track;
  IconId icon_id = IconId::kDot;
  bool slider = false;
};

struct TextBlock {
  std::string text;
  ShapedText shaped;
  Point origin;
  float font_size = 0;
};

struct ErrorLayout {
  Rect panel;
  Rect icon;
  std::vector<TextBlock> title;
  std::vector<TextBlock> message;
};

struct SpinnerLayout {
  Point centre;
  float radius = 0;
  float dot = 0;
};

struct MenuRowLayout {
  Rect hit;
  TextBlock label;
  std::optional<TextBlock> value;
  std::optional<TextBlock> marker;
  std::optional<Rect> check;
  std::int32_t item = -1;
  bool header = false;
  bool selected = false;
  bool highlighted = false;
};

struct MenuLayout {
  Rect panel;
  std::vector<MenuRowLayout> rows;

  [[nodiscard]] std::optional<std::size_t> HitRow(Point point) const;
};

struct Layout {
  Size viewport;
  Rect band;
  Rect provider_reserved;
  std::vector<ControlLayout> controls;
  std::optional<Rect> time_box;
  std::optional<TextBlock> ad_position;
  std::optional<TextBlock> ad_countdown;
  float time_baseline = 0;
  float time_font_size = 0;
  std::optional<ErrorLayout> error;
  std::optional<SpinnerLayout> spinner;
  std::optional<MenuLayout> menu;

  [[nodiscard]] const ControlLayout* Find(umbra::ui::ControlId id) const;
  [[nodiscard]] std::optional<umbra::ui::ControlId> HitTest(Point point) const;
  [[nodiscard]] bool InBand(Point point) const { return band.Contains(point); }
  [[nodiscard]] bool IntersectsProviderReserved(const Rect& view) const;
};

struct LayoutInput {
  Size viewport;
  const umbra::ui::ViewModel* view_model = nullptr;
  const design_tokens::Tokens* tokens = nullptr;
  const TextShaper* shaper = nullptr;
  const StringCatalogue* catalogue = nullptr;
};

[[nodiscard]] Layout ComputeLayout(const LayoutInput& input);

[[nodiscard]] std::optional<MenuLayout> PlaceMenu(const LayoutInput& input,
                                                  const Layout& layout);

[[nodiscard]] double SliderFraction(const ControlLayout& control, float x);
[[nodiscard]] std::string ClockText(const umbra::ui::SeekBarSection& seek_bar,
                                    std::int64_t position_us,
                                    const StringCatalogue& catalogue,
                                    bool reserve);

}

#endif
