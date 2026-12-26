#include "lux/desktop_ui/layout.h"

#include <algorithm>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/strings/str_cat.h"
#include "lux/desktop_ui/geometry.h"
#include "lux/desktop_ui/icons.h"
#include "lux/desktop_ui/strings.h"
#include "lux/desktop_ui/structure.h"
#include "lux/desktop_ui/style.h"
#include "lux/desktop_ui/text_shaper.h"
#include "lux/desktop_ui/text_wrap.h"
#include "umbra/base/error_catalogue.h"
#include "umbra/theme/layout.h"
#include "umbra/ui/types.h"
#include "umbra/ui/view_model.h"

namespace lux::desktop_ui {
namespace {

using umbra::ui::ControlId;
using umbra::ui::ControlKind;
using umbra::ui::ControlView;
using umbra::ui::Slot;

constexpr float kVolumeSliderTargets = 3;
constexpr float kProgressTargets = 3;

float LineHeight(const FontMetrics& metrics, float font_size) {
  return (metrics.ascent + metrics.descent) * font_size;
}

float BaselineIn(const FontMetrics& metrics, float font_size, float top,
                 float height) {
  const float line = LineHeight(metrics, font_size);
  return top + ((height - line) / 2) + (metrics.ascent * font_size);
}

ControlLayout PlaceControl(const ControlView& control, const Rect& hit,
                           const Style& style, bool rtl) {
  ControlLayout placed;
  placed.rtl = rtl;
  placed.id = control.id;
  placed.kind = control.kind;
  placed.hit = hit;
  placed.icon_id = IconFromToken(control.icon_token);
  placed.slider = control.kind == ControlKind::kSlider;
  if (placed.slider) {
    const float inset = style.medium / 2;
    placed.track = Rect{hit.x + inset, hit.Centre().y - (style.tight / 2),
                        hit.width - (2 * inset), style.tight};
  } else {
    const float side = style.large;
    placed.icon = Rect{hit.Centre().x - (side / 2), hit.Centre().y - (side / 2),
                       side, side};
  }
  return placed;
}

TextBlock MakeBlock(const TextShaper& shaper, const StringCatalogue& catalogue,
                    std::string text, float font_size) {
  TextBlock block;
  block.shaped = shaper.Shape(text, catalogue.Direction());
  block.text = std::move(text);
  block.font_size = font_size;
  return block;
}

std::vector<TextBlock> MakeWrappedBlocks(const TextShaper& shaper,
                                         const StringCatalogue& catalogue,
                                         const std::string& text,
                                         float font_size, float max_width) {
  std::vector<TextBlock> blocks;
  for (std::string& line :
       WrapText(shaper, catalogue.Direction(), text, font_size, max_width)) {
    blocks.push_back(MakeBlock(shaper, catalogue, std::move(line), font_size));
  }
  return blocks;
}

float WidestLine(const std::vector<TextBlock>& blocks) {
  float widest = 0;
  for (const TextBlock& block : blocks) {
    widest = std::max(widest, block.shaped.advance * block.font_size);
  }
  return widest;
}

bool ShowsLabel(ControlId id) {
  return id == ControlId::kLive || id == ControlId::kAdLearnMore;
}

float LabelledWidth(const LayoutInput& input, const Style& style,
                    std::initializer_list<std::string_view> keys) {
  float widest = 0;
  for (const std::string_view key : keys) {
    const TextBlock block =
        MakeBlock(*input.shaper, *input.catalogue,
                  input.catalogue->Resolve(key, {}), style.font_body);
    widest = std::max(widest, block.shaped.advance * block.font_size);
  }
  return (2 * style.medium) + style.large + style.small + widest;
}

float ControlWidth(const ControlView& control, const LayoutInput& input,
                   const Style& style) {
  if (control.id == ControlId::kLive) {
    return LabelledWidth(input, style, {"control.live", "control.go_live"});
  }
  if (ShowsLabel(control.id)) {
    return LabelledWidth(input, style, {control.label_key});
  }
  return control.kind == ControlKind::kSlider
             ? style.target * kVolumeSliderTargets
             : style.target;
}

ControlLayout PlaceAny(const ControlView& control, const Rect& hit,
                       const LayoutInput& input, const Style& style,
                       const FontMetrics& metrics) {
  const bool rtl = input.view_model->modes.control_bar_rtl;
  ControlLayout placed = PlaceControl(control, hit, style, rtl);
  if (!ShowsLabel(control.id)) {
    return placed;
  }
  placed.icon =
      Rect{hit.FromStart(style.medium, style.large, rtl),
           hit.Centre().y - (style.large / 2), style.large, style.large};
  TextBlock label = MakeBlock(*input.shaper, *input.catalogue,
                              input.catalogue->Resolve(control.label_key, {}),
                              style.font_body);
  label.origin =
      Point{hit.FromStart(style.medium + style.large + style.small,
                          label.shaped.advance * label.font_size, rtl),
            BaselineIn(metrics, style.font_body, hit.y, hit.height)};
  placed.label = std::move(label);
  return placed;
}

std::string ErrorCategoryName(umbra::base::ErrorCode code) {
  const umbra::base::ErrorCatalogueEntry* entry = umbra::base::FindError(code);
  if (entry == nullptr) {
    return "other";
  }
  if (entry->category == umbra::base::ErrorCategory::kNetwork) {
    return "network";
  }
  if (entry->category == umbra::base::ErrorCategory::kDecode) {
    return "decode";
  }
  return "other";
}

std::optional<ErrorLayout> PlaceError(const LayoutInput& input,
                                      const Style& style,
                                      float layout_band_height) {
  const umbra::ui::ModesSection& modes = input.view_model->modes;
  if (!modes.error.has_value()) {
    return std::nullopt;
  }
  const FontMetrics metrics = input.shaper->Metrics();
  const float max_content_width =
      input.viewport.width - (2 * style.medium) - (2 * style.large);
  ErrorLayout error;
  error.title = MakeWrappedBlocks(*input.shaper, *input.catalogue,
                                  input.catalogue->Resolve("error.title", {}),
                                  style.font_title, max_content_width);
  error.message = MakeWrappedBlocks(
      *input.shaper, *input.catalogue,
      input.catalogue->Resolve(
          "error.message",
          {umbra::ui::TextArg{.name = "category",
                              .value = ErrorCategoryName(modes.error->code)},
           umbra::ui::TextArg{
               .name = "code",
               .value = static_cast<std::int64_t>(modes.error->code)}}),
      style.font_body, max_content_width);
  const float content_width =
      std::max(WidestLine(error.title), WidestLine(error.message));
  const float panel_width =
      std::max(0.0F, std::min(content_width + (2 * style.large),
                              input.viewport.width - (2 * style.medium)));
  const float title_line = LineHeight(metrics, style.font_title);
  const float message_line = LineHeight(metrics, style.font_body);
  const float title_height =
      title_line * static_cast<float>(error.title.size());
  const float message_height =
      message_line * static_cast<float>(error.message.size());
  const float panel_height = style.large + style.target + style.medium +
                             title_height + style.small + message_height +
                             style.large;
  const float free_height = input.viewport.height - layout_band_height;
  error.panel = Rect{(input.viewport.width - panel_width) / 2,
                     std::max(0.0F, (free_height - panel_height) / 2),
                     panel_width, panel_height};
  const bool mirrored = modes.rtl;
  const auto start_x = [&](float width) {
    return mirrored ? error.panel.Right() - style.large - width
                    : error.panel.x + style.large;
  };
  error.icon = Rect{start_x(style.target), error.panel.y + style.large,
                    style.target, style.target};
  float top = error.icon.Bottom() + style.medium;
  for (TextBlock& line : error.title) {
    line.origin = Point{start_x(line.shaped.advance * line.font_size),
                        top + (metrics.ascent * style.font_title)};
    top += title_line;
  }
  top += style.small;
  for (TextBlock& line : error.message) {
    line.origin = Point{start_x(line.shaped.advance * line.font_size),
                        top + (metrics.ascent * style.font_body)};
    top += message_line;
  }
  return error;
}

void PlaceAdElements(Layout& layout, const LayoutInput& input,
                     const Style& style, const FontMetrics& metrics, float pad,
                     float seek_height) {
  const umbra::ui::ModesSection& modes = input.view_model->modes;
  if (!modes.ad_active) {
    return;
  }
  const float width = input.viewport.width;
  const float seek_y = layout.band.y + style.small;
  const float baseline =
      BaselineIn(metrics, style.font_body, seek_y, seek_height);
  layout.provider_reserved = Rect{0, 0, width, layout.band.y};
  if (modes.ad_show_pod_position && modes.ad_pod_size > 0) {
    const std::string text = input.catalogue->Resolve(
        "ad.pod_position",
        {umbra::ui::TextArg{
             .name = "index",
             .value = static_cast<std::int64_t>(modes.ad_pod_index)},
         umbra::ui::TextArg{
             .name = "count",
             .value = static_cast<std::int64_t>(modes.ad_pod_size)}});
    TextBlock block =
        MakeBlock(*input.shaper, *input.catalogue, text, style.font_body);
    block.origin =
        Point{layout.band.FromStart(pad, block.shaped.advance * block.font_size,
                                    modes.control_bar_rtl),
              baseline};
    layout.ad_position = std::move(block);
  }
  if (modes.ad_show_countdown && modes.ad_countdown_seconds > 0) {
    const std::string text = input.catalogue->Resolve(
        "ad.countdown",
        {umbra::ui::TextArg{.name = "seconds",
                            .value = modes.ad_countdown_seconds}});
    TextBlock block =
        MakeBlock(*input.shaper, *input.catalogue, text, style.font_body);
    const float text_width = block.shaped.advance * style.font_body;
    block.origin =
        Point{layout.band.FromStart(pad, text_width, !modes.control_bar_rtl),
              baseline};
    layout.ad_countdown = std::move(block);
  }
}

void PlaceContentElements(Layout& layout, const LayoutInput& input,
                          const Style& style, float band_height) {
  const umbra::ui::ModesSection& modes = input.view_model->modes;
  if (modes.ad_active) {
    return;
  }
  layout.error = PlaceError(input, style, band_height);
  if (modes.spinner) {
    SpinnerLayout spinner;
    spinner.centre = Point{input.viewport.width / 2, input.viewport.height / 2};
    spinner.radius = style.target / 2;
    spinner.dot = style.small;
    layout.spinner = spinner;
  }
}

void ReserveDigits(std::string& text) {
  for (char& character : text) {
    if (character >= '0' && character <= '9') {
      character = '0';
    }
  }
}

std::string LiveClockText(const umbra::ui::SeekBarSection& seek_bar,
                          std::int64_t position_us,
                          const StringCatalogue& catalogue, bool reserve) {
  if (seek_bar.at_live_edge && !reserve) {
    return {};
  }
  const std::int64_t span = seek_bar.window_end_us - seek_bar.window_start_us;
  const std::int64_t behind =
      reserve ? span
              : std::max<std::int64_t>(seek_bar.window_end_us - position_us, 0);
  std::string text = FormatClock(behind, behind >= kMicrosecondsPerHour);
  if (reserve) {
    ReserveDigits(text);
  }
  return catalogue.Resolve(
      "time.behind_live",
      {umbra::ui::TextArg{.name = "clock", .value = std::move(text)}});
}

enum class ElementKind { kControl, kSeek, kTime, kSpace };

struct Element {
  ElementKind kind = ElementKind::kSpace;
  const ControlView* control = nullptr;
  TimeSide side = TimeSide::kPrimary;
  float width = 0;
};

struct RowPlan {
  std::vector<Element> start;
  std::optional<Element> flex;
  std::vector<Element> end;
  bool split = false;
};

struct RegionPlan {
  std::vector<RowPlan> rows;
  std::string surface;
};

float Total(const std::vector<Element>& elements, float gap) {
  float total = 0;
  for (const Element& element : elements) {
    total += element.width;
  }
  if (!elements.empty()) {
    total += gap * static_cast<float>(elements.size() - 1);
  }
  return total;
}

bool HoldsContent(const umbra::ui::LayoutRowView& row) {
  return std::ranges::any_of(row.items, [](const auto& item) {
    return item.kind != umbra::theme::LayoutItemKind::kSpacer &&
           item.kind != umbra::theme::LayoutItemKind::kTitle;
  });
}

umbra::ui::LayoutItemView Item(umbra::theme::LayoutItemKind kind, bool grow) {
  return umbra::ui::LayoutItemView{
      .kind = kind, .slot = {}, .grow = grow, .controls = {}};
}

Element ControlElement(ElementKind kind, const ControlView* control,
                       float width) {
  return Element{.kind = kind,
                 .control = control,
                 .side = TimeSide::kPrimary,
                 .width = width};
}

std::vector<umbra::ui::LayoutRegionView> TwoRows(
    const std::vector<ControlView>& controls) {
  using umbra::theme::LayoutItemKind;
  using umbra::ui::LayoutItemView;
  LayoutItemView progress = Item(LayoutItemKind::kProgress, true);
  LayoutItemView leading = Item(LayoutItemKind::kSlot, false);
  LayoutItemView trailing = Item(LayoutItemKind::kSlot, false);
  for (const ControlView& control : controls) {
    LayoutItemView* item = &trailing;
    if (control.slot == Slot::kProgress) {
      item = &progress;
    } else if (control.slot == Slot::kLeading) {
      item = &leading;
    }
    item->controls.push_back(control.id);
  }
  return {umbra::ui::LayoutRegionView{
      .name = "bottom",
      .surface = "band",
      .rows = {
          umbra::ui::LayoutRowView{.items = {std::move(progress)}},
          umbra::ui::LayoutRowView{
              .items = {
                  std::move(leading), Item(LayoutItemKind::kTimePrimary, false),
                  Item(LayoutItemKind::kSpacer, true), std::move(trailing)}}}}};
}

class Packer {
 public:
  explicit Packer(const LayoutInput& input)
      : input_(&input),
        style_(input.style),
        view_model_(input.view_model),
        metrics_(input.shaper->Metrics()),
        rtl_(input.view_model->modes.control_bar_rtl) {}

