#include "lux/desktop_ui/compose.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <optional>
#include <ratio>
#include <string>
#include <utility>
#include <vector>

#include "lux/desktop_ui/animation.h"
#include "lux/desktop_ui/draw_list.h"
#include "lux/desktop_ui/generated/icon_ids.h"
#include "lux/desktop_ui/geometry.h"
#include "lux/desktop_ui/layout.h"
#include "lux/desktop_ui/structure.h"
#include "lux/desktop_ui/style.h"
#include "lux/desktop_ui/text_shaper.h"
#include "penumbra/interface/port_types.h"
#include "umbra/observability/log.h"
#include "umbra/player/text_track.h"
#include "umbra/text/caption_layout.h"
#include "umbra/ui/state.h"
#include "umbra/ui/types.h"
#include "umbra/ui/view_model.h"

namespace lux::desktop_ui {
namespace {

using umbra::ui::ControlId;
using umbra::ui::ControlView;
using umbra::ui::Micros;

struct Window {
  Micros start = 0;
  Micros end = 0;
};

umbra::text::CaptionCueLayout CaptionLayoutOf(const umbra::player::TextCue& cue,
                                              Size viewport, float box_height) {
  constexpr double kFullPercent = std::centi::den;
  constexpr double kHalfPercent = kFullPercent / 2;
  if (!std::isfinite(cue.size) || !std::isfinite(cue.position)) {
    LUX_LOG(kText, kWarning) << "Non-finite caption coordinates";
  }
  const double size = std::isfinite(cue.size) ? cue.size : kFullPercent;
  const double position =
      std::isfinite(cue.position) ? cue.position : kHalfPercent;
  umbra::text::CaptionCueLayout layout;
  layout.width =
      viewport.width * static_cast<float>(std::clamp(
                           size * std::centi::num / std::centi::den, 0.0, 1.0));
  layout.height = box_height;
  layout.line_height = box_height;
  layout.position_percent = static_cast<float>(kHalfPercent);
  layout.size_percent = static_cast<float>(kFullPercent);
  layout.line_percent =
      static_cast<float>(std::clamp(position, 0.0, kFullPercent));
  layout.alignment = umbra::text::CaptionAlignment::kCentre;
  layout.bottom_anchored = true;
  return layout;
}

int RegionId(const std::string& name, std::vector<std::string>& regions) {
  if (name.empty()) {
    return 0;
  }
  auto region = std::ranges::find(regions, name);
  if (region == regions.end()) {
    regions.push_back(name);
    region = std::prev(regions.end());
  }
  return static_cast<int>(region - regions.begin()) + 1;
}

Rgba CaptionColour(Rgba color,
                   const std::optional<penumbra::CaptionColor>& preference,
                   const std::optional<double>& opacity) {
  if (preference.has_value()) {
    constexpr auto kChannelMax =
        static_cast<float>(std::numeric_limits<std::uint8_t>::max());
    color.red = static_cast<float>(preference->red) / kChannelMax;
    color.green = static_cast<float>(preference->green) / kChannelMax;
    color.blue = static_cast<float>(preference->blue) / kChannelMax;
  }
  if (opacity.has_value() && std::isfinite(*opacity) && *opacity >= 0 &&
      *opacity <= 1) {
    color.alpha = static_cast<float>(*opacity);
  } else if (opacity.has_value()) {
    LUX_LOG_EVERY_MS(kText, kWarning, kCaptionDiagnosticIntervalMs)
        << "Invalid caption opacity preference";
  }
  return color;
}

std::vector<const umbra::player::TextCue*> ActiveCaptions(
    const FrameInput& input) {
  std::vector<const umbra::player::TextCue*> active_cues;
  const double media_time = static_cast<double>(input.media_time_us) / 1.0e6;
  for (const auto& cue : *input.captions) {
    if (media_time < cue.start_time || media_time >= cue.end_time) {
      continue;
    }
    active_cues.push_back(&cue);
  }
  return active_cues;
}

double LargestCaptionSize(
    const std::vector<const umbra::player::TextCue*>& active_cues,
    const Style& style, double max_size) {
  double largest_size =
      std::max(static_cast<double>(style.font_caption),
               static_cast<double>(style.large + style.medium));
  for (const auto* cue : active_cues) {
    for (const auto& run : cue->runs) {
      if (std::isfinite(run.font_size) && run.font_size > 0 &&
          run.font_size <= max_size) {
        largest_size = std::max(largest_size, run.font_size);
      }
    }
  }
  return largest_size;
}

float CaptionScale(const penumbra::CaptionPreferences& preferences,
                   double largest_size, double max_size) {
  if (!preferences.font_size_scale.has_value()) {
    return 1.0F;
  }
  const double requested_scale = *preferences.font_size_scale;
  if (std::isfinite(requested_scale) &&
      requested_scale >= std::numeric_limits<float>::min() &&
      requested_scale <= max_size / largest_size) {
    return static_cast<float>(requested_scale);
  }
  LUX_LOG_EVERY_MS(kText, kWarning, kCaptionDiagnosticIntervalMs)
      << "Invalid or unsupported caption font size scale";
  return 1.0F;
}

float ArgbChannel(std::uint32_t argb, int shift) {
  constexpr auto kChannelMax =
      static_cast<float>(std::numeric_limits<std::uint8_t>::max());
  const auto channel =
      (argb >> shift) & std::numeric_limits<std::uint8_t>::max();
  return static_cast<float>(channel) / kChannelMax;
}

Rgba CaptionRunColour(const umbra::player::StyledTextRun& run,
                      const Style& style,
                      const penumbra::CaptionPreferences& preferences) {
  constexpr int kChannelBits = std::numeric_limits<std::uint8_t>::digits;
  constexpr int kBlueShift = 0;
  constexpr int kGreenShift = kChannelBits;
  constexpr int kRedShift = kGreenShift + kChannelBits;
  constexpr int kAlphaShift = kRedShift + kChannelBits;
  const std::uint32_t argb = run.foreground_argb;
  const Rgba author_colour =
      run.has_foreground_color
          ? Rgba{ArgbChannel(argb, kRedShift), ArgbChannel(argb, kGreenShift),
                 ArgbChannel(argb, kBlueShift), ArgbChannel(argb, kAlphaShift)}
          : style.text_primary;
  return CaptionColour(author_colour, preferences.text_color,
                       preferences.text_opacity);
}

struct CaptionPaintContext {
  const FrameInput* input;
  const Style* style;
  float scale;
  double max_size;
};

void PaintCaptionRun(DrawList* list, const umbra::player::StyledTextRun& run,
                     TextDirection direction, Point& cursor,
                     const CaptionPaintContext& context) {
  const double requested_size =
      (run.font_size > 0 ? run.font_size : context.style->font_caption) *
      context.scale;
  if (!std::isfinite(requested_size) || requested_size <= 0 ||
      requested_size > context.max_size) {
    LUX_LOG_EVERY_MS(kText, kWarning, kCaptionDiagnosticIntervalMs)
        << "Invalid or unsupported caption glyph size";
    return;
  }
  const auto size = static_cast<float>(requested_size);
  const ShapedText shaped = context.input->shaper->Shape(run.text, direction);
  const Rgba colour =
      CaptionRunColour(run, *context.style, context.input->caption_preferences);
  for (const ShapedGlyph& glyph : shaped.glyphs) {
    list->DrawGlyph(glyph.glyph,
                    Point{cursor.x + (glyph.x_offset * size),
                          cursor.y - (glyph.y_offset * size)},
                    size, colour);
    cursor.x += glyph.x_advance * size;
  }
}

void PaintPositionedCaption(DrawList* list, const umbra::player::TextCue& cue,
                            const Rect& box,
                            const CaptionPaintContext& context) {
  const auto& preferences = context.input->caption_preferences;
  list->FillRoundedRect(
      box, context.style->radius_small,
      CaptionColour(context.style->scrim, preferences.background_color,
                    preferences.background_opacity));
  Point cursor{box.x + (context.style->small * context.scale),
               box.Bottom() - (context.style->small * context.scale)};
  const TextDirection direction = cue.right_to_left
                                      ? TextDirection::kRightToLeft
                                      : TextDirection::kLeftToRight;
  for (const auto& run : cue.runs) {
    PaintCaptionRun(list, run, direction, cursor, context);
  }
}

void PaintCaptions(DrawList* list, const FrameInput& input,
                   const Style& style) {
  const auto& preferences = input.caption_preferences;
  if (!preferences.enabled.value_or(true) || input.captions == nullptr ||
      input.captions->empty()) {
    return;
  }
  const auto active_cues = ActiveCaptions(input);
  std::vector<umbra::text::CaptionCueLayout> cue_layouts;
  std::vector<std::string> regions;
  const float density =
      std::isfinite(input.pixel_density) && input.pixel_density > 0
          ? input.pixel_density
          : 1.0F;
  const double max_size =
      static_cast<double>(kGlyphAtlasSize) /
      (static_cast<double>(kCaptionGlyphAtlasSafetyDivisor) * density);
  const float scale = CaptionScale(
      preferences, LargestCaptionSize(active_cues, style, max_size), max_size);
  const float box_height = (style.large + style.medium) * scale;
  for (const auto* cue : active_cues) {
    umbra::text::CaptionCueLayout layout =
        CaptionLayoutOf(*cue, input.viewport, box_height);
    layout.region_id = RegionId(cue->region, regions);
    cue_layouts.push_back(layout);
  }
  umbra::text::CaptionLayoutInput layout_input;
  layout_input.viewport_width = input.viewport.width;
  layout_input.viewport_height = input.viewport.height;
  layout_input.cues = cue_layouts;
  const std::vector<umbra::text::PositionedCaption> positioned_cues =
      umbra::text::LayoutCaptions(layout_input);
  const CaptionPaintContext context{
      .input = &input, .style = &style, .scale = scale, .max_size = max_size};
  struct CaptionToPaint {
    const umbra::player::TextCue* cue;
    Rect box;
  };
  std::vector<CaptionToPaint> to_paint;
  to_paint.reserve(positioned_cues.size());
  for (const umbra::text::PositionedCaption& positioned : positioned_cues) {
    const umbra::player::TextCue& cue = *active_cues[positioned.cue_index];
    Rect box{positioned.rect.x, positioned.rect.y, positioned.rect.width,
             positioned.rect.height};
    if (active_cues.size() == 1 && input.viewport.height >= 0 &&
        input.viewport.height < box_height) {
      box.height = box_height;
      box.y = (input.viewport.height *
               (cue_layouts[positioned.cue_index].line_percent.value_or(
                    static_cast<float>(std::centi::den) / 2.0F) /
                static_cast<float>(std::centi::den))) -
              box_height;
    }
    to_paint.push_back({.cue = &cue, .box = box});
  }
  const auto offset =
      input.caption_preferences.position_offset_percent.value_or(0);
  float delta = 0;
  constexpr auto kMaxOffsetPercent = std::centi::den / 2;
  if (offset < -kMaxOffsetPercent || offset > kMaxOffsetPercent) {
    LUX_LOG_EVERY_MS(kText, kWarning, kCaptionDiagnosticIntervalMs)
        << "Invalid caption position offset preference";
  } else if (offset != 0 && !to_paint.empty() &&
             std::isfinite(input.viewport.height) &&
             input.viewport.height > 0) {
    float min_y = to_paint.front().box.y;
    float max_bottom = to_paint.front().box.Bottom();
    for (const CaptionToPaint& item : to_paint) {
      min_y = std::min(min_y, item.box.y);
      max_bottom = std::max(max_bottom, item.box.Bottom());
    }
    const float requested = input.viewport.height * static_cast<float>(offset) /
                            static_cast<float>(std::centi::den);
    const float top_delta = -min_y;
    const float bottom_delta = input.viewport.height - max_bottom;
    if (top_delta <= bottom_delta) {
      delta = std::clamp(requested, top_delta, bottom_delta);
    } else {
      delta = std::clamp(requested, std::min(0.0F, bottom_delta),
                         std::max(0.0F, top_delta));
    }
  }
  for (const CaptionToPaint& item : to_paint) {
    Rect box = item.box;
    box.y += delta;
    PaintPositionedCaption(list, *item.cue, box, context);
  }
}

Window WindowOf(const umbra::ui::SeekBarSection& seek_bar) {
  if (seek_bar.window_end_us > seek_bar.window_start_us) {
    return Window{.start = seek_bar.window_start_us,
                  .end = seek_bar.window_end_us};
  }
  return Window{.start = 0,
                .end = seek_bar.duration_known ? seek_bar.duration_us : 0};
}

double FractionOf(const Window& window, Micros position_us) {
  if (window.end <= window.start) {
    return 0;
  }
  return std::clamp(static_cast<double>(position_us - window.start) /
                        static_cast<double>(window.end - window.start),
                    0.0, 1.0);
}

class Painter {
 public:
  explicit Painter(const FrameInput& input)
      : input_(input),
        style_(StyleOf(*input.tokens)),
        view_model_(input.view_model),
        layout_(input.layout) {}

