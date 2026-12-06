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
#include <string_view>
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

struct CaptionRun {
  ShapedText shaped;
  float size = 0;
  Rgba color;
};

struct CaptionLine {
  std::vector<CaptionRun> runs;
  float width = 0;
  float height = 0;
};

struct CaptionPaint {
  const umbra::player::TextCue* cue = nullptr;
  std::vector<CaptionLine> lines;
  float opacity = 1;
};

umbra::text::CaptionAlignment CaptionAlignmentOf(std::string_view value) {
  if (value == "left" || value == "start" || value == "line-left") {
    return umbra::text::CaptionAlignment::kStart;
  }
  if (value == "right" || value == "end" || value == "line-right") {
    return umbra::text::CaptionAlignment::kEnd;
  }
  return umbra::text::CaptionAlignment::kCentre;
}

float CaptionOpacity(const umbra::player::TextCue& cue, double media_time) {
  double opacity = 1.0;
  if (cue.fade_in_seconds > 0) {
    opacity =
        std::min(opacity, (media_time - cue.start_time) / cue.fade_in_seconds);
  }
  if (cue.fade_out_seconds > 0) {
    opacity =
        std::min(opacity, (cue.end_time - media_time) / cue.fade_out_seconds);
  }
  return static_cast<float>(std::clamp(opacity, 0.0, 1.0));
}

Rgba CaptionColor(const umbra::player::StyledTextRun& run, const Style& style) {
  if (!run.has_foreground_color) {
    return style.text_primary;
  }
  constexpr std::uint32_t kChannelScale =
      std::numeric_limits<std::uint8_t>::max();
  constexpr std::uint32_t kChannelBase = kChannelScale + 1;
  const std::uint32_t argb = run.foreground_argb;
  return Rgba{
      static_cast<float>((argb / (kChannelBase * kChannelBase)) %
                         kChannelBase) /
          kChannelScale,
      static_cast<float>((argb / kChannelBase) % kChannelBase) / kChannelScale,
      static_cast<float>(argb % kChannelBase) / kChannelScale,
      static_cast<float>(argb >>
                         (std::numeric_limits<std::uint8_t>::digits * 3)) /
          kChannelScale};
}

void PaintLegacyCaption(DrawList* list, const FrameInput& input,
                        const Style& style, const umbra::player::TextCue& cue,
                        const umbra::text::CaptionRect& rect) {
  const Rect box{rect.x, rect.y, rect.width, rect.height};
  list->FillRoundedRect(box, style.radius_small, style.scrim);
  float glyph_x = box.x + style.small;
  const float baseline = box.Bottom() - style.small;
  for (const auto& run : cue.runs) {
    const ShapedText shaped = input.shaper->Shape(
        run.text, cue.right_to_left ? TextDirection::kRightToLeft
                                    : TextDirection::kLeftToRight);
    const float size = run.font_size > 0 ? static_cast<float>(run.font_size)
                                         : style.font_caption;
    constexpr std::uint32_t kChannelScale =
        std::numeric_limits<std::uint8_t>::max();
    constexpr std::uint32_t kChannelBase = kChannelScale + 1;
    const std::uint32_t argb = run.foreground_argb;
    const Rgba colour =
        run.has_foreground_color
            ? Rgba{static_cast<float>((argb / (kChannelBase * kChannelBase)) %
                                      kChannelBase) /
                       kChannelScale,
                   static_cast<float>((argb / kChannelBase) % kChannelBase) /
                       kChannelScale,
                   static_cast<float>(argb % kChannelBase) / kChannelScale,
                   static_cast<float>(argb) /
                       (static_cast<float>(kChannelBase) * kChannelBase *
                        kChannelBase * kChannelScale)}
            : style.text_primary;
    for (const ShapedGlyph& glyph : shaped.glyphs) {
      list->DrawGlyph(glyph.glyph,
                      Point{glyph_x + (glyph.x_offset * size),
                            baseline - (glyph.y_offset * size)},
                      size, colour);
      glyph_x += glyph.x_advance * size;
    }
  }
}

CaptionPaint ShapeCaption(const umbra::player::TextCue& cue,
                          const FrameInput& input, const Style& style,
                          double media_time) {
  CaptionPaint paint;
  paint.cue = &cue;
  paint.opacity = CaptionOpacity(cue, media_time);
  paint.lines.emplace_back();
  for (const umbra::player::StyledTextRun& run : cue.runs) {
    const float size = run.font_size > 0 ? static_cast<float>(run.font_size)
                                         : style.font_caption;
    std::string_view remaining = run.text;
    while (true) {
      const std::size_t end = remaining.find('\n');
      CaptionLine& line = paint.lines.back();
      ShapedText shaped =
          input.shaper->Shape(remaining.substr(0, end),
                              cue.right_to_left ? TextDirection::kRightToLeft
                                                : TextDirection::kLeftToRight);
      line.width += shaped.advance * size;
      line.height = std::max(line.height, size);
      line.runs.push_back({std::move(shaped), size, CaptionColor(run, style)});
      if (end == std::string_view::npos) {
        break;
      }
      remaining.remove_prefix(end + 1);
      paint.lines.emplace_back();
    }
  }
  for (CaptionLine& line : paint.lines) {
    line.height = std::max(line.height, style.font_caption);
  }
  return paint;
}