  Layout Run() {
    layout_.viewport = input_->viewport;
    const std::vector<umbra::ui::LayoutRegionView> regions =
        view_model_->layout.active ? view_model_->layout.regions
                                   : TwoRows(view_model_->controls.controls);
    has_clock_ = std::ranges::any_of(
        view_model_->controls.controls, [](const ControlView& control) {
          return control.visible && control.id == ControlId::kSeekBar;
        });
    layout_.combined_time =
        !HasItem(regions, umbra::theme::LayoutItemKind::kTimePrimary) ||
        !HasItem(regions, umbra::theme::LayoutItemKind::kTimeSecondary);
    RegionPlan top = Plan(regions, "top");
    RegionPlan centre = Plan(regions, "centre");
    RegionPlan bottom = Plan(regions, "bottom");
    RegionPlan edge = Plan(regions, "edge");
    PlaceAdBand(bottom.rows.empty() && !edge.rows.empty() ? edge : bottom);
    for (RegionPlan* region : {&top, &centre, &bottom, &edge}) {
      Wrap(*region);
    }
    PlaceRegions(top, centre, bottom, edge);
    PlaceContentElements(layout_, *input_, *style_, layout_.band.height);
    layout_.menu = PlaceMenu(*input_, layout_);
    return std::move(layout_);
  }