  DrawList Run() {
    PaintCaptions(&list_, input_, style_);
    if (layout_->error.has_value()) {
      PaintError(*layout_->error);
    }
    if (layout_->spinner.has_value()) {
      PaintSpinner(*layout_->spinner);
    }
    if (input_.chrome_alpha > 0) {
      PaintChrome();
    }
    return std::move(list_);
  }

 private:
  [[nodiscard]] bool Focused(ControlId id) const {
    return view_model_->focus.target.has_value() &&
           *view_model_->focus.target == id;
  }

  [[nodiscard]] bool Hovered(ControlId id) const {
    return input_.interaction.hover.has_value() &&
           *input_.interaction.hover == id;
  }

  [[nodiscard]] bool Pressed(ControlId id) const {
    return Hovered(id) && input_.interaction.pressed.has_value() &&
           *input_.interaction.pressed == id;
  }

  [[nodiscard]] Micros Position() const {
    return ExtrapolatedPosition(view_model_->seek_bar, input_.now_us);
  }

  [[nodiscard]] const ButtonColours& ColoursFor(ControlId id,
                                                bool disabled) const {
    if (disabled) {
      return style_.disabled;
    }
    if (Pressed(id)) {
      return style_.pressed;
    }
    if (Hovered(id)) {
      return style_.hover;
    }
    if (Focused(id)) {
      return style_.focus;
    }
    return style_.idle;
  }

