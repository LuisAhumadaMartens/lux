#include "lux/desktop_ui/compose.h"

#include <SheenBidi/SBAlgorithm.h>
#include <SheenBidi/SBBase.h>
#include <SheenBidi/SBCodepointSequence.h>
#include <SheenBidi/SBLine.h>
#include <SheenBidi/SBParagraph.h>
#include <SheenBidi/SBRun.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <ratio>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "lux/desktop_ui/animation.h"
#include "lux/desktop_ui/caption_fonts.h"
#include "lux/desktop_ui/caption_motion.h"
#include "lux/desktop_ui/draw_list.h"
#include "lux/desktop_ui/font_face.h"
#include "lux/desktop_ui/generated/icon_ids.h"
#include "lux/desktop_ui/geometry.h"
#include "lux/desktop_ui/layout.h"
#include "lux/desktop_ui/structure.h"
#include "lux/desktop_ui/style.h"
#include "lux/desktop_ui/system_fallback.h"
#include "lux/desktop_ui/text_shaper.h"
#include "lux/desktop_ui/theme_animator.h"
#include "lux/desktop_ui/vector_pose.h"
#include "penumbra/interface/port_types.h"
#include "umbra/observability/log.h"
#include "umbra/player/text_track.h"
#include "umbra/text/caption_avoidance.h"
#include "umbra/text/caption_layout.h"
#include "umbra/text/layout.h"
#include "umbra/text/vertical_orientation.h"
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

std::string_view CueLanguage(const FrameInput& input,
                             const umbra::player::TextCue& cue) {
  const auto index = static_cast<std::size_t>(&cue - input.captions->data());
  return index < input.caption_languages.size()
             ? std::string_view(input.caption_languages[index])
             : std::string_view();
}

double RunSizeFactor(const umbra::player::TextCue& cue, const Rect& ass_area) {
  if (!std::isfinite(ass_area.height) || ass_area.height <= 0) {
    return 1.0;
  }
  if (cue.ass_placement != umbra::player::AssCuePlacement::kNotAss &&
      std::isfinite(cue.ass_script_height) && cue.ass_script_height > 0) {
    return static_cast<double>(ass_area.height) / cue.ass_script_height;
  }
  if (std::isfinite(cue.font_size_basis_height) &&
      cue.font_size_basis_height > 0) {
    return static_cast<double>(ass_area.height) / cue.font_size_basis_height;
  }
  return 1.0;
}