 private:
  static bool HasItem(const std::vector<umbra::ui::LayoutRegionView>& regions,
                      umbra::theme::LayoutItemKind kind) {
    return std::ranges::any_of(regions, [kind](const auto& region) {
      return std::ranges::any_of(region.rows, [kind](const auto& row) {
        return std::ranges::any_of(
            row.items, [kind](const auto& item) { return item.kind == kind; });
      });
    });
  }

  [[nodiscard]] const ControlView* Visible(ControlId id) const {
    const ControlView* control =
        umbra::ui::FindControl(view_model_->controls.controls, id);
    return control != nullptr && control->visible ? control : nullptr;
  }

  [[nodiscard]] const ControlView* Placed(ControlId id) const {
    if (id == ControlId::kSeekBar && view_model_->progress.visible) {
      return umbra::ui::FindControl(view_model_->controls.controls, id);
    }
    return Visible(id);
  }

  [[nodiscard]] float ClockWidth(TimeSide side) const {
    const std::string text =
        TimeText(view_model_->seek_bar, view_model_->progress.time_mode, side,
                 layout_.combined_time, 0, *input_->catalogue, true);
    return text.empty()
               ? 0.0F
               : input_->shaper->ShapeClock(text).advance * style_->font_body;
  }

  [[nodiscard]] std::vector<Element> Elements(
      const umbra::ui::LayoutItemView& item) const {
    using umbra::theme::LayoutItemKind;
    std::vector<Element> elements;
    switch (item.kind) {
      case LayoutItemKind::kProgress:
      case LayoutItemKind::kSlot:
        for (const ControlId id : item.controls) {
          const ControlView* control = Placed(id);
          if (control == nullptr) {
            continue;
          }
          const bool seek = id == ControlId::kSeekBar;
          elements.push_back(ControlElement(
              seek ? ElementKind::kSeek : ElementKind::kControl, control,
              seek ? style_->target * kProgressTargets
                   : ControlWidth(*control, *input_, *style_)));
        }
        break;
      case LayoutItemKind::kTimePrimary:
      case LayoutItemKind::kTimeSecondary: {
        const TimeSide side =
            layout_.combined_time || item.kind == LayoutItemKind::kTimePrimary
                ? TimeSide::kPrimary
                : TimeSide::kSecondary;
        const float width = has_clock_ ? ClockWidth(side) : 0.0F;
        if (width > 0) {
          elements.push_back(Element{.kind = ElementKind::kTime,
                                     .control = nullptr,
                                     .side = side,
                                     .width = width});
        }
        break;
      }
      case LayoutItemKind::kSpacer:
        if (!item.grow) {
          elements.push_back(
              ControlElement(ElementKind::kSpace, nullptr, style_->small));
        }
        break;
      case LayoutItemKind::kTitle:
        break;
    }
    return elements;
  }