  void PaintRing(const Rect& around, float radius) {
    const float gap = style_.tight / 2;
    list_.StrokeRoundedRect(around.Inflated(gap * 2), radius + (gap * 2), gap,
                            Scaled(style_.focus_ring, input_.chrome_alpha));
  }

  void PaintText(const ShapedText& shaped, Point origin, float size,
                 const Rgba& color) {
    float x = origin.x;
    for (const ShapedGlyph& glyph : shaped.glyphs) {
      list_.DrawGlyph(glyph.glyph,
                      Point{x + (glyph.x_offset * size),
                            origin.y - (glyph.y_offset * size)},
                      size, color);
      x += glyph.x_advance * size;
    }
  }

  void PaintButton(const ControlLayout& control, const ControlView& view) {
    const float alpha = input_.chrome_alpha;
    const bool disabled = !view.enabled;
    const ButtonColours& colours = ColoursFor(control.id, disabled);
    list_.FillRoundedRect(control.hit, style_.button_radius,
                          Scaled(colours.background, alpha));
    const float icon_alpha = disabled ? alpha * style_.disabled_opacity : alpha;
    list_.DrawIcon(control.icon, control.icon_id,
                   Scaled(colours.foreground, icon_alpha));
    if (Focused(control.id)) {
      PaintRing(control.hit, style_.button_radius);
    }
  }

