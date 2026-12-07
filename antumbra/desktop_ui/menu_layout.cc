#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "lux/desktop_ui/geometry.h"
#include "lux/desktop_ui/layout.h"
#include "lux/desktop_ui/strings.h"
#include "lux/desktop_ui/style.h"
#include "lux/desktop_ui/text_shaper.h"
#include "umbra/ui/types.h"
#include "umbra/ui/view_model.h"

namespace lux::desktop_ui {
namespace {

using umbra::ui::ControlId;
using umbra::ui::MenuItemKind;
using umbra::ui::MenuNode;

constexpr float kMinimumPanelTargets = 3;

struct Metrics {
  const LayoutInput* input = nullptr;
  const Style* style = nullptr;
  FontMetrics font;
  bool mirrored = false;
};

struct Level {
  const MenuNode* node = nullptr;
  const MenuNode* parent = nullptr;
};

std::optional<Level> LevelOf(const umbra::ui::MenuSection& menu) {
  if (!menu.open || menu.root == nullptr) {
    return std::nullopt;
  }
  Level level{.node = menu.root.get(), .parent = nullptr};
  for (const std::uint32_t index : menu.path) {
    if (index >= level.node->children.size()) {
      return std::nullopt;
    }
    level.parent = level.node;
    level.node = &level.node->children[index];
  }
  if (level.node->children.empty()) {
    return std::nullopt;
  }
  return level;
}

TextBlock BlockOf(const Metrics& metrics, std::string text, float font_size) {
  TextBlock block;
  block.shaped =
      metrics.input->shaper->Shape(text, metrics.input->catalogue->Direction());
  block.text = std::move(text);
  block.font_size = font_size;
  return block;
}

float WidthOf(const TextBlock& block) {
  return block.shaped.advance * block.font_size;
}

float BaselineOf(const Metrics& metrics, float top, float height) {
  const float size = metrics.style->font_body;
  const float line = (metrics.font.ascent + metrics.font.descent) * size;
  return top + ((height - line) / 2) + (metrics.font.ascent * size);
}

std::string LabelOf(const Metrics& metrics, const MenuNode& node) {
  return metrics.input->catalogue->Resolve(node.label_key, node.label_args);
}

std::string ValueOf(const Metrics& metrics, const MenuNode& node) {
  for (const MenuNode& child : node.children) {
    if (child.selected && child.kind == MenuItemKind::kChoice) {
      return LabelOf(metrics, child);
    }
  }
  return {};
}

struct Draft {
  MenuRowLayout row;
  float needed = 0;
};

Draft DraftItem(const Metrics& metrics, const MenuNode& node,
                std::int32_t index) {
  const Style& style = *metrics.style;
  Draft draft;
  draft.row.item = index;
  draft.row.selected = node.selected;
  draft.row.label = BlockOf(metrics, LabelOf(metrics, node), style.font_body);
  float needed = style.medium + style.large + style.small +
                 WidthOf(draft.row.label) + style.medium;
  if (node.kind == MenuItemKind::kSubmenu) {
    draft.row.marker = BlockOf(metrics, "\u203A", style.font_body);
    needed += style.small + WidthOf(*draft.row.marker);
    const std::string value = ValueOf(metrics, node);
    if (!value.empty()) {
      draft.row.value = BlockOf(metrics, value, style.font_body);
      needed += style.medium + WidthOf(*draft.row.value);
    }
  }
  draft.needed = needed;
  return draft;
}

Draft DraftHeader(const Metrics& metrics, const MenuNode& parent) {
  const Style& style = *metrics.style;
  Draft draft;
  draft.row.header = true;
  draft.row.label = BlockOf(metrics, LabelOf(metrics, parent), style.font_body);
  draft.row.marker = BlockOf(metrics, "\u2039", style.font_body);
  draft.needed = style.medium + style.large + style.small +
                 WidthOf(draft.row.label) + style.medium;
  return draft;
}

float StartX(const Metrics& metrics, const Rect& row, float offset,
             float width) {
  return metrics.mirrored ? row.Right() - offset - width : row.x + offset;
}

float EndX(const Metrics& metrics, const Rect& row, float offset, float width) {
  return metrics.mirrored ? row.x + offset : row.Right() - offset - width;
}

void PlaceRow(const Metrics& metrics, MenuRowLayout& row) {
  const Style& style = *metrics.style;
  const float baseline = BaselineOf(metrics, row.hit.y, row.hit.height);
  const float label_offset = style.medium + style.large + style.small;
  const float label_width = WidthOf(row.label);
  row.label.origin =
      Point{StartX(metrics, row.hit, label_offset, label_width), baseline};
  if (row.header) {
    const float width = row.marker.has_value() ? WidthOf(*row.marker) : 0;
    if (row.marker.has_value()) {
      row.marker->origin =
          Point{StartX(metrics, row.hit,
                       style.medium + ((style.large - width) / 2), width),
                baseline};
    }
    return;
  }
  if (row.selected) {
    row.check =
        Rect{StartX(metrics, row.hit, style.medium, style.large),
             row.hit.Centre().y - (style.large / 2), style.large, style.large};
  }
  float trailing = style.medium;
  if (row.marker.has_value()) {
    const float width = WidthOf(*row.marker);
    row.marker->origin =
        Point{EndX(metrics, row.hit, trailing, width), baseline};
    trailing += width + style.small;
  }
  if (row.value.has_value()) {
    const float width = WidthOf(*row.value);
    row.value->origin =
        Point{EndX(metrics, row.hit, trailing, width), baseline};
  }
}

std::pair<std::size_t, std::size_t> VisibleItems(std::size_t count,
                                                 std::size_t capacity,
                                                 std::size_t highlighted) {
  if (count <= capacity) {
    return {0, count};
  }
  const std::size_t half = capacity / 2;
  const std::size_t first =
      std::min(highlighted > half ? highlighted - half : 0, count - capacity);
  return {first, first + capacity};
}

}

std::optional<std::size_t> MenuLayout::HitRow(Point point) const {
  for (std::size_t index = 0; index < rows.size(); ++index) {
    if (rows[index].hit.Contains(point)) {
      return index;
    }
  }
  return std::nullopt;
}

std::optional<MenuLayout> PlaceMenu(const LayoutInput& input,
                                    const Layout& layout) {
  const umbra::ui::ViewModel& view_model = *input.view_model;
  if (view_model.modes.ad_active) {
    return std::nullopt;
  }
  const std::optional<Level> level = LevelOf(view_model.menu);
  if (!level.has_value()) {
    return std::nullopt;
  }
  const Style style = StyleOf(*input.tokens);
  Metrics metrics;
  metrics.input = &input;
  metrics.style = &style;
  metrics.font = input.shaper->Metrics();
  metrics.mirrored =
      input.catalogue->Direction() == TextDirection::kRightToLeft;

  std::vector<Draft> items;
  items.reserve(level->node->children.size());
  for (std::size_t index = 0; index < level->node->children.size(); ++index) {
    items.push_back(DraftItem(metrics, level->node->children[index],
                              static_cast<std::int32_t>(index)));
  }
  std::optional<Draft> header;
  if (level->parent != nullptr) {
    header = DraftHeader(metrics, *level->node);
  }

  float needed = style.target * kMinimumPanelTargets;
  for (const Draft& draft : items) {
    needed = std::max(needed, draft.needed);
  }
  if (header.has_value()) {
    needed = std::max(needed, header->needed);
  }
  const float margin = style.medium;
  const float width = std::min(needed, input.viewport.width - (2 * margin));

  const float bottom = layout.band.y - style.small;
  const float available = bottom - margin - (2 * style.small);
  const auto capacity = static_cast<std::size_t>(
      std::max(1.0F, std::floor(available / style.target)));
  const std::size_t header_rows = header.has_value() ? 1 : 0;
  const std::size_t item_capacity =
      capacity > header_rows ? capacity - header_rows : 1;
  const auto [first, last] =
      VisibleItems(items.size(), item_capacity, view_model.menu.highlighted);

  const std::size_t shown = header_rows + (last - first);
  const float height =
      (static_cast<float>(shown) * style.target) + (2 * style.small);
  const ControlLayout* settings = layout.Find(ControlId::kSettings);
  float x = metrics.mirrored ? margin : input.viewport.width - margin - width;
  if (settings != nullptr) {
    x = metrics.mirrored ? settings->hit.x : settings->hit.Right() - width;
  }
  x = std::clamp(x, 0.0F, std::max(0.0F, input.viewport.width - width));

  MenuLayout menu;
  menu.panel = Rect{x, std::max(0.0F, bottom - height), width, height};
  float top = menu.panel.y + style.small;
  const auto place = [&](Draft& draft) {
    draft.row.hit = Rect{menu.panel.x, top, width, style.target};
    PlaceRow(metrics, draft.row);
    top += style.target;
    menu.rows.push_back(std::move(draft.row));
  };
  if (header.has_value()) {
    place(*header);
  }
  for (std::size_t index = first; index < last; ++index) {
    items[index].row.highlighted = index == view_model.menu.highlighted;
    place(items[index]);
  }
  return menu;
}

}