  [[nodiscard]] RowPlan PlanRow(const umbra::ui::LayoutRowView& row) const {
    using umbra::theme::LayoutItemKind;
    const bool grows = std::ranges::any_of(
        row.items, [](const auto& item) { return item.grow; });
    RowPlan plan;
    for (const umbra::ui::LayoutItemView& item : row.items) {
      std::vector<Element> elements = Elements(item);
      const bool flexes =
          !plan.split &&
          (grows ? item.grow : item.kind == LayoutItemKind::kProgress);
      std::vector<Element>& side = plan.split ? plan.end : plan.start;
      if (!flexes) {
        side.insert(side.end(), elements.begin(), elements.end());
        continue;
      }
      plan.split = true;
      if (item.kind == LayoutItemKind::kProgress && !elements.empty()) {
        plan.flex = elements.front();
      } else if (item.kind == LayoutItemKind::kSlot) {
        plan.start.insert(plan.start.end(), elements.begin(), elements.end());
      } else {
        plan.end.insert(plan.end.end(), elements.begin(), elements.end());
      }
    }
    return plan;
  }

  [[nodiscard]] RegionPlan Plan(
      const std::vector<umbra::ui::LayoutRegionView>& regions,
      std::string_view name) const {
    RegionPlan plan;
    for (const umbra::ui::LayoutRegionView& region : regions) {
      if (region.name != name) {
        continue;
      }
      plan.surface = region.surface;
      for (const umbra::ui::LayoutRowView& row : region.rows) {
        if (HoldsContent(row)) {
          plan.rows.push_back(PlanRow(row));
        }
      }
    }
    return plan;
  }