  void PaintSeek(const ControlLayout& control, const ControlView& view) {
    const float alpha = input_.chrome_alpha;
    const umbra::ui::SeekBarSection& seek_bar = view_model_->seek_bar;
    const Window window = WindowOf(seek_bar);
    const Rect& track = control.track;
    const float radius = track.height / 2;
    list_.FillRoundedRect(track, radius, Scaled(style_.track, alpha));
    for (const umbra::ui::TimeRange& range : seek_bar.buffered) {
      const double from = FractionOf(window, range.start_us);
      const double to = FractionOf(window, range.end_us);
      if (to > from) {
        list_.FillRoundedRect(
            Rect{track.x + (track.width * static_cast<float>(from)), track.y,
                 track.width * static_cast<float>(to - from), track.height},
            radius, Scaled(style_.buffered, alpha));
      }
    }
    const double fraction = seek_bar.scrub.has_value()
                                ? seek_bar.scrub->fraction
                                : FractionOf(window, Position());
    const float played_width = track.width * static_cast<float>(fraction);
    if (played_width > 0) {
      list_.FillRoundedRect(Rect{track.x, track.y, played_width, track.height},
                            radius, Scaled(style_.played, alpha));
    }
    const bool engaged = Hovered(control.id) || Focused(control.id) ||
                         seek_bar.scrub.has_value();
    if (engaged && view.enabled) {
      const float diameter = style_.medium;
      list_.FillRoundedRect(
          Rect{track.x + played_width - (diameter / 2),
               track.Centre().y - (diameter / 2), diameter, diameter},
          diameter / 2, Scaled(style_.accent, alpha));
    }
    if (Focused(control.id)) {
      PaintRing(track.Inflated(style_.small), style_.radius_pill);
    }
  }

  void PaintVolume(const ControlLayout& control, const ControlView& view) {
    const float alpha = input_.chrome_alpha;
    const Rect& track = control.track;
    const float radius = track.height / 2;
    list_.FillRoundedRect(track, radius, Scaled(style_.track, alpha));
    const double span = view.value_max - view.value_min;
    const double fraction =
        span > 0
            ? std::clamp((view.value_now - view.value_min) / span, 0.0, 1.0)
            : 0.0;
    const float filled = track.width * static_cast<float>(fraction);
    if (filled > 0) {
      list_.FillRoundedRect(Rect{track.x, track.y, filled, track.height},
                            radius, Scaled(style_.played, alpha));
    }
    const float diameter = style_.medium;
    list_.FillRoundedRect(
        Rect{track.x + filled - (diameter / 2),
             track.Centre().y - (diameter / 2), diameter, diameter},
        diameter / 2, Scaled(style_.accent, alpha));
    if (Focused(control.id)) {
      PaintRing(track.Inflated(style_.small), style_.radius_pill);
    }
  }