umbra::text::CaptionCueLayout CaptionLayoutOf(const CaptionPaint& paint,
                                              const Style& style) {
  float width = 0;
  float height = 0;
  for (const CaptionLine& line : paint.lines) {
    width = std::max(width, line.width);
    height += line.height;
  }
  const auto& cue = *paint.cue;
  umbra::text::CaptionCueLayout layout;
  layout.width = width + (2 * style.small);
  layout.height = height + (2 * style.small);
  layout.line_height = style.font_caption;
  layout.position_percent = static_cast<float>(cue.position);
  layout.size_percent = static_cast<float>(cue.size);
  layout.alignment = CaptionAlignmentOf(cue.position_alignment == "auto"
                                            ? cue.alignment
                                            : cue.position_alignment);
  layout.line_percent = static_cast<float>(cue.line);
  layout.line_alignment = CaptionAlignmentOf(cue.line_alignment);
  layout.fixed_position =
      cue.ass_placement == umbra::player::AssCuePlacement::kPositioned;
  if (!layout.fixed_position) {
    layout.shift_toward_start = cue.line_alignment != "start";
  }
  return layout;
}

void PaintPositionedCaption(DrawList* list, const FrameInput& input,
                            const Style& style, const CaptionPaint& paint,
                            const umbra::text::CaptionRect& rect) {
  const Rect box{rect.x, rect.y, rect.width, rect.height};
  list->FillRoundedRect(box, style.radius_small,
                        Scaled(style.scrim, paint.opacity));
  float line_y = box.y + style.small;
  for (const CaptionLine& line : paint.lines) {
    float glyph_x = box.x + style.small;
    const float available = std::max(0.0F, box.width - (2 * style.small));
    const auto alignment = CaptionAlignmentOf(paint.cue->alignment);
    if (alignment == umbra::text::CaptionAlignment::kCentre) {
      glyph_x += std::max(0.0F, (available - line.width) / 2);
    } else if (alignment == umbra::text::CaptionAlignment::kEnd) {
      glyph_x += std::max(0.0F, available - line.width);
    }
    const float baseline =
        line_y + (line.height * input.shaper->Metrics().ascent);
    for (const CaptionRun& run : line.runs) {
      for (const ShapedGlyph& glyph : run.shaped.glyphs) {
        list->DrawGlyph(glyph.glyph,
                        Point{glyph_x + (glyph.x_offset * run.size),
                              baseline - (glyph.y_offset * run.size)},
                        run.size, Scaled(run.color, paint.opacity));
        glyph_x += glyph.x_advance * run.size;
      }
    }
    line_y += line.height;
  }
}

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

void PaintCaptions(DrawList* list, const FrameInput& input,
                   const Style& style) {
  if (input.captions == nullptr || input.captions->empty()) {
    return;
  }
  const double media_time = static_cast<double>(input.media_time_us) / 1.0e6;
  struct ActiveCaption {
    const umbra::player::TextCue* cue;
    std::optional<CaptionPaint> paint;
    std::size_t layout_index;
  };
  std::vector<ActiveCaption> active_cues;
  std::vector<umbra::text::CaptionCueLayout> legacy_layouts;
  std::vector<umbra::text::CaptionCueLayout> ass_layouts;
  std::vector<std::string> regions;
  const float box_height = style.large + style.medium;
  for (const umbra::player::TextCue& cue : *input.captions) {
    if (media_time < cue.start_time || media_time >= cue.end_time) {
      continue;
    }
    if (cue.ass_placement == umbra::player::AssCuePlacement::kNotAss) {
      auto layout = CaptionLayoutOf(cue, input.viewport, box_height);
      layout.region_id = RegionId(cue.region, regions);
      active_cues.push_back({&cue, std::nullopt, legacy_layouts.size()});
      legacy_layouts.push_back(layout);
    } else {
      CaptionPaint paint = ShapeCaption(cue, input, style, media_time);
      ass_layouts.push_back(CaptionLayoutOf(paint, style));
      active_cues.push_back({&cue, std::move(paint), ass_layouts.size() - 1});
    }
  }
  umbra::text::CaptionLayoutInput layout_input;
  layout_input.viewport_width = input.viewport.width;
  layout_input.viewport_height = input.viewport.height;
  auto layout_rects = [&layout_input](
                          const std::vector<umbra::text::CaptionCueLayout>&
                              layouts) {
    layout_input.cues = layouts;
    std::vector<umbra::text::CaptionRect> rects(layouts.size());
    for (const auto& positioned : umbra::text::LayoutCaptions(layout_input)) {
      rects[positioned.cue_index] = positioned.rect;
    }
    return rects;
  };
  const auto legacy_rects = layout_rects(legacy_layouts);
  const auto ass_rects = layout_rects(ass_layouts);
  for (const ActiveCaption& caption : active_cues) {
    if (caption.paint) {
      PaintPositionedCaption(list, input, style, *caption.paint,
                             ass_rects[caption.layout_index]);
    } else {
      PaintLegacyCaption(list, input, style, *caption.cue,
                         legacy_rects[caption.layout_index]);
    }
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
    PaintText(error.title.shaped, error.title.origin, error.title.font_size,
              style_.text_primary);
    PaintText(error.message.shaped, error.message.origin,
              error.message.font_size, style_.text_secondary);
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

std::vector<umbra::player::TextCue> ShowingCaptionCues(
    const umbra::player::TextTrackList& tracks) {
  std::vector<umbra::player::TextCue> result;
  for (std::size_t index = 0; index < tracks.length(); ++index) {
    const auto track = tracks.item(index);
    if (track == nullptr ||
        track->mode() != umbra::player::TextTrackMode::kShowing) {
      continue;
    }
    auto active = track->active_cues();
    result.insert(result.end(), std::make_move_iterator(active.begin()),
                  std::make_move_iterator(active.end()));
  }
  return result;
}

}