  void PlaceAdBand(RegionPlan& region) const {
    for (const ControlId id : view_model_->layout.ad_band) {
      const ControlView* control = Visible(id);
      if (control == nullptr) {
        continue;
      }
      if (region.rows.empty()) {
        RowPlan row;
        row.split = true;
        region.rows.push_back(std::move(row));
      }
      std::vector<Element>& side = id == ControlId::kSkipAd
                                       ? region.rows.back().end
                                       : region.rows.back().start;
      side.push_back(ControlElement(ElementKind::kControl, control,
                                    ControlWidth(*control, *input_, *style_)));
    }
    ReserveAdStatusRow(region);
  }

  void ReserveAdStatusRow(RegionPlan& region) const {
    const umbra::ui::ModesSection& modes = view_model_->modes;
    if (!modes.ad_active ||
        !(modes.ad_show_countdown || modes.ad_show_pod_position)) {
      return;
    }
    if (!region.rows.empty()) {
      const RowPlan& first = region.rows.front();
      if (first.start.empty() && first.end.empty() && !first.flex.has_value()) {
        return;
      }
    }
    region.rows.insert(region.rows.begin(), RowPlan{});
  }

  [[nodiscard]] float RowsHeight(const RegionPlan& region) const {
    return style_->target * static_cast<float>(region.rows.size());
  }