  void PaintClock() {
    if (!layout_->time_box.has_value()) {
      return;
    }
    const umbra::ui::SeekBarSection& seek_bar = view_model_->seek_bar;
    const Micros shown =
        seek_bar.scrub.has_value() ? seek_bar.scrub->position_us : Position();
    const std::string text =
        ClockText(seek_bar, shown, *input_.catalogue, false);
    const ShapedText shaped =
        input_.shaper->Shape(text, TextDirection::kLeftToRight);
    PaintText(shaped, Point{layout_->time_box->x, layout_->time_baseline},
              layout_->time_font_size,
              Scaled(style_.text_primary, input_.chrome_alpha));
  }

  void PaintChrome() {
    list_.FillRoundedRect(layout_->band, 0,
                          Scaled(style_.scrim, input_.chrome_alpha));
    for (const ControlLayout& control : layout_->controls) {
      const ControlView* view =
          umbra::ui::FindControl(view_model_->controls.controls, control.id);
      if (view == nullptr) {
        continue;
      }
      if (control.id == ControlId::kSeekBar) {
        PaintSeek(control, *view);
      } else if (control.slider) {
        PaintVolume(control, *view);
      } else {
        PaintButton(control, *view);
      }
    }
    PaintClock();
    if (layout_->ad_position.has_value()) {
      const TextBlock& block = *layout_->ad_position;
      PaintText(block.shaped, block.origin, block.font_size,
                Scaled(style_.text_primary, input_.chrome_alpha));
    }
    if (layout_->ad_countdown.has_value()) {
      const TextBlock& block = *layout_->ad_countdown;
      PaintText(block.shaped, block.origin, block.font_size,
                Scaled(style_.text_primary, input_.chrome_alpha));
    }
  }

  void PaintSpinner(const SpinnerLayout& spinner) {
    const float phase = SpinnerPhase(input_.now_us, style_.spinner_period_us);
    const auto count = static_cast<float>(kSpinnerDots);
    const float head = phase * count;
    for (std::size_t index = 0; index < kSpinnerDots; ++index) {
      const float angle = 2 * kPi * static_cast<float>(index) / count;
      const Point centre{spinner.centre.x + (spinner.radius * std::sin(angle)),
                         spinner.centre.y - (spinner.radius * std::cos(angle))};
      float behind = head - static_cast<float>(index);
      behind -= std::floor(behind / count) * count;
      const float intensity = 1 - (behind / count);
      list_.FillRoundedRect(
          Rect{centre.x - (spinner.dot / 2), centre.y - (spinner.dot / 2),
               spinner.dot, spinner.dot},
          spinner.dot / 2, Scaled(style_.accent, (intensity + 1) / 2));
    }
  }

  void PaintError(const ErrorLayout& error) {
    list_.FillAndStrokeRoundedRect(error.panel, style_.radius_large,
                                   style_.elevated, 1, style_.border);
    list_.PushClip(error.panel);
    list_.DrawIcon(error.icon, IconId::kError, style_.text_primary);
    for (const TextBlock& line : error.title) {
      PaintText(line.shaped, line.origin, line.font_size, style_.text_primary);
    }
    for (const TextBlock& line : error.message) {
      PaintText(line.shaped, line.origin, line.font_size,
                style_.text_secondary);
    }
    list_.PopClip();
  }

  FrameInput input_;
  Style style_;
  const umbra::ui::ViewModel* view_model_;
  const Layout* layout_;
  DrawList list_;
};

}

std::int64_t ExtrapolatedPosition(const umbra::ui::SeekBarSection& seek_bar,
                                  std::int64_t now_us) {
  const umbra::ui::Playhead& head = seek_bar.playhead;
  const auto elapsed = static_cast<double>(now_us - head.anchor_us);
  const auto moved = static_cast<Micros>(std::llround(head.rate * elapsed));
  const Window window = WindowOf(seek_bar);
  const Micros position = head.position_us + moved;
  if (window.end > window.start) {
    return std::clamp(position, window.start, window.end);
  }
  return std::max<Micros>(position, 0);
}

double PlayheadFraction(const umbra::ui::SeekBarSection& seek_bar,
                        std::int64_t position_us) {
  return FractionOf(WindowOf(seek_bar), position_us);
}

DrawList Compose(const FrameInput& input) { return Painter(input).Run(); }

}