double LargestCaptionSize(
    const std::vector<const umbra::player::TextCue*>& active_cues,
    const Style& style, double max_size, const Rect& ass_area) {
  double largest_size =
      std::max(static_cast<double>(style.font_caption),
               static_cast<double>(style.large + style.medium));
  for (const auto* cue : active_cues) {
    const double factor = RunSizeFactor(*cue, ass_area);
    for (const auto& run : cue->runs) {
      const double size = run.font_size * factor;
      if (std::isfinite(size) && size > 0 && size <= max_size) {
        largest_size = std::max(largest_size, size);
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

std::optional<Rgba> CaptionRunBackground(
    const umbra::player::StyledTextRun& run,
    const penumbra::CaptionPreferences& preferences) {
  constexpr int kChannelBits = std::numeric_limits<std::uint8_t>::digits;
  constexpr int kBlueShift = 0;
  constexpr int kGreenShift = kChannelBits;
  constexpr int kRedShift = kGreenShift + kChannelBits;
  constexpr int kAlphaShift = kRedShift + kChannelBits;
  if (!run.has_background_color || preferences.background_color.has_value() ||
      preferences.background_opacity.has_value()) {
    return std::nullopt;
  }
  const std::uint32_t argb = run.background_argb;
  return Rgba{ArgbChannel(argb, kRedShift), ArgbChannel(argb, kGreenShift),
              ArgbChannel(argb, kBlueShift), ArgbChannel(argb, kAlphaShift)};
}

struct CaptionPaintContext {
  const FrameInput* input;
  const Style* style;
  float scale;
  double max_size;
};

struct CaptionRun {
  ShapedText shaped;
  float size = 0;
  Rgba colour;
  std::optional<Rgba> background;
  bool underline = false;
  GlyphStyle emphasis;
};

struct CaptionLine {
  std::vector<CaptionRun> runs;
  float width = 0;
  float height = 0;
  float extra_depth = 0;
};

struct CaptionPaint {
  std::vector<CaptionLine> lines;
  Size size;
  float opacity = 1;
  bool vertical = false;
  bool growing_right = false;
};

struct CaptionGroup {
  std::vector<umbra::text::CaptionCueLayout> layouts;
  std::vector<std::size_t> indices;
};

struct CaptionItem {
  const umbra::player::TextCue* cue = nullptr;
  CaptionPaint paint;
  Rect box;
  std::optional<Rect> clip;
  std::optional<Rect> region_fill;
  bool placed = false;
};

umbra::text::CaptionAlignment CaptionAlignmentOf(std::string_view value,
                                                 bool right_to_left) {
  using umbra::text::CaptionAlignment;
  if (value == "left" || value == "line-left") {
    return CaptionAlignment::kStart;
  }
  if (value == "right" || value == "line-right") {
    return CaptionAlignment::kEnd;
  }
  if (value == "start" || value == "end") {
    return (value == "start") != right_to_left ? CaptionAlignment::kStart
                                               : CaptionAlignment::kEnd;
  }
  return CaptionAlignment::kCentre;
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

bool IsCaptionSpace(char character) {
  return character == ' ' || character == '\t';
}

struct StyledSpan {
  std::size_t begin;
  std::size_t end;
  const CaptionFonts::Face* face;
  const TextShaper* shaper;
  float size;
  Rgba colour;
  std::optional<Rgba> background;
  bool underline;
  GlyphStyle emphasis;
  std::string_view language;

  [[nodiscard]] ShapedText Shape(std::string_view text,
                                 TextDirection direction) const {
    return face == nullptr ? shaper->Shape(text, direction, language)
                           : face->Shape(text, direction, *shaper, language);
  }
};

struct CaptionText {
  std::string text;
  std::vector<StyledSpan> spans;
  bool vertical = false;
};

void AppendShaped(CaptionLine& line, ShapedText shaped,
                  const StyledSpan& style) {
  line.width += shaped.advance * style.size;
  line.height = std::max(line.height, style.size);
  if (style.underline && shaped.advance > 0) {
    line.extra_depth = std::max(
        line.extra_depth,
        style.size * (kCaptionUnderlineOffset + kCaptionUnderlineThickness));
  }
  line.runs.push_back({.shaped = std::move(shaped),
                       .size = style.size,
                       .colour = style.colour,
                       .background = style.background,
                       .underline = style.underline,
                       .emphasis = style.emphasis});
}

struct LineShaping {
  const CaptionText* caption;
  CaptionLine* line;
  std::span<float> advances;
  std::size_t begin;
};

void ShapePiece(const LineShaping& target, const StyledSpan& style,
                std::size_t start, std::size_t length, TextDirection direction,
                bool sideways) {
  auto shaped = style.Shape(
      std::string_view(target.caption->text).substr(start, length), direction);
  if (!target.advances.empty()) {
    for (const ShapedGlyph& glyph : shaped.glyphs) {
      target.advances[start - target.begin + glyph.cluster] +=
          (glyph.x_advance + glyph.y_advance) * style.size;
    }
  }
  StyledSpan oriented = style;
  oriented.emphasis.sideways = sideways;
  AppendShaped(*target.line, std::move(shaped), oriented);
}

void ShapeStyledSpan(const LineShaping& target, const StyledSpan& style,
                     const SBRun& run) {
  const bool rtl = (run.level & 1U) != 0;
  const TextDirection flow =
      rtl ? TextDirection::kRightToLeft : TextDirection::kLeftToRight;
  const std::size_t start = std::max(style.begin, run.offset);
  const std::size_t length =
      std::min(style.end, run.offset + run.length) - start;
  if (!target.caption->vertical) {
    ShapePiece(target, style, start, length, flow, false);
    return;
  }
  std::vector<umbra::text::OrientedRun> pieces =
      umbra::text::SegmentVerticalOrientation(
          std::string_view(target.caption->text).substr(start, length));
  if (rtl) {
    std::ranges::reverse(pieces);
  }
  for (const umbra::text::OrientedRun& piece : pieces) {
    ShapePiece(target, style, start + piece.offset, piece.length,
               piece.upright ? TextDirection::kTopToBottom : flow,
               !piece.upright);
  }
}

CaptionLine ShapeLine(const CaptionText& caption, SBParagraphRef paragraph,
                      std::size_t begin, std::size_t end,
                      std::span<float> advances) {
  CaptionLine line;
  const std::unique_ptr<const _SBLine, decltype(&SBLineRelease)> visual(
      SBParagraphCreateLine(paragraph, begin, end - begin), SBLineRelease);
  if (!visual) {
    return line;
  }
  const LineShaping target{
      .caption = &caption, .line = &line, .advances = advances, .begin = begin};
  for (const SBRun& run : std::span(SBLineGetRunsPtr(visual.get()),
                                    SBLineGetRunCount(visual.get()))) {
    const std::size_t run_end = run.offset + run.length;
    const bool rtl = (run.level & 1U) != 0;
    const auto first = std::ranges::upper_bound(caption.spans, run.offset, {},
                                                &StyledSpan::end);
    const auto last = std::ranges::lower_bound(caption.spans, run_end, {},
                                               &StyledSpan::begin);
    const auto shape = [&](const StyledSpan& style) {
      ShapeStyledSpan(target, style, run);
    };
    if (rtl) {
      std::for_each(std::make_reverse_iterator(last),
                    std::make_reverse_iterator(first), shape);
    } else {
      std::for_each(first, last, shape);
    }
  }
  return line;
}

void WrapParagraph(CaptionPaint& paint, const CaptionText& caption,
                   SBParagraphRef paragraph, std::size_t begin, std::size_t end,
                   float max_width) {
  if (begin == end) {
    paint.lines.emplace_back();
    return;
  }
  std::vector<float> advances(std::isfinite(max_width) ? end - begin : 0);
  if (auto whole = ShapeLine(caption, paragraph, begin, end, advances);
      whole.width <= max_width) {
    paint.lines.push_back(std::move(whole));
    return;
  }
  std::vector<bool> may_break(end - begin + 1, false);
  for (const std::size_t offset :
       umbra::text::AnalyzeText(
           std::string_view(caption.text).substr(begin, end - begin))
           .break_offsets) {
    may_break[offset] = true;
  }
  std::size_t line_begin = begin;
  std::size_t word_end = begin;
  float used = 0;
  for (std::size_t pos = begin; pos < end;) {
    const std::size_t start = pos;
    const bool space = IsCaptionSpace(caption.text[pos]);
    float width = 0;
    do {
      width += advances[pos - begin];
      ++pos;
    } while (pos < end && IsCaptionSpace(caption.text[pos]) == space &&
             (space || !may_break[pos - begin]));
    if (used + width > max_width && word_end > line_begin) {
      paint.lines.push_back(
          ShapeLine(caption, paragraph, line_begin, word_end, {}));
      line_begin = space ? pos : start;
      word_end = line_begin;
      used = 0;
    }
    if (line_begin < pos) {
      used += width;
      if (!space) {
        word_end = pos;
      }
    }
  }
  if (line_begin < end) {
    paint.lines.push_back(ShapeLine(caption, paragraph, line_begin, end, {}));
  }
}

void ShapeParagraphs(CaptionPaint& paint, const CaptionText& caption,
                     SBLevel base_level, float max_width) {
  const SBCodepointSequence sequence{.stringEncoding = SBStringEncodingUTF8,
                                     .stringBuffer = caption.text.data(),
                                     .stringLength = caption.text.size()};
  const std::unique_ptr<const _SBAlgorithm, decltype(&SBAlgorithmRelease)>
      algorithm(SBAlgorithmCreate(&sequence), SBAlgorithmRelease);
  std::size_t offset = 0;
  while (algorithm && offset < caption.text.size()) {
    SBUInteger length = 0;
    SBUInteger separator = 0;
    SBAlgorithmGetParagraphBoundary(algorithm.get(), offset,
                                    caption.text.size() - offset, &length,
                                    &separator);
    const std::unique_ptr<const _SBParagraph, decltype(&SBParagraphRelease)>
        paragraph(SBAlgorithmCreateParagraph(algorithm.get(), offset, length,
                                             base_level),
                  SBParagraphRelease);
    if (!paragraph || length == 0) {
      break;
    }
    offset += length;
    WrapParagraph(paint, caption, paragraph.get(), offset - length,
                  offset - separator, max_width);
    if (offset == caption.text.size() && separator != 0) {
      paint.lines.emplace_back();
    }
  }
  if (paint.lines.empty()) {
    paint.lines.emplace_back();
  }
}

const CaptionFonts::Face* AttachedFaceForRun(
    const FrameInput& input, const umbra::player::StyledTextRun& run,
    bool is_ass) {
  if (!is_ass || input.caption_fonts == nullptr ||
      input.caption_preferences.font_family.has_value()) {
    return nullptr;
  }
  const auto* face =
      input.caption_fonts->Match(run.font_family, run.bold, run.italic);
  return face != nullptr && face->SupportsRun(run.text) ? face : nullptr;
}

float AuthoredLinePitch(const umbra::player::TextCue& cue, double scale) {
  if (cue.ass_placement != umbra::player::AssCuePlacement::kNotAss ||
      !std::isfinite(cue.line_height) || cue.line_height <= 0 ||
      cue.font_size_basis_height <= 0) {
    return 0.0F;
  }
  const auto pitch = static_cast<float>(cue.line_height * scale);
  return std::isfinite(pitch) ? pitch : 0.0F;
}

void MeasureCaption(CaptionPaint& paint, const CaptionPaintContext& context,
                    float authored_pitch) {
  const float minimum_height = context.style->font_caption * context.scale;
  for (CaptionLine& line : paint.lines) {
    line.height = authored_pitch > 0 ? authored_pitch
                                     : std::max(line.height, minimum_height);
    if (paint.vertical || authored_pitch > 0) {
      line.extra_depth = 0;
    } else if (line.extra_depth > 0) {
      const float baseline =
          line.height * context.input->shaper->Metrics().ascent;
      line.extra_depth =
          std::max(0.0F, baseline + line.extra_depth - line.height);
    }
    if (paint.vertical) {
      paint.size.width += line.height;
      paint.size.height = std::max(paint.size.height, line.width);
    } else {
      paint.size.width = std::max(paint.size.width, line.width);
      paint.size.height += line.height + line.extra_depth;
    }
  }
}

CaptionPaint ShapeCaption(const umbra::player::TextCue& cue,
                          const CaptionPaintContext& context, double media_time,
                          float max_width, double run_size_factor,
                          std::string_view cue_language) {
  const bool is_ass =
      cue.ass_placement != umbra::player::AssCuePlacement::kNotAss;
  CaptionPaint paint;
  paint.opacity = CaptionOpacity(cue, media_time);
  CaptionText caption;
  for (const umbra::player::StyledTextRun& run : cue.runs) {
    const double requested_size =
        (run.font_size > 0 ? run.font_size * run_size_factor
                           : context.style->font_caption) *
        context.scale;
    if (!std::isfinite(requested_size) || requested_size <= 0 ||
        requested_size > context.max_size) {
      LUX_LOG_EVERY_MS(kText, kWarning, kCaptionDiagnosticIntervalMs)
          << "Invalid or unsupported caption glyph size";
      continue;
    }
    if (run.text.empty()) {
      continue;
    }
    const CaptionFonts::Face* const face =
        AttachedFaceForRun(*context.input, run, is_ass);
    const auto begin = caption.text.size();
    caption.text += run.text;
    caption.spans.push_back(
        {.begin = begin,
         .end = caption.text.size(),
         .face = face,
         .shaper = context.input->shaper,
         .size = static_cast<float>(requested_size),
         .colour = CaptionRunColour(run, *context.style,
                                    context.input->caption_preferences),
         .background =
             CaptionRunBackground(run, context.input->caption_preferences),
         .underline = run.underline,
         .emphasis = {.bold = run.bold &&
                              (face == nullptr || !face->rasteriser->Bold()),
                      .italic = run.italic && (face == nullptr ||
                                               !face->rasteriser->Italic())},
         .language = {}});
  }
  const std::string_view language =
      cue_language.empty() ? ScriptLanguageOf(caption.text) : cue_language;
  for (StyledSpan& span : caption.spans) {
    span.language = language;
  }
  caption.vertical = cue.vertical && !is_ass;
  paint.vertical = caption.vertical;
  paint.growing_right = caption.vertical && cue.vertical_growing_right;
  SBLevel base_level = is_ass ? SBLevelDefaultLTR : 0;
  if (cue.right_to_left) {
    base_level = 1;
  }
  ShapeParagraphs(paint, caption, base_level, max_width);
  MeasureCaption(paint, context,
                 AuthoredLinePitch(cue, run_size_factor * context.scale));
  return paint;
}

float CuePercent(double value, float fallback) {
  constexpr double kFullPercent = std::centi::den;
  if (!std::isfinite(value)) {
    return fallback;
  }
  return static_cast<float>(std::clamp(value, 0.0, kFullPercent));
}

float CuePositionPercent(const umbra::player::TextCue& cue,
                         umbra::text::CaptionAlignment alignment) {
  constexpr float kFullPercent = std::centi::den;
  constexpr float kCentrePercent = kFullPercent / 2;
  if (cue.position_alignment == "auto" && cue.position == kCentrePercent) {
    if (alignment == umbra::text::CaptionAlignment::kStart) {
      return 0.0F;
    }
    if (alignment == umbra::text::CaptionAlignment::kEnd) {
      return kFullPercent;
    }
  }
  return CuePercent(cue.position, kCentrePercent);
}

float CueMaximumSizePercent(float position,
                            umbra::text::CaptionAlignment alignment) {
  constexpr float kFullPercent = std::centi::den;
  switch (alignment) {
    case umbra::text::CaptionAlignment::kStart:
      return kFullPercent - position;
    case umbra::text::CaptionAlignment::kCentre:
      return 2 * std::min(position, kFullPercent - position);
    case umbra::text::CaptionAlignment::kEnd:
      return position;
  }
  return kFullPercent;
}

int CueSnapLine(const umbra::player::TextCue& cue) {
  constexpr int kBottomLine = -1;
  constexpr double kMaxLine = std::kilo::num;
  if (cue.line_auto || !std::isfinite(cue.line)) {
    return kBottomLine;
  }
  return static_cast<int>(
      std::lround(std::clamp(cue.line, -kMaxLine, kMaxLine)));
}

umbra::text::CaptionCueLayout CaptionLayoutOf(
    const umbra::player::TextCue& cue, const CaptionPaintContext& context) {
  const float padding = context.style->small * context.scale;
  const bool ass = cue.ass_placement != umbra::player::AssCuePlacement::kNotAss;
  umbra::text::CaptionCueLayout layout;
  layout.line_height = context.style->font_caption * context.scale;
  layout.size_percent = CuePercent(cue.size, std::centi::den);
  layout.line_alignment = CaptionAlignmentOf(cue.line_alignment, false);
  if (ass) {
    layout.position_percent = static_cast<float>(cue.position);
    layout.alignment = CaptionAlignmentOf(cue.position_alignment == "auto"
                                              ? cue.alignment
                                              : cue.position_alignment,
                                          false);
    layout.line_percent = static_cast<float>(cue.line);
    layout.fixed_position =
        cue.ass_placement == umbra::player::AssCuePlacement::kPositioned;
    if (!layout.fixed_position) {
      layout.shift_toward_start = cue.line_alignment != "start";
    }
    return layout;
  }
  if (cue.vertical) {
    layout.writing_mode = cue.vertical_growing_right
                              ? umbra::text::CaptionWritingMode::kVerticalLr
                              : umbra::text::CaptionWritingMode::kVerticalRl;
  }
  layout.alignment = CaptionAlignmentOf(
      cue.position_alignment == "auto" ? cue.alignment : cue.position_alignment,
      cue.right_to_left);
  layout.box_spans_size = cue.constrain_size_to_anchor && !cue.vertical;
  layout.text_alignment = CaptionAlignmentOf(cue.alignment, cue.right_to_left);
  layout.position_percent = CuePositionPercent(cue, layout.alignment);
  layout.line_height =
      (context.style->font_caption * context.scale) + (2 * padding);
  if (cue.snap_to_lines) {
    layout.snap_line = CueSnapLine(cue);
  } else {
    layout.line_percent = CuePercent(cue.line, 0.0F);
  }
  if (cue.snap_to_lines || cue.constrain_size_to_anchor) {
    layout.size_percent = std::min(
        layout.size_percent,
        CueMaximumSizePercent(layout.position_percent, layout.alignment));
  }
  return layout;
}

bool AllRunsHaveBackground(const CaptionPaint& paint) {
  bool any = false;
  for (const CaptionLine& line : paint.lines) {
    for (const CaptionRun& run : line.runs) {
      if (!run.background.has_value()) {
        return false;
      }
      any = true;
    }
  }
  return any;
}

void PaintCaptionBackground(DrawList* list, const CaptionItem& item,
                            const CaptionPaintContext& context) {
  const auto& preferences = context.input->caption_preferences;
  const float opacity = item.paint.opacity;
  if (AllRunsHaveBackground(item.paint)) {
    return;
  }
  list->FillRoundedRect(
      item.box, context.style->radius_small,
      Scaled(CaptionColour(context.style->scrim, preferences.background_color,
                           preferences.background_opacity),
             opacity));
}

struct EdgeLayer {
  Point direction;
  Rgba colour;
};

std::vector<EdgeLayer> EdgeLayersOf(
    const std::optional<penumbra::CaptionEdgeStyle>& edge, const Style& style) {
  constexpr float kDiagonal = kCaptionEdgeDiagonal;
  Rgba dark = style.scrim;
  dark.alpha = 1.0F;
  Rgba light = style.text_primary;
  light.alpha = 1.0F;
  if (!edge.has_value()) {
    return {};
  }
  switch (*edge) {
    case penumbra::CaptionEdgeStyle::kUniform:
      return {{Point{-1, 0}, dark},
              {Point{1, 0}, dark},
              {Point{0, -1}, dark},
              {Point{0, 1}, dark},
              {Point{-kDiagonal, -kDiagonal}, dark},
              {Point{kDiagonal, -kDiagonal}, dark},
              {Point{-kDiagonal, kDiagonal}, dark},
              {Point{kDiagonal, kDiagonal}, dark}};
    case penumbra::CaptionEdgeStyle::kDropShadow:
      return {{Point{kCaptionDropShadowReach, kCaptionDropShadowReach}, dark}};
    case penumbra::CaptionEdgeStyle::kRaised:
      return {{Point{-1, -1}, light}, {Point{1, 1}, dark}};
    case penumbra::CaptionEdgeStyle::kDepressed:
      return {{Point{-1, -1}, dark}, {Point{1, 1}, light}};
    case penumbra::CaptionEdgeStyle::kNone:
      break;
  }
  return {};
}

void PaintCaptionWindow(DrawList* list, const CaptionItem& item,
                        const CaptionPaintContext& context) {
  const auto& preferences = context.input->caption_preferences;
  Rgba base = context.style->scrim;
  base.alpha = 0.0F;
  const Rgba colour =
      CaptionColour(base, preferences.window_color, preferences.window_opacity);
  if (!(colour.alpha > 0)) {
    return;
  }
  const float margin = context.style->small * context.scale;
  list->FillRoundedRect(
      Rect{item.box.x - margin, item.box.y - margin,
           item.box.width + (2 * margin), item.box.height + (2 * margin)},
      context.style->radius_small, Scaled(colour, item.paint.opacity));
}

float CaptionLineStart(const CaptionItem& item,
                       const CaptionPaintContext& context,
                       const CaptionLine& line) {
  const float padding = context.style->small * context.scale;
  const float available = std::max(0.0F, item.box.width - (2 * padding));
  const auto alignment =
      CaptionAlignmentOf(item.cue->alignment, item.cue->right_to_left);
  float start = item.box.x + padding;
  if (alignment == umbra::text::CaptionAlignment::kCentre) {
    start += std::max(0.0F, (available - line.width) / 2);
  } else if (alignment == umbra::text::CaptionAlignment::kEnd) {
    start += std::max(0.0F, available - line.width);
  }
  return start;
}

float CaptionLineTop(const CaptionItem& item,
                     const CaptionPaintContext& context,
                     const CaptionLine& line) {
  const float padding = context.style->small * context.scale;
  const float available = std::max(0.0F, item.box.height - (2 * padding));
  const auto alignment =
      CaptionAlignmentOf(item.cue->alignment, item.cue->right_to_left);
  float start = item.box.y + padding;
  if (alignment == umbra::text::CaptionAlignment::kCentre) {
    start += std::max(0.0F, (available - line.width) / 2);
  } else if (alignment == umbra::text::CaptionAlignment::kEnd) {
    start += std::max(0.0F, available - line.width);
  }
  return start;
}

class CaptionColumns {
 public:
  CaptionColumns(const CaptionItem& item, float padding)
      : growing_right_(item.paint.growing_right),
        cursor_(item.paint.growing_right ? item.box.x + padding
                                         : item.box.Right() - padding) {}

  float Next(const CaptionLine& line) {
    if (growing_right_) {
      const float left = cursor_;
      cursor_ += line.height;
      return left;
    }
    cursor_ -= line.height;
    return cursor_;
  }

 private:
  bool growing_right_;
  float cursor_;
};

void PaintVerticalRunBackgrounds(DrawList* list, const CaptionItem& item,
                                 const CaptionPaintContext& context) {
  CaptionColumns columns(item, context.style->small * context.scale);
  for (const CaptionLine& line : item.paint.lines) {
    const float left = columns.Next(line);
    float run_y = CaptionLineTop(item, context, line);
    for (const CaptionRun& run : line.runs) {
      const float length = run.shaped.advance * run.size;
      if (run.background.has_value() && run.background->alpha > 0 &&
          length > 0) {
        list->FillRoundedRect(Rect{left, run_y, line.height, length}, 0.0F,
                              Scaled(*run.background, item.paint.opacity));
      }
      run_y += length;
    }
  }
}

void PaintCaptionRunBackgrounds(DrawList* list, const CaptionItem& item,
                                const CaptionPaintContext& context) {
  if (item.paint.vertical) {
    PaintVerticalRunBackgrounds(list, item, context);
    return;
  }
  const float padding = context.style->small * context.scale;
  float line_y = item.box.y + padding;
  for (const CaptionLine& line : item.paint.lines) {
    float run_x = CaptionLineStart(item, context, line);
    for (const CaptionRun& run : line.runs) {
      const float width = run.shaped.advance * run.size;
      if (run.background.has_value() && run.background->alpha > 0 &&
          width > 0) {
        list->FillRoundedRect(Rect{run_x, line_y, width, line.height}, 0.0F,
                              Scaled(*run.background, item.paint.opacity));
      }
      run_x += width;
    }
    line_y += line.height + line.extra_depth;
  }
}

Rgba CaptionEdgeColour(const CaptionRun& run, const EdgeLayer* layer,
                       Point* shift) {
  constexpr float kMinimumEdgeThickness = 1.0F;
  *shift = Point{0, 0};
  if (layer == nullptr) {
    return run.colour;
  }
  const float thickness =
      std::max(kMinimumEdgeThickness, run.size * kCaptionEdgeThicknessFraction);
  Rgba colour = layer->colour;
  colour.alpha *= run.colour.alpha;
  *shift =
      Point{layer->direction.x * thickness, layer->direction.y * thickness};
  return colour;
}

void PaintVerticalCaptionGlyphs(DrawList* list, const CaptionItem& item,
                                const CaptionPaintContext& context,
                                const EdgeLayer* layer) {
  const CaptionPaint& paint = item.paint;
  const FontMetrics metrics = context.input->shaper->Metrics();
  const float sideways_shift = (metrics.ascent + metrics.descent) / 2;
  CaptionColumns columns(item, context.style->small * context.scale);
  for (const CaptionLine& line : paint.lines) {
    const float left = columns.Next(line);
    const float centre = left + (line.height / 2);
    float pen = CaptionLineTop(item, context, line);
    for (const CaptionRun& run : line.runs) {
      Point shift{0, 0};
      const Rgba faded =
          Scaled(CaptionEdgeColour(run, layer, &shift), paint.opacity);
      const float length = run.shaped.advance * run.size;
      if (run.underline && length > 0) {
        const float thickness = run.size * kCaptionUnderlineThickness;
        list->FillRoundedRect(Rect{left + line.height - thickness + shift.x,
                                   pen + shift.y, thickness, length},
                              0.0F, faded);
      }
      const bool sideways = run.emphasis.sideways;
      const float baseline = centre - (sideways_shift * run.size);
      for (const ShapedGlyph& glyph : run.shaped.glyphs) {
        if (sideways) {
          list->DrawGlyph(
              glyph.glyph,
              Point{baseline + (glyph.y_offset * run.size) + shift.x,
                    pen + (glyph.x_offset * run.size) + shift.y},
              run.size, faded, glyph.face_id, run.emphasis);
          pen += glyph.x_advance * run.size;
        } else {
          list->DrawGlyph(glyph.glyph,
                          Point{centre + (glyph.x_offset * run.size) + shift.x,
                                pen - (glyph.y_offset * run.size) + shift.y},
                          run.size, faded, glyph.face_id, run.emphasis);
          pen += glyph.y_advance * run.size;
        }
      }
    }
  }
}

void PaintCaptionGlyphs(DrawList* list, const CaptionItem& item,
                        const CaptionPaintContext& context,
                        const EdgeLayer* layer) {
  if (item.paint.vertical) {
    PaintVerticalCaptionGlyphs(list, item, context, layer);
    return;
  }
  const CaptionPaint& paint = item.paint;
  const float padding = context.style->small * context.scale;
  float line_y = item.box.y + padding;
  for (const CaptionLine& line : paint.lines) {
    float glyph_x = CaptionLineStart(item, context, line);
    const float baseline =
        line_y + (line.height * context.input->shaper->Metrics().ascent);
    for (const CaptionRun& run : line.runs) {
      Point shift{0, 0};
      const Rgba faded =
          Scaled(CaptionEdgeColour(run, layer, &shift), paint.opacity);
      if (run.underline && run.shaped.advance > 0) {
        list->FillRoundedRect(
            Rect{glyph_x + shift.x,
                 baseline + (run.size * kCaptionUnderlineOffset) + shift.y,
                 run.shaped.advance * run.size,
                 run.size * kCaptionUnderlineThickness},
            0.0F, faded);
      }
      for (const ShapedGlyph& glyph : run.shaped.glyphs) {
        list->DrawGlyph(glyph.glyph,
                        Point{glyph_x + (glyph.x_offset * run.size) + shift.x,
                              baseline - (glyph.y_offset * run.size) + shift.y},
                        run.size, faded, glyph.face_id, run.emphasis);
        glyph_x += glyph.x_advance * run.size;
      }
    }
    line_y += line.height + line.extra_depth;
  }
}

void PaintCaptionText(DrawList* list, const CaptionItem& item,
                      const CaptionPaintContext& context) {
  const CaptionPaint& paint = item.paint;
  const float padding = context.style->small * context.scale;
  const bool clipped = paint.size.width + (2 * padding) > item.box.width ||
                       paint.size.height + (2 * padding) > item.box.height;
  if (clipped) {
    list->PushClip(item.box);
  }
  for (const EdgeLayer& layer : EdgeLayersOf(
           context.input->caption_preferences.edge_style, *context.style)) {
    PaintCaptionGlyphs(list, item, context, &layer);
  }
  PaintCaptionGlyphs(list, item, context, nullptr);
  if (clipped) {
    list->PopClip();
  }
}

umbra::text::CaptionInsets CaptionInsetsOf(const FrameInput& input,
                                           const Rect& area) {
  constexpr int kMinimumSafeAreaPercent = kCaptionMinimumSafeAreaPercent;
  constexpr int kFullPercent = std::centi::den;
  const int percent = std::clamp(input.caption_layout.safe_area_percent,
                                 kMinimumSafeAreaPercent, kFullPercent);
  const float fraction = static_cast<float>(kFullPercent - percent) /
                         static_cast<float>(2 * kFullPercent);
  umbra::text::CaptionInsets insets;
  insets.left = area.width * fraction;
  insets.right = insets.left;
  insets.top = area.height * fraction;
  insets.bottom = insets.top;
  return insets;
}

void PlaceCaptions(std::vector<CaptionItem>& items, const Rect& area,
                   const FrameInput& input,
                   std::span<const umbra::text::CaptionCueLayout> layouts,
                   const std::vector<std::size_t>& indices) {
  umbra::text::CaptionLayoutInput layout_input;
  layout_input.viewport_width = area.width;
  layout_input.viewport_height = area.height;
  layout_input.safe_area = CaptionInsetsOf(input, area);
  layout_input.cues = layouts;
  for (const umbra::text::PositionedCaption& positioned :
       umbra::text::LayoutCaptions(layout_input)) {
    CaptionItem& item = items[indices[positioned.cue_index]];
    item.box = {area.x + positioned.rect.x, area.y + positioned.rect.y,
                positioned.rect.width, positioned.rect.height};
    item.placed = true;
  }
}

float CaptionOffsetDelta(const FrameInput& input,
                         const std::vector<const CaptionItem*>& to_paint) {
  const auto offset =
      input.caption_preferences.position_offset_percent.value_or(0);
  constexpr auto kMaxOffsetPercent = std::centi::den / 2;
  if (offset < -kMaxOffsetPercent || offset > kMaxOffsetPercent) {
    LUX_LOG_EVERY_MS(kText, kWarning, kCaptionDiagnosticIntervalMs)
        << "Invalid caption position offset preference";
    return 0;
  }
  if (offset == 0 || to_paint.empty() ||
      !std::isfinite(input.viewport.height) || input.viewport.height <= 0) {
    return 0;
  }
  float min_y = to_paint.front()->box.y;
  float max_bottom = to_paint.front()->box.Bottom();
  for (const CaptionItem* item : to_paint) {
    min_y = std::min(min_y, item->box.y);
    max_bottom = std::max(max_bottom, item->box.Bottom());
  }
  const float requested = input.viewport.height * static_cast<float>(offset) /
                          static_cast<float>(std::centi::den);
  const float top_delta = -min_y;
  const float bottom_delta = input.viewport.height - max_bottom;
  if (top_delta <= bottom_delta) {
    return std::clamp(requested, top_delta, bottom_delta);
  }
  return std::clamp(requested, std::min(0.0F, bottom_delta),
                    std::max(0.0F, top_delta));
}

bool HasRegionFill(const umbra::player::TextCue& cue) {
  return cue.has_region_box && cue.has_region_background &&
         !cue.region.empty() &&
         cue.ass_placement == umbra::player::AssCuePlacement::kNotAss &&
         std::isfinite(cue.region_x_percent) &&
         std::isfinite(cue.region_y_percent) &&
         std::isfinite(cue.region_width_percent) &&
         std::isfinite(cue.region_height_percent);
}

Rgba RegionFillColour(const umbra::player::TextCue& cue,
                      const penumbra::CaptionPreferences& preferences) {
  constexpr int kChannelBits = std::numeric_limits<std::uint8_t>::digits;
  constexpr int kBlueShift = 0;
  constexpr int kGreenShift = kChannelBits;
  constexpr int kRedShift = kGreenShift + kChannelBits;
  constexpr int kAlphaShift = kRedShift + kChannelBits;
  const std::uint32_t argb = cue.region_background_argb;
  return CaptionColour(
      Rgba{ArgbChannel(argb, kRedShift), ArgbChannel(argb, kGreenShift),
           ArgbChannel(argb, kBlueShift), ArgbChannel(argb, kAlphaShift)},
      preferences.window_color, preferences.window_opacity);
}

void PaintRegionBackgrounds(DrawList* list, const FrameInput& input,
                            const std::vector<const CaptionItem*>& to_paint) {
  std::vector<const CaptionItem*> painted;
  for (const CaptionItem* item : to_paint) {
    const auto& cue = *item->cue;
    if (!item->region_fill.has_value() ||
        std::ranges::any_of(painted, [&](const CaptionItem* seen) {
          return seen->region_fill == item->region_fill &&
                 seen->cue->region == cue.region &&
                 seen->cue->region_background_argb ==
                     cue.region_background_argb;
        })) {
      continue;
    }
    painted.push_back(item);
    const Rect& rect = *item->region_fill;
    const Rgba colour = RegionFillColour(cue, input.caption_preferences);
    if (colour.alpha > 0 && rect.width > 0 && rect.height > 0) {
      list->FillRoundedRect(rect, 0.0F, Scaled(colour, item->paint.opacity));
    }
  }
}

class ClipScope {
 public:
  ClipScope(DrawList* list, const CaptionItem& item) {
    if (item.clip.has_value()) {
      list_ = list;
      list_->PushClip(*item.clip);
    }
  }
  ClipScope(const ClipScope&) = delete;
  ClipScope& operator=(const ClipScope&) = delete;
  ~ClipScope() {
    if (list_ != nullptr) {
      list_->PopClip();
    }
  }

 private:
  DrawList* list_ = nullptr;
};

bool IsRegionFlow(const umbra::player::TextCue& cue) {
  return cue.region_mode != umbra::player::CueRegionMode::kPlaced &&
         cue.has_region_box && !cue.region.empty() &&
         cue.ass_placement == umbra::player::AssCuePlacement::kNotAss &&
         std::isfinite(cue.region_x_percent) &&
         std::isfinite(cue.region_y_percent) &&
         std::isfinite(cue.region_width_percent) &&
         std::isfinite(cue.region_height_percent) &&
         cue.region_width_percent > 0 && cue.region_height_percent > 0;
}

bool SameRegionFlow(const umbra::player::TextCue& left,
                    const umbra::player::TextCue& right) {
  return left.region == right.region &&
         left.region_x_percent == right.region_x_percent &&
         left.region_y_percent == right.region_y_percent &&
         left.region_width_percent == right.region_width_percent &&
         left.region_height_percent == right.region_height_percent;
}

Rect RegionFlowRect(const umbra::player::TextCue& cue, const Rect& safe) {
  const auto full = static_cast<float>(std::centi::den);
  return Rect{
      safe.x + (safe.width * static_cast<float>(cue.region_x_percent) / full),
      safe.y + (safe.height * static_cast<float>(cue.region_y_percent) / full),
      safe.width * static_cast<float>(cue.region_width_percent) / full,
      safe.height * static_cast<float>(cue.region_height_percent) / full};
}

float ScrollProgress(const umbra::player::TextCue& cue, double media_time) {
  const double elapsed = media_time - cue.start_time;
  return static_cast<float>(
      std::clamp(elapsed / kCaptionRegionScrollSeconds, 0.0, 1.0));
}

void PlaceRegionFlows(std::vector<CaptionItem>& items,
                      const std::vector<std::size_t>& flow, const Rect& safe,
                      float padding, double media_time) {
  std::vector<bool> done(flow.size(), false);
  for (std::size_t first = 0; first < flow.size(); ++first) {
    if (done[first]) {
      continue;
    }
    const umbra::player::TextCue& lead = *items[flow[first]].cue;
    std::vector<std::size_t> members;
    for (std::size_t index = first; index < flow.size(); ++index) {
      if (!done[index] && SameRegionFlow(lead, *items[flow[index]].cue)) {
        done[index] = true;
        members.push_back(flow[index]);
      }
    }
    std::ranges::stable_sort(members, [&items](std::size_t a, std::size_t b) {
      return items[a].cue->start_time < items[b].cue->start_time;
    });
    const Rect region = RegionFlowRect(lead, safe);
    float bottom = region.Bottom();
    float lag = 0;
    const bool scrolls =
        lead.region_mode == umbra::player::CueRegionMode::kScrollUp;
    for (const std::size_t member : std::views::reverse(members)) {
      CaptionItem& item = items[member];
      const float height = item.paint.size.height + (2 * padding);
      item.box = Rect{region.x, bottom - height + lag, region.width, height};
      item.clip = region;
      item.placed = true;
      bottom -= height;
      if (scrolls) {
        lag += height * (1.0F - ScrollProgress(*item.cue, media_time));
      }
    }
  }
}

struct CaptionCollection {
  std::vector<CaptionItem> items;
  CaptionGroup plain;
  CaptionGroup ass;
  std::vector<std::size_t> flow;
};

struct CaptionAreas {
  Rect safe;
  Rect ass;
};

CaptionCollection CollectCaptionItems(
    const std::vector<const umbra::player::TextCue*>& active_cues,
    const CaptionPaintContext& context, const CaptionAreas& areas,
    double media_time) {
  const float padding = context.style->small * context.scale;
  CaptionCollection collection;
  collection.items.resize(active_cues.size());
  std::vector<std::string> regions;
  for (std::size_t index = 0; index < active_cues.size(); ++index) {
    const umbra::player::TextCue& cue = *active_cues[index];
    CaptionItem& item = collection.items[index];
    item.cue = &cue;
    const bool is_ass =
        cue.ass_placement != umbra::player::AssCuePlacement::kNotAss;
    umbra::text::CaptionCueLayout layout = CaptionLayoutOf(cue, context);
    const bool in_flow = IsRegionFlow(cue);
    const float inline_extent =
        cue.vertical ? areas.safe.height : areas.safe.width;
    float max_width =
        is_ass ? std::numeric_limits<float>::infinity()
               : std::max(0.0F, (inline_extent * layout.size_percent /
                                 static_cast<float>(std::centi::den)) -
                                    (2 * padding));
    if (in_flow) {
      max_width =
          std::max(0.0F, RegionFlowRect(cue, areas.safe).width - (2 * padding));
    }
    item.paint = ShapeCaption(cue, context, media_time, max_width,
                              RunSizeFactor(cue, areas.ass),
                              CueLanguage(*context.input, cue));
    if (in_flow) {
      collection.flow.push_back(index);
      continue;
    }
    layout.width = item.paint.size.width + (2 * padding);
    layout.height = item.paint.size.height + (2 * padding);
    layout.region_id = is_ass ? 0 : RegionId(cue.region, regions);
    CaptionGroup& group = is_ass ? collection.ass : collection.plain;
    group.layouts.push_back(layout);
    group.indices.push_back(index);
  }
  return collection;
}

umbra::text::CaptionRect AsCaptionRect(const Rect& rect) {
  return {.x = rect.x, .y = rect.y, .width = rect.width, .height = rect.height};
}

Rect AsRect(const umbra::text::CaptionRect& rect) {
  return {rect.x, rect.y, rect.width, rect.height};
}

struct CaptionDestination {
  Point displacement;
  Rect target;
};

CaptionDestination MoveCaption(
    const FrameInput& input, const CaptionMotions::Key& key, const Rect& home,
    const Rect& safe, std::span<const umbra::text::CaptionRect> obstacles) {
  const auto box = AsCaptionRect(home);
  const bool overlaps =
      std::ranges::any_of(obstacles, [&](const auto& obstacle) {
        return !home.Intersected(AsRect(obstacle)).Empty();
      });
  const auto area = AsCaptionRect(overlaps ? safe : safe.United(home));
  auto placed = box;
  auto target = box;
  if (input.caption_motions == nullptr) {
    placed = umbra::text::AvoidCaptionUi(box, area, obstacles);
    target = placed;
  } else {
    auto& entry = input.caption_motions->entries[key];
    entry.seen = true;
    constexpr double kMicrosPerMillisecond = std::kilo::num;
    const double now =
        static_cast<double>(input.now_us) / kMicrosPerMillisecond;
    placed =
        entry.motion.Update(box, area, obstacles, now, input.reduced_motion);
    target = entry.motion.Target(box, area);
    input.caption_motions->active |= entry.motion.Active(now);
  }
  return {.displacement = {placed.x - home.x, placed.y - home.y},
          .target = AsRect(target)};
}

struct CueGroup {
  CaptionMotions::Key key;
  std::vector<CaptionItem*> members;
  Rect home;
  Rect safe;
};

Rect SafeCaptionArea(const FrameInput& input, const Rect& area) {
  const auto insets = CaptionInsetsOf(input, area);
  return {area.x + insets.left, area.y + insets.top,
          std::max(0.0F, area.width - insets.left - insets.right),
          std::max(0.0F, area.height - insets.top - insets.bottom)};
}

CaptionMotions::Key MotionKey(const FrameInput& input,
                              const umbra::player::TextCue& cue) {
  const auto index = static_cast<std::size_t>(&cue - input.captions->data());
  CaptionMotions::Key key;
  if (index < input.caption_tracks.size()) {
    key.track = input.caption_tracks[index];
  }
  if (cue.has_region_box && !cue.region.empty()) {
    key.region = cue.region;
  } else {
    key.cue = cue.id;
    key.start = cue.start_time;
  }
  return key;
}

Rect PaintedBounds(const CaptionItem& item,
                   const CaptionPaintContext& context) {
  const auto& preferences = context.input->caption_preferences;
  const float margin = preferences.window_opacity.value_or(0) > 0
                           ? context.style->small * context.scale
                           : 0.0F;
  Rect bounds = item.box.Inflated(margin);
  if (item.clip.has_value()) {
    bounds = bounds.Intersected(*item.clip);
  }
  if (item.region_fill.has_value() &&
      RegionFillColour(*item.cue, preferences).alpha > 0) {
    bounds = bounds.United(*item.region_fill);
  }
  return bounds;
}

std::vector<CueGroup> GroupCaptions(const CaptionPaintContext& context,
                                    const CaptionAreas& areas,
                                    std::span<CaptionItem> items) {
  const auto& input = *context.input;
  std::vector<CueGroup> groups;
  for (CaptionItem& item : items) {
    if (!item.placed) {
      continue;
    }
    const auto& cue = *item.cue;
    const auto key = MotionKey(input, cue);
    const auto bounds = PaintedBounds(item, context);
    if (bounds.Empty()) {
      continue;
    }
    const bool is_ass =
        cue.ass_placement != umbra::player::AssCuePlacement::kNotAss;
    auto group = std::ranges::find_if(groups, [&](const CueGroup& existing) {
      if (!key.region.empty()) {
        return key == existing.key &&
               SameRegionFlow(cue, *existing.members.front()->cue);
      }
      const auto& first = *existing.members.front()->cue;
      return !is_ass &&
             first.ass_placement == umbra::player::AssCuePlacement::kNotAss &&
             cue.line_auto && first.line_auto && first.region.empty() &&
             cue.position == first.position && cue.vertical == first.vertical &&
             existing.key.track == key.track &&
             existing.home.x < bounds.Right() &&
             existing.home.Right() > bounds.x &&
             existing.home.y <= bounds.Bottom() &&
             existing.home.Bottom() >= bounds.y;
    });
    if (group == groups.end()) {
      groups.push_back(
          {.key = key,
           .members = {&item},
           .home = bounds,
           .safe = is_ass ? SafeCaptionArea(input, areas.ass) : areas.safe});
    } else {
      group->home = group->home.United(bounds);
      group->members.push_back(&item);
    }
  }
  return groups;
}

void AvoidCaptionObstacles(const CaptionPaintContext& context,
                           const CaptionAreas& areas,
                           std::span<CaptionItem> items,
                           std::span<const umbra::text::CaptionRect> occupied) {
  if (!context.input->caption_layout.avoid_controls) {
    return;
  }
  auto groups = GroupCaptions(context, areas, items);
  const auto clear = [occupied](const CueGroup& group) {
    return std::ranges::none_of(occupied, [&](const auto& obstacle) {
      return !group.home.Intersected(AsRect(obstacle)).Empty();
    });
  };
  std::ranges::stable_partition(groups, clear);
  std::vector<std::pair<Rect, Rect>> settled;
  std::vector<umbra::text::CaptionRect> obstacles(occupied.begin(),
                                                  occupied.end());
  for (const CueGroup& group : groups) {
    obstacles.resize(occupied.size());
    for (const auto& [original, target] : settled) {
      if (original.Intersected(group.home).Empty()) {
        obstacles.push_back(AsCaptionRect(target));
      }
    }
    const auto [delta, target] = MoveCaption(*context.input, group.key,
                                             group.home, group.safe, obstacles);
    settled.emplace_back(group.home, target);
    for (CaptionItem* item : group.members) {
      item->box = item->box.Translated(delta);
      if (item->clip.has_value()) {
        item->clip = item->clip->Translated(delta);
      }
      if (item->region_fill.has_value()) {
        item->region_fill = item->region_fill->Translated(delta);
      }
    }
  }
}

void PaintCaptions(DrawList* list, const FrameInput& input, const Style& style,
                   std::span<const umbra::text::CaptionRect> occupied) {
  const auto& preferences = input.caption_preferences;
  if (!preferences.enabled.value_or(true) || input.captions == nullptr ||
      input.captions->empty()) {
    return;
  }
  const auto active_cues = ActiveCaptions(input);
  const float density =
      std::isfinite(input.pixel_density) && input.pixel_density > 0
          ? input.pixel_density
          : 1.0F;
  const double max_size =
      static_cast<double>(kGlyphAtlasSize) /
      (static_cast<double>(kCaptionGlyphAtlasSafetyDivisor) * density);
  const Rect viewport{0, 0, input.viewport.width, input.viewport.height};
  const Rect ass_area = input.video_rect.Empty() ? viewport : input.video_rect;
  const float scale = CaptionScale(
      preferences, LargestCaptionSize(active_cues, style, max_size, ass_area),
      max_size);
  const CaptionPaintContext context{
      .input = &input, .style = &style, .scale = scale, .max_size = max_size};
  const double media_time = static_cast<double>(input.media_time_us) / 1.0e6;
  const float padding = style.small * scale;
  const Rect safe_area = SafeCaptionArea(input, viewport);
  const CaptionAreas areas{.safe = safe_area, .ass = ass_area};
  CaptionCollection collection =
      CollectCaptionItems(active_cues, context, areas, media_time);
  std::vector<CaptionItem>& items = collection.items;
  CaptionGroup& plain = collection.plain;
  CaptionGroup& ass = collection.ass;
  PlaceCaptions(items, viewport, input, plain.layouts, plain.indices);
  PlaceCaptions(items, ass_area, input, ass.layouts, ass.indices);
  PlaceRegionFlows(items, collection.flow, safe_area, padding, media_time);
  std::vector<const CaptionItem*> to_paint;
  for (const CaptionItem& item : items) {
    if (item.placed) {
      to_paint.push_back(&item);
    }
  }
  const float delta = CaptionOffsetDelta(input, to_paint);
  for (CaptionItem& item : items) {
    item.box.y += delta;
    if (item.clip.has_value()) {
      item.clip->y += delta;
    }
    if (HasRegionFill(*item.cue)) {
      item.region_fill =
          RegionFlowRect(*item.cue, safe_area).Translated(Point{0, delta});
    }
  }
  AvoidCaptionObstacles(context, areas, items, occupied);
  PaintRegionBackgrounds(list, input, to_paint);
  for (const CaptionItem* item : to_paint) {
    const ClipScope clip(list, *item);
    PaintCaptionWindow(list, *item, context);
  }
  for (const CaptionItem* item : to_paint) {
    const ClipScope clip(list, *item);
    PaintCaptionBackground(list, *item, context);
    PaintCaptionRunBackgrounds(list, *item, context);
  }
  for (const CaptionItem* item : to_paint) {
    const ClipScope clip(list, *item);
    PaintCaptionText(list, *item, context);
  }
}

Rect FitInside(const Rect& region, float aspect) {
  float width = region.width;
  float height = width / aspect;
  if (height > region.height) {
    height = region.height;
    width = height * aspect;
  }
  return Rect{region.x + ((region.width - width) / 2),
              region.y + ((region.height - height) / 2), width, height};
}

Rect BitmapRegionOf(const umbra::player::BitmapCue& cue, const Rect& area,
                    const Rect& safe, float density) {
  const float aspect =
      static_cast<float>(cue.width) / static_cast<float>(cue.height);
  if (cue.has_region) {
    const auto fraction = [](double percent) {
      return static_cast<float>(percent / static_cast<double>(std::centi::den));
    };
    const Rect region{area.x + (area.width * fraction(cue.region_x_percent)),
                      area.y + (area.height * fraction(cue.region_y_percent)),
                      area.width * fraction(cue.region_width_percent),
                      area.height * fraction(cue.region_height_percent)};
    return region.Empty() ? region : FitInside(region, aspect);
  }
  const float natural_width = static_cast<float>(cue.width) / density;
  const float natural_height = static_cast<float>(cue.height) / density;
  const float scale = std::min(
      {1.0F, safe.width / natural_width, safe.height / natural_height});
  const float width = natural_width * scale;
  const float height = natural_height * scale;
  return Rect{safe.x + ((safe.width - width) / 2), safe.Bottom() - height,
              width, height};
}

Rect KeepInside(Rect rect, const Rect& safe) {
  rect.x =
      std::clamp(rect.x, safe.x, std::max(safe.x, safe.Right() - rect.width));
  rect.y =
      std::clamp(rect.y, safe.y, std::max(safe.y, safe.Bottom() - rect.height));
  return rect;
}

void PaintBitmapCaptions(DrawList* list, const FrameInput& input,
                         std::span<const umbra::text::CaptionRect> occupied) {
  if (!input.caption_preferences.enabled.value_or(true) ||
      input.caption_bitmaps == nullptr || input.caption_bitmaps->empty()) {
    return;
  }
  const float density =
      std::isfinite(input.pixel_density) && input.pixel_density > 0
          ? input.pixel_density
          : 1.0F;
  const Rect viewport{0, 0, input.viewport.width, input.viewport.height};
  const Rect area = input.video_rect.Empty() ? viewport : input.video_rect;
  const Rect safe = SafeCaptionArea(input, area);
  const double media_time = static_cast<double>(input.media_time_us) / 1.0e6;
  std::vector<std::pair<Rect, std::shared_ptr<const umbra::player::BitmapCue>>>
      placements;
  for (const auto& cue : *input.caption_bitmaps) {
    if (cue == nullptr || cue->width == 0 || cue->height == 0 ||
        media_time < cue->start_time || media_time >= cue->end_time ||
        safe.Empty()) {
      continue;
    }
    const Rect placed = BitmapRegionOf(*cue, area, safe, density);
    if (!placed.Empty()) {
      Rect home = KeepInside(placed, safe);
      if (input.caption_layout.avoid_controls) {
        const CaptionMotions::Key key{.track = {},
                                      .region = {},
                                      .cue = cue->id,
                                      .start = cue->start_time,
                                      .bitmap = cue.get()};
        home = home.Translated(
            MoveCaption(input, key, home, safe, occupied).displacement);
      }
      placements.emplace_back(home, cue);
    }
  }
  if (placements.empty()) {
    return;
  }
  list->PushClip(viewport);
  for (const auto& [rect, cue] : placements) {
    list->DrawImage(rect, cue);
  }
  list->PopClip();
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
        style_(*input.style),
        view_model_(input.view_model),
        layout_(input.layout),
        list_(input.caption_fonts == nullptr
                  ? nullptr
                  : input.caption_fonts->Attachments()) {}

  DrawList Run() {
    const bool captions =
        input_.caption_preferences.enabled.value_or(true) &&
        ((input_.captions != nullptr && !input_.captions->empty()) ||
         (input_.caption_bitmaps != nullptr &&
          !input_.caption_bitmaps->empty()));
    collect_occupied_ = captions && input_.caption_layout.avoid_controls;
    clip_ = {0, 0, input_.viewport.width, input_.viewport.height};
    if (layout_->error.has_value()) {
      PaintError(*layout_->error);
    }
    if (layout_->spinner.has_value()) {
      PaintSpinner(*layout_->spinner);
    }
    PaintSeekFeedback();
    if (input_.chrome_alpha > 0) {
      const bool hold_to_band = view_model_->modes.ad_active &&
                                input_.animator != nullptr &&
                                input_.animator->Active(input_.now_us);
      if (hold_to_band) {
        list_.PushClip(layout_->band);
        clip_ = clip_.Intersected(layout_->band);
      }
      PaintChrome();
      if (hold_to_band) {
        list_.PopClip();
        clip_ = {0, 0, input_.viewport.width, input_.viewport.height};
      }
      if (layout_->menu.has_value()) {
        Occupy(layout_->menu->panel);
        PaintMenu(list_, *layout_->menu, style_, input_.interaction,
                  input_.chrome_alpha);
      }
    } else {
      PaintRestingTrack();
    }
    if (input_.caption_motions != nullptr) {
      input_.caption_motions->active = false;
    }
    if (captions) {
      const auto first = list_.Size();
      PaintBitmapCaptions(&list_, input_, occupied_);
      PaintCaptions(&list_, input_, style_, occupied_);
      list_.MoveToBack(first);
    }
    if (input_.caption_motions != nullptr) {
      auto& entries = input_.caption_motions->entries;
      std::erase_if(entries,
                    [](const auto& item) { return !item.second.seen; });
      for (auto& [key, entry] : entries) {
        entry.seen = false;
      }
    }
    return std::move(list_);
  }

 private:
  void Occupy(const Rect& rect, float alpha = 1.0F) {
    if (!collect_occupied_ || alpha * opacity_ <= 0) {
      return;
    }
    const Rect clipped = transform_.Bounds(rect).Intersected(clip_);
    if (group_ != nullptr) {
      *group_ = group_->United(clipped);
      return;
    }
    AddOccupied(clipped);
  }

  void AddOccupied(const Rect& rect) {
    if (rect.Empty() || std::ranges::any_of(occupied_, [&](const auto& other) {
          return rect.Intersected(AsRect(other)) == rect;
        })) {
      return;
    }
    occupied_.push_back(AsCaptionRect(rect));
  }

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

  template <typename Paint>
  void Moved(const Pose& pose, const Rect& box, Paint paint) {
    if (pose.Still()) {
      paint();
      return;
    }
    const auto motion = pose.Over(box);
    const Affine previous = transform_;
    const float previous_opacity = opacity_;
    transform_ = previous.After(motion);
    opacity_ *= pose.opacity;
    list_.PushMotion(motion, pose.opacity);
    ++moving_;
    paint();
    --moving_;
    list_.PopMotion();
    transform_ = previous;
    opacity_ = previous_opacity;
  }

  void PaintIcon(const Rect& rect, IconId icon, const Rgba& colour, float alpha,
                 const std::optional<IconMotion>& motion) {
    if (!motion.has_value()) {
      Occupy(rect, colour.alpha);
      list_.DrawIcon(rect, icon, colour);
      return;
    }
    const Rgba tint = motion->pose.colour.has_value()
                          ? Scaled(*motion->pose.colour, alpha)
                          : colour;
    for (const DecorationMotion& decoration : motion->decorations) {
      Moved(decoration.pose, rect, [&] {
        Occupy(rect, decoration.pose.colour.value_or(colour).alpha * alpha);
        list_.DrawShape(rect, icon, decoration.shape,
                        decoration.pose.colour.has_value()
                            ? Scaled(*decoration.pose.colour, alpha)
                            : colour,
                        ShapeCells{.needed = 1, .stands_in = false});
      });
    }
    Moved(motion->pose, rect, [&] {
      Occupy(rect, tint.alpha);
      if (motion->layers.empty()) {
        list_.DrawIcon(rect, icon, tint);
      }
      ShapeCells cells{.needed = motion->layers.size(), .stands_in = true};
      for (const IconLayer& layer : motion->layers) {
        list_.DrawShape(
            rect, icon, layer.shape,
            layer.colour.has_value() ? Scaled(*layer.colour, alpha) : tint,
            cells);
        cells = ShapeCells{.needed = 0, .stands_in = false};
      }
    });
  }

  [[nodiscard]] std::optional<IconMotion> ControlMotion(
      const ControlLayout& control) const {
    if (input_.animator == nullptr) {
      return std::nullopt;
    }
    return input_.animator->Control(control.id, control.icon_id, input_.now_us);
  }

  void PaintRing(const Rect& around, float radius) {
    if (moving_ > 0) {
      rings_.emplace_back(around, radius);
      return;
    }
    const float gap = style_.tight / 2;
    Occupy(around.Inflated(gap * 2), style_.focus_ring.alpha);
    list_.StrokeRoundedRect(around.Inflated(gap * 2), radius + (gap * 2), gap,
                            Scaled(style_.focus_ring, input_.chrome_alpha));
  }

  void PaintText(const ShapedText& shaped, Point origin, float size,
                 const Rgba& color) {
    if (collect_occupied_) {
      const auto metrics = input_.shaper->Metrics();
      Occupy(Rect{origin.x, origin.y - (metrics.ascent * size),
                  shaped.advance * size,
                  (metrics.ascent + metrics.descent) * size},
             color.alpha);
    }
    float x = origin.x;
    for (const ShapedGlyph& glyph : shaped.glyphs) {
      list_.DrawGlyph(glyph.glyph,
                      Point{x + (glyph.x_offset * size),
                            origin.y - (glyph.y_offset * size)},
                      size, color, glyph.face_id);
      x += glyph.x_advance * size;
    }
  }

  void PaintButton(const ControlLayout& control, const ControlView& view) {
    const float alpha = input_.chrome_alpha;
    const bool disabled = !view.enabled;
    const ButtonColours& colours = ColoursFor(control.id, disabled);
    Occupy(control.hit, colours.background.alpha * alpha);
    list_.FillRoundedRect(control.hit, style_.button_radius,
                          Scaled(colours.background, alpha));
    const float icon_alpha = disabled ? alpha * style_.disabled_opacity : alpha;
    const std::optional<IconMotion> motion = ControlMotion(control);
    if (control.label.has_value()) {
      const bool at_edge = view_model_->seek_bar.at_live_edge;
      const Rgba& dot = at_edge ? style_.accent : style_.text_secondary;
      PaintIcon(control.icon, control.icon_id, Scaled(dot, icon_alpha),
                icon_alpha, motion);
      PaintText(control.label->shaped, control.label->origin,
                control.label->font_size,
                Scaled(colours.foreground, icon_alpha));
    } else {
      PaintIcon(control.icon, control.icon_id,
                Scaled(colours.foreground, icon_alpha), icon_alpha, motion);
    }
    if (Focused(control.id)) {
      PaintRing(control.hit, style_.button_radius);
    }
  }

  [[nodiscard]] float TrackAlpha() const {
    const umbra::ui::ProgressSection& progress = view_model_->progress;
    return progress.visible && progress.idle == umbra::ui::IdleMode::kProgress
               ? 1.0F
               : input_.chrome_alpha;
  }

  void PaintRestingTrack() {
    const ControlLayout* control = layout_->Find(ControlId::kSeekBar);
    const ControlView* view = umbra::ui::FindControl(
        view_model_->controls.controls, ControlId::kSeekBar);
    if (control != nullptr && view != nullptr && TrackAlpha() > 0) {
      PaintSeek(*control, *view);
    }
  }

  void PaintSeek(const ControlLayout& control, const ControlView& view) {
    const umbra::ui::ProgressSection& progress = view_model_->progress;
    const bool resting = progress.visible && !progress.awake;
    if (resting && progress.rest == umbra::ui::ProgressRest::kHidden) {
      return;
    }
    const float alpha = TrackAlpha();
    const umbra::ui::SeekBarSection& seek_bar = view_model_->seek_bar;
    const Window window = WindowOf(seek_bar);
    const Rect& track = control.track;
    const float radius = track.height / 2;
    const double fraction = seek_bar.scrub.has_value()
                                ? seek_bar.scrub->fraction
                                : FractionOf(window, Position());
    const float played_width = track.width * static_cast<float>(fraction);
    Moved(TrackPose(), track, [&] {
      Occupy(track, alpha);
      list_.FillRoundedRect(track, radius, Scaled(style_.track, alpha));
      const bool buffered =
          !resting || progress.rest == umbra::ui::ProgressRest::kBuffered;
      for (const umbra::ui::TimeRange& range :
           buffered ? std::span(seek_bar.buffered)
                    : std::span<const umbra::ui::TimeRange>()) {
        const double from = FractionOf(window, range.start_us);
        const double to = FractionOf(window, range.end_us);
        if (to > from) {
          const float width = track.width * static_cast<float>(to - from);
          list_.FillRoundedRect(
              Rect{track.FromStart(track.width * static_cast<float>(from),
                                   width, control.rtl),
                   track.y, width, track.height},
              radius, Scaled(style_.buffered, alpha));
        }
      }
      if (played_width > 0) {
        list_.FillRoundedRect(
            Rect{track.FromStart(0, played_width, control.rtl), track.y,
                 played_width, track.height},
            radius, Scaled(style_.played, alpha));
      }
      PaintAdMarkers(seek_bar, window, control, alpha);
    });
    const bool knob_shown =
        progress.knob == umbra::ui::ProgressKnob::kAlways ||
        (progress.knob == umbra::ui::ProgressKnob::kAwake && !resting);
    if (knob_shown && view.enabled) {
      const float diameter = style_.medium;
      const Rect knob{
          track.FromStart(played_width, 0, control.rtl) - (diameter / 2),
          track.Centre().y - (diameter / 2), diameter, diameter};
      Moved(KnobPose(), knob, [&] {
        Occupy(knob, style_.accent.alpha * alpha);
        list_.FillRoundedRect(knob, diameter / 2, Scaled(style_.accent, alpha));
      });
    }
    if (Focused(control.id)) {
      PaintRing(track.Inflated(style_.small), style_.radius_pill);
    }
  }

  [[nodiscard]] Pose TrackPose() const {
    return input_.animator == nullptr ? Pose{}
                                      : input_.animator->Track(input_.now_us);
  }

  [[nodiscard]] Pose KnobPose() const {
    return input_.animator == nullptr ? Pose{}
                                      : input_.animator->Knob(input_.now_us);
  }

  void PaintAdMarkers(const umbra::ui::SeekBarSection& seek_bar,
                      const Window& window, const ControlLayout& control,
                      float alpha) {
    const Rect& track = control.track;
    for (const umbra::ui::AdTimelineMarker& marker : seek_bar.ad_markers) {
      if (marker.style != umbra::ui::AdMarkerStyle::kHighlight ||
          marker.start_us > window.end ||
          marker.start_us + marker.duration_us < window.start) {
        continue;
      }
      const double from = FractionOf(window, marker.start_us);
      const double to =
          FractionOf(window, marker.start_us + marker.duration_us);
      const float width =
          std::max(track.width * static_cast<float>(to - from), track.height);
      const Rgba& colour =
          marker.played ? style_.buffered : style_.text_primary;
      const float clipped =
          std::min(width, track.width * static_cast<float>(1 - from));
      list_.FillRoundedRect(
          Rect{track.FromStart(track.width * static_cast<float>(from), clipped,
                               control.rtl),
               track.y, clipped, track.height},
          track.height / 2, Scaled(colour, alpha));
    }
  }

  void PaintVolume(const ControlLayout& control, const ControlView& view) {
    const float alpha = input_.chrome_alpha;
    const Rect& track = control.track;
    const float radius = track.height / 2;
    Occupy(track, alpha);
    list_.FillRoundedRect(track, radius, Scaled(style_.track, alpha));
    const double span = view.value_max - view.value_min;
    const double fraction =
        span > 0
            ? std::clamp((view.value_now - view.value_min) / span, 0.0, 1.0)
            : 0.0;
    const float filled = track.width * static_cast<float>(fraction);
    if (filled > 0) {
      list_.FillRoundedRect(Rect{track.FromStart(0, filled, control.rtl),
                                 track.y, filled, track.height},
                            radius, Scaled(style_.played, alpha));
    }
    const float diameter = style_.medium;
    const Rect knob{track.FromStart(filled, 0, control.rtl) - (diameter / 2),
                    track.Centre().y - (diameter / 2), diameter, diameter};
    Occupy(knob, style_.accent.alpha * alpha);
    list_.FillRoundedRect(knob, diameter / 2, Scaled(style_.accent, alpha));
    if (Focused(control.id)) {
      PaintRing(track.Inflated(style_.small), style_.radius_pill);
    }
  }

  void PaintClock(std::size_t item) {
    if (layout_->time_box.has_value()) {
      AsItem(layout_->time_region, item, *layout_->time_box, [&] {
        PaintTime(*layout_->time_box, TimeSide::kPrimary,
                  layout_->time_baseline);
      });
      ++item;
    }
    if (layout_->secondary_time_box.has_value()) {
      AsItem(layout_->secondary_time_region, item, *layout_->secondary_time_box,
             [&] {
               PaintTime(*layout_->secondary_time_box, TimeSide::kSecondary,
                         layout_->secondary_time_baseline);
             });
    }
  }

  void PaintTime(const Rect& box, TimeSide side, float baseline) {
    const umbra::ui::SeekBarSection& seek_bar = view_model_->seek_bar;
    const Micros shown =
        seek_bar.scrub.has_value() ? seek_bar.scrub->position_us : Position();
    const std::string text =
        TimeText(seek_bar, view_model_->progress.time_mode, side,
                 layout_->combined_time, shown, *input_.catalogue, false);
    const ShapedText shaped = input_.shaper->ShapeClock(text);
    PaintText(shaped,
              Point{box.FromStart(0, shaped.advance * layout_->time_font_size,
                                  view_model_->modes.control_bar_rtl),
                    baseline},
              layout_->time_font_size,
              Scaled(style_.text_primary, input_.chrome_alpha));
  }

  static constexpr auto kRegions =
      std::to_array<std::string_view>({"top", "centre", "bottom", "edge"});

  [[nodiscard]] static std::size_t RegionIndex(std::string_view region) {
    return static_cast<std::size_t>(std::ranges::distance(
        kRegions.begin(), std::ranges::find(kRegions, region)));
  }

  [[nodiscard]] Rect RegionBox(std::string_view region) const {
    for (std::size_t i = 0; i < layout_->surface_regions.size(); ++i) {
      if (layout_->surface_regions[i] == region) {
        return layout_->surfaces[i];
      }
    }
    std::optional<Rect> box;
    const auto add = [&box](const Rect& rect) {
      if (!box.has_value()) {
        box = rect;
        return;
      }
      const float left = std::min(box->x, rect.x);
      const float top = std::min(box->y, rect.y);
      box = Rect{left, top, std::max(box->Right(), rect.Right()) - left,
                 std::max(box->Bottom(), rect.Bottom()) - top};
    };
    for (const ControlLayout& control : layout_->controls) {
      if (control.region == region) {
        add(control.hit);
      }
    }
    if (layout_->time_box.has_value() && layout_->time_region == region) {
      add(*layout_->time_box);
    }
    if (layout_->secondary_time_box.has_value() &&
        layout_->secondary_time_region == region) {
      add(*layout_->secondary_time_box);
    }
    return box.value_or(Rect{});
  }

  template <typename Paint>
  void InRegion(std::string_view region, Paint paint) {
    const std::size_t index = RegionIndex(region);
    Rect* const outer = group_;
    if (index < region_bounds_.size()) {
      group_ = &region_bounds_.at(index);
    }
    if (input_.animator == nullptr) {
      paint();
    } else {
      const Pose pose = input_.animator->Region(region, index, input_.now_us);
      if (pose.Still()) {
        paint();
      } else {
        Moved(pose, RegionBox(region), paint);
      }
    }
    group_ = outer;
  }

  template <typename Paint>
  void AsItem(std::string_view region, std::size_t index, const Rect& box,
              Paint paint) {
    InRegion(region, [&] {
      const Pose pose = input_.animator == nullptr
                            ? Pose{}
                            : input_.animator->Items(index, input_.now_us);
      Moved(pose, box, [&] {
        Occupy(box, input_.chrome_alpha);
        paint();
      });
    });
  }

  void PaintChrome() {
    for (std::size_t i = 0; i < layout_->surfaces.size(); ++i) {
      const Rect& surface = layout_->surfaces[i];
      InRegion(layout_->surface_regions[i], [&] {
        Occupy(surface, style_.scrim.alpha);
        list_.FillRoundedRect(surface, 0,
                              Scaled(style_.scrim, input_.chrome_alpha));
      });
    }
    std::size_t item = 0;
    for (const ControlLayout& control : layout_->controls) {
      const ControlView* view =
          umbra::ui::FindControl(view_model_->controls.controls, control.id);
      if (view == nullptr) {
        continue;
      }
      AsItem(control.region, item, control.hit, [&] {
        if (control.id == ControlId::kSeekBar) {
          PaintSeek(control, *view);
        } else if (control.slider) {
          PaintVolume(control, *view);
        } else {
          PaintButton(control, *view);
        }
      });
      ++item;
    }
    PaintClock(item);
    for (const Rect& region : region_bounds_) {
      AddOccupied(region);
    }
    for (const auto& [around, radius] : rings_) {
      PaintRing(around, radius);
    }
    rings_.clear();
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

  void PaintSeekFeedback() {
    if (input_.animator == nullptr || view_model_->modes.ad_active) {
      return;
    }
    const std::optional<SeekFeedback> feedback =
        input_.animator->Seek(input_.now_us);
    if (!feedback.has_value()) {
      return;
    }
    const float side = style_.target;
    const float middle = input_.viewport.width / 2;
    const float offset = feedback->backwards ? -middle / 2 : middle / 2;
    const Rect box{middle + offset - (side / 2),
                   (input_.viewport.height / 2) - (side / 2), side, side};
    PaintIcon(box, feedback->icon, style_.text_primary, 1, feedback->motion);
  }

  void PaintSpinner(const SpinnerLayout& spinner) {
    if (input_.animator != nullptr) {
      if (const std::optional<IconMotion> motion =
              input_.animator->Spinner(input_.now_us)) {
        const float side = style_.target;
        PaintIcon(Rect{spinner.centre.x - (side / 2),
                       spinner.centre.y - (side / 2), side, side},
                  IconId::kSpinner, style_.accent, 1, motion);
        return;
      }
    }
    const float radius = spinner.radius + (spinner.dot / 2);
    Occupy(Rect{spinner.centre.x - radius, spinner.centre.y - radius,
                2 * radius, 2 * radius},
           style_.accent.alpha);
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
    const Pose pose = input_.animator == nullptr
                          ? Pose{}
                          : input_.animator->Region("centre", 0, input_.now_us);
    Moved(pose, error.panel, [&] { PaintErrorPanel(error); });
  }

  void PaintErrorPanel(const ErrorLayout& error) {
    Occupy(error.panel);
    list_.FillAndStrokeRoundedRect(error.panel, style_.radius_large,
                                   style_.elevated, 1, style_.border);
    list_.PushClip(error.panel);
    PaintIcon(error.icon, IconId::kError, style_.text_primary, 1,
              input_.animator == nullptr
                  ? std::nullopt
                  : input_.animator->Error(input_.now_us));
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
  std::vector<umbra::text::CaptionRect> occupied_;
  std::array<Rect, kRegions.size()> region_bounds_{};
  Rect* group_ = nullptr;
  Rect clip_;
  Affine transform_;
  float opacity_ = 1;
  bool collect_occupied_ = false;
  int moving_ = 0;
  std::vector<std::pair<Rect, float>> rings_;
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