  [[nodiscard]] float PaddedHeight(const RegionPlan& region) const {
    return region.rows.empty()
               ? 0.0F
               : style_->small + RowsHeight(region) + style_->small;
  }

  void AddSurface(const RegionPlan& region, const Rect& area,
                  std::string_view name) {
    if (!region.surface.empty() && !area.Empty()) {
      layout_.surfaces.push_back(
          SurfaceArea{.area = area, .surface = region.surface, .region = name});
    }
  }

  void PlaceRows(const RegionPlan& region, float top, bool centred, bool flush,
                 std::string_view name) {
    region_ = name;
    for (const RowPlan& row : region.rows) {
      PlaceRow(row, top, centred, flush);
      top += style_->target;
    }
  }

  void PlaceRegions(const RegionPlan& top, const RegionPlan& centre,
                    const RegionPlan& bottom, const RegionPlan& edge) {
    const float width = input_->viewport.width;
    const float height = input_->viewport.height;
    const float edge_height = RowsHeight(edge);
    const float bottom_height = PaddedHeight(bottom);
    const float bottom_y =
        std::max(height - edge_height - bottom_height, -style_->small);
    layout_.band = Rect{0, bottom_y, width, bottom_height + edge_height};
    PlaceAdElements(layout_, *input_, *style_, metrics_, style_->medium,
                    style_->target);
    const Rect top_area{0, 0, width, PaddedHeight(top)};
    const float centre_height = RowsHeight(centre);
    const Rect centre_area{0, (height - centre_height) / 2, width,
                           centre_height};
    AddSurface(top, top_area, "top");
    AddSurface(centre, centre_area, "centre");
    AddSurface(bottom, Rect{0, bottom_y, width, bottom_height}, "bottom");
    AddSurface(edge, Rect{0, height - edge_height, width, edge_height}, "edge");
    if (view_model_->modes.ad_active && bottom.surface.empty() &&
        edge.surface.empty() && !layout_.band.Empty()) {
      layout_.surfaces.push_back(
          SurfaceArea{.area = layout_.band, .surface = {}, .region = "bottom"});
    }
    for (const Rect& area : {top_area, centre_area}) {
      if (!area.Empty()) {
        layout_.areas.push_back(area);
      }
    }
    PlaceRows(top, style_->small, false, false, "top");
    PlaceRows(centre, centre_area.y, true, false, "centre");
    PlaceRows(bottom, bottom_y + style_->small, false, false, "bottom");
    PlaceRows(edge, height - edge_height, false, true, "edge");
  }

  [[nodiscard]] float RowWidth(const RowPlan& row) const {
    const float gap = style_->tight;
    float width = Total(row.start, gap);
    if (!row.end.empty()) {
      width += Total(row.end, gap) + gap;
    }
    if (row.flex.has_value()) {
      width += row.flex->width + gap;
    }
    return width;
  }

  [[nodiscard]] bool Shrink(RowPlan& row, float budget) const {
    RowPlan narrowed = row;
    float excess = RowWidth(narrowed) - budget;
    for (std::vector<Element>* side : {&narrowed.start, &narrowed.end}) {
      for (Element& element : *side) {
        if (excess > 0 && element.control != nullptr &&
            element.control->kind == ControlKind::kSlider) {
          const float cut = std::min(excess, element.width - style_->target);
          element.width -= cut;
          excess -= cut;
        }
      }
    }
    if (excess > 0) {
      return false;
    }
    row = std::move(narrowed);
    return true;
  }

  void WrapControls(const RowPlan& row, float budget,
                    std::vector<RowPlan>& lines) const {
    RowPlan line;
    line.split = row.split;
    const auto add = [&](std::vector<Element> RowPlan::* side,
                         const Element& element) {
      RowPlan longer = line;
      (longer.*side).push_back(element);
      if (Shrink(longer, budget) || (line.start.empty() && line.end.empty())) {
        line = std::move(longer);
        return;
      }
      lines.push_back(std::move(line));
      line = RowPlan{};
      line.split = row.split;
      (line.*side).push_back(element);
    };
    for (const Element& element : row.start) {
      add(&RowPlan::start, element);
    }
    for (const Element& element : row.end) {
      add(&RowPlan::end, element);
    }
    lines.push_back(std::move(line));
  }

  void WrapRow(RowPlan row, float budget, std::vector<RowPlan>& lines) const {
    const bool alone = row.start.empty() && row.end.empty();
    if (alone || Shrink(row, budget)) {
      lines.push_back(std::move(row));
      return;
    }
    if (row.flex.has_value()) {
      RowPlan progress;
      progress.flex = row.flex;
      progress.split = true;
      lines.push_back(std::move(progress));
      row.flex.reset();
      if (Shrink(row, budget)) {
        lines.push_back(std::move(row));
        return;
      }
    }
    for (std::vector<Element>* side : {&row.end, &row.start}) {
      const auto removed = std::erase_if(*side, [](const Element& element) {
        return element.kind == ElementKind::kTime;
      });
      if (removed > 0 && Shrink(row, budget)) {
        lines.push_back(std::move(row));
        return;
      }
    }
    WrapControls(row, budget, lines);
  }

  void Wrap(RegionPlan& region) const {
    const float budget = input_->viewport.width - (2 * style_->medium);
    std::vector<RowPlan> lines;
    for (RowPlan& row : region.rows) {
      WrapRow(std::move(row), budget, lines);
    }
    region.rows = std::move(lines);
  }

  void PlaceElement(const Element& element, const Rect& hit) {
    switch (element.kind) {
      case ElementKind::kControl:
        layout_.controls.push_back(
            PlaceAny(*element.control, hit, *input_, *style_, metrics_));
        layout_.controls.back().region = region_;
        break;
      case ElementKind::kSeek:
        layout_.controls.push_back(
            PlaceControl(*element.control, hit, *style_, rtl_));
        layout_.controls.back().region = region_;
        break;
      case ElementKind::kTime: {
        const bool primary = element.side == TimeSide::kPrimary;
        (primary ? layout_.time_box : layout_.secondary_time_box) = hit;
        (primary ? layout_.time_baseline : layout_.secondary_time_baseline) =
            BaselineIn(metrics_, style_->font_body, hit.y, hit.height);
        layout_.time_font_size = style_->font_body;
        (primary ? layout_.time_region : layout_.secondary_time_region) =
            region_;
        break;
      }
      case ElementKind::kSpace:
        break;
    }
  }

  void PlaceSide(const std::vector<Element>& elements, const Rect& row,
                 float cursor) {
    for (const Element& element : elements) {
      PlaceElement(element, Rect{row.FromStart(cursor, element.width, rtl_),
                                 row.y, element.width, row.height});
      cursor += element.width + style_->tight;
    }
  }

  void PlaceRow(const RowPlan& plan, float y, bool centred, bool flush) {
    const Rect row{0, y, input_->viewport.width, style_->target};
    const bool seek_only =
        plan.flex.has_value() && plan.start.empty() && plan.end.empty();
    const float pad = flush && seek_only ? 0.0F : style_->medium;
    const float gap = style_->tight;
    const float right = row.width - pad;
    const std::vector<Element>& start = plan.start;
    const std::vector<Element>& end = plan.end;
    const float end_width = Total(end, gap);
    const float start_width = Total(start, gap);
    if (centred && !plan.split) {
      PlaceSide(start, row, (row.width - start_width) / 2);
      return;
    }
    PlaceSide(start, row, pad);
    if (plan.flex.has_value()) {
      const float from = pad + start_width + (start.empty() ? 0.0F : gap);
      const float to = right - end_width - (end.empty() ? 0.0F : gap);
      const float width = std::max(0.0F, to - from);
      PlaceElement(*plan.flex, Rect{row.FromStart(from, width, rtl_), row.y,
                                    width, row.height});
      if (flush) {
        Rect& track = layout_.controls.back().track;
        track.y = row.Bottom() - track.height;
      }
    }
    PlaceSide(end, row, right - end_width);
  }

  const LayoutInput* input_;
  const Style* style_;
  const umbra::ui::ViewModel* view_model_;
  FontMetrics metrics_;
  bool rtl_;
  std::string_view region_;
  bool has_clock_ = false;
  Layout layout_;
};

}

const ControlLayout* Layout::Find(ControlId id) const {
  for (const ControlLayout& control : controls) {
    if (control.id == id) {
      return &control;
    }
  }
  return nullptr;
}

std::optional<ControlId> Layout::HitTest(Point point) const {
  for (const ControlLayout& control : controls) {
    if (control.hit.Contains(point)) {
      return control.id;
    }
  }
  return std::nullopt;
}

bool Layout::IntersectsProviderReserved(const Rect& view) const {
  return !view.Intersected(provider_reserved).Empty();
}

double SliderFraction(const ControlLayout& control, float x) {
  if (control.track.width <= 0) {
    return 0;
  }
  const float offset =
      control.rtl ? control.track.Right() - x : x - control.track.x;
  return std::clamp(static_cast<double>(offset / control.track.width), 0.0,
                    1.0);
}

std::string ClockText(const umbra::ui::SeekBarSection& seek_bar,
                      std::int64_t position_us,
                      const StringCatalogue& catalogue, bool reserve) {
  if (seek_bar.live) {
    return LiveClockText(seek_bar, position_us, catalogue, reserve);
  }
  const bool with_hours =
      seek_bar.duration_known && seek_bar.duration_us >= kMicrosecondsPerHour;
  const std::string elapsed = FormatClock(position_us, with_hours);
  const std::string total = FormatClock(
      seek_bar.duration_known ? seek_bar.duration_us : 0, with_hours);
  std::string text = absl::StrCat(elapsed, " / ", total);
  if (reserve) {
    ReserveDigits(text);
  }
  return text;
}

bool Layout::InBand(Point point) const {
  return band.Contains(point) ||
         std::ranges::any_of(
             areas, [point](const Rect& area) { return area.Contains(point); });
}

std::string TimeText(const umbra::ui::SeekBarSection& seek_bar,
                     umbra::ui::TimeMode mode, TimeSide side, bool combined,
                     std::int64_t position_us, const StringCatalogue& catalogue,
                     bool reserve) {
  const bool primary = side == TimeSide::kPrimary;
  if (seek_bar.live) {
    return primary ? LiveClockText(seek_bar, position_us, catalogue, reserve)
                   : std::string();
  }
  const bool with_hours =
      seek_bar.duration_known && seek_bar.duration_us >= kMicrosecondsPerHour;
  const std::int64_t duration =
      seek_bar.duration_known ? seek_bar.duration_us : 0;
  const std::string elapsed = FormatClock(position_us, with_hours);
  const std::string total = FormatClock(duration, with_hours);
  const std::string remaining = absl::StrCat(
      "-", FormatClock(std::max<std::int64_t>(duration - position_us, 0),
                       with_hours));
  std::string text;
  switch (mode) {
    case umbra::ui::TimeMode::kElapsedTotal:
      text = primary ? absl::StrCat(elapsed, " / ", total) : std::string();
      break;
    case umbra::ui::TimeMode::kElapsedRemaining:
      text = primary ? absl::StrCat(elapsed, " / ", remaining) : std::string();
      break;
    case umbra::ui::TimeMode::kSplitTotal:
    case umbra::ui::TimeMode::kSplitRemaining: {
      const std::string& far_end =
          mode == umbra::ui::TimeMode::kSplitTotal ? total : remaining;
      if (!primary) {
        text = far_end;
      } else {
        text = combined ? absl::StrCat(elapsed, " / ", far_end) : elapsed;
      }
      break;
    }
    case umbra::ui::TimeMode::kRemaining:
      text = primary ? remaining : std::string();
      break;
  }
  if (reserve) {
    ReserveDigits(text);
  }
  return text;
}

Layout ComputeLayout(const LayoutInput& input) { return Packer(input).Run(); }

}
