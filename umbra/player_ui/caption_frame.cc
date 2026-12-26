#include "umbra/player_ui/caption_frame.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "penumbra/interface/port.h"
#include "penumbra/interface/port_types.h"
#include "umbra/player/player.h"
#include "umbra/player/port_access.h"
#include "umbra/player/settings_access.h"
#include "umbra/player/text_track.h"
#include "umbra/settings/settings_keys.h"
#include "umbra/settings/store.h"
#include "umbra/text/caption_preferences.h"
#include "umbra/ui/view_model_json.h"

namespace umbra::player_ui {
namespace {

constexpr double kFullPercent = 100.0;
constexpr double kCentrePercent = 50.0;
constexpr double kMaxLine = 1000.0;
constexpr double kMicrosPerSecond = 1'000'000.0;
constexpr double kInt64Limit = 9223372036854775808.0;
constexpr int kMaxCues = 64;

enum class Anchor { kStart, kCentre, kEnd };

struct AxisPlacement {
  bool from_end = false;
  Anchor anchor = Anchor::kStart;
  bool lines = false;
  double offset = 0;
  std::optional<double> extent;
};

struct TextAlignment {
  Anchor anchor = Anchor::kCentre;
  bool physical = false;
};

std::string_view AnchorName(Anchor anchor) {
  switch (anchor) {
    case Anchor::kStart:
      return "start";
    case Anchor::kCentre:
      return "centre";
    case Anchor::kEnd:
      return "end";
  }
  return "start";
}

double Clamped(double value, double fallback) {
  if (!std::isfinite(value)) {
    return fallback;
  }
  return std::clamp(value, 0.0, kFullPercent);
}

std::int64_t Micros(double seconds) {
  if (!std::isfinite(seconds)) {
    return 0;
  }
  const double micros = seconds * kMicrosPerSecond;
  if (micros >= kInt64Limit) {
    return std::numeric_limits<std::int64_t>::max();
  }
  if (micros <= -kInt64Limit) {
    return std::numeric_limits<std::int64_t>::min();
  }
  return static_cast<std::int64_t>(std::llround(micros));
}

Anchor AlignmentOf(std::string_view value, bool right_to_left) {
  if (value == "left" || value == "line-left") {
    return Anchor::kStart;
  }
  if (value == "right" || value == "line-right") {
    return Anchor::kEnd;
  }
  if (value == "start" || value == "end") {
    return (value == "start") != right_to_left ? Anchor::kStart : Anchor::kEnd;
  }
  return Anchor::kCentre;
}

Anchor LineAnchorOf(std::string_view value) {
  if (value == "center" || value == "centre") {
    return Anchor::kCentre;
  }
  if (value == "end") {
    return Anchor::kEnd;
  }
  return Anchor::kStart;
}

bool IsAss(const player::TextCue& cue) {
  return cue.ass_placement != player::AssCuePlacement::kNotAss;
}

Anchor PositionAnchor(const player::TextCue& cue) {
  const bool right_to_left = cue.right_to_left && !IsAss(cue);
  return AlignmentOf(
      cue.position_alignment == "auto" ? cue.alignment : cue.position_alignment,
      right_to_left);
}

double PositionPercent(const player::TextCue& cue, Anchor anchor) {
  if (!IsAss(cue) && cue.position_alignment == "auto" &&
      cue.position == kCentrePercent) {
    if (anchor == Anchor::kStart) {
      return 0.0;
    }
    if (anchor == Anchor::kEnd) {
      return kFullPercent;
    }
  }
  return IsAss(cue) ? cue.position : Clamped(cue.position, kCentrePercent);
}

int SnapLine(const player::TextCue& cue) {
  if (cue.line_auto || !std::isfinite(cue.line)) {
    return -1;
  }
  return static_cast<int>(
      std::lround(std::clamp(cue.line, -kMaxLine, kMaxLine)));
}

double MaximumExtent(Anchor anchor, double offset) {
  switch (anchor) {
    case Anchor::kStart:
      return kFullPercent - offset;
    case Anchor::kEnd:
      return offset;
    case Anchor::kCentre:
      return std::min(offset, kFullPercent - offset) * 2.0;
  }
  return kFullPercent;
}

AxisPlacement InlineAxis(const player::TextCue& cue) {
  const Anchor anchor = PositionAnchor(cue);
  AxisPlacement axis;
  axis.anchor = anchor;
  axis.offset = PositionPercent(cue, anchor);
  const double size = Clamped(cue.size, kFullPercent);
  axis.extent =
      IsAss(cue) ? size : std::min(size, MaximumExtent(anchor, axis.offset));
  return axis;
}

std::string_view WritingModeName(const player::TextCue& cue) {
  if (!cue.vertical) {
    return "horizontal";
  }
  return cue.vertical_growing_right ? "vertical_lr" : "vertical_rl";
}

AxisPlacement BlockAxis(const player::TextCue& cue) {
  AxisPlacement axis;
  if (cue.snap_to_lines && !IsAss(cue)) {
    const int line = SnapLine(cue);
    const int index = line < 0 ? std::max(0, -line - 1) : line;
    axis.lines = true;
    axis.offset = index;
    if (cue.vertical ? !cue.vertical_growing_right : line < 0) {
      axis.from_end = true;
      axis.anchor = Anchor::kEnd;
    }
    return axis;
  }
  axis.anchor = LineAnchorOf(cue.line_alignment);
  axis.offset = IsAss(cue) ? cue.line : Clamped(cue.line, 0.0);
  return axis;
}

void WriteAxis(ui::JsonWriter& out, const AxisPlacement& axis) {
  out.Begin('{');
  out.Key("from");
  out.String(axis.from_end ? "end" : "start");
  out.Key("anchor");
  out.String(AnchorName(axis.anchor));
  out.Key("unit");
  out.String(axis.lines ? "lines" : "percent");
  out.Key("offset");
  out.Double(axis.offset);
  out.Key("extent");
  if (axis.extent.has_value()) {
    out.Double(*axis.extent);
  } else {
    out.Null();
  }
  out.End('}');
}

std::string Hex(std::uint32_t value, int digits) {
  constexpr std::string_view kDigits = "0123456789abcdef";
  std::string text(static_cast<std::size_t>(digits), '0');
  for (int index = digits - 1; index >= 0; --index) {
    text[static_cast<std::size_t>(index)] = kDigits[value & 0xFU];
    value >>= 4U;
  }
  return text;
}

std::string ColourText(const penumbra::CaptionColor& colour) {
  return "#" + Hex(colour.red, 2) + Hex(colour.green, 2) + Hex(colour.blue, 2);
}

std::string_view FontFamilyName(penumbra::CaptionFontFamily family) {
  switch (family) {
    case penumbra::CaptionFontFamily::kDefault:
      return "default";
    case penumbra::CaptionFontFamily::kMonospaceSerif:
      return "monospace_serif";
    case penumbra::CaptionFontFamily::kProportionalSerif:
      return "proportional_serif";
    case penumbra::CaptionFontFamily::kMonospaceSans:
      return "monospace_sans";
    case penumbra::CaptionFontFamily::kProportionalSans:
      return "proportional_sans";
    case penumbra::CaptionFontFamily::kCasual:
      return "casual";
    case penumbra::CaptionFontFamily::kCursive:
      return "cursive";
    case penumbra::CaptionFontFamily::kSmallCaps:
      return "small_caps";
  }
  return "default";
}

std::string_view EdgeName(penumbra::CaptionEdgeStyle edge) {
  switch (edge) {
    case penumbra::CaptionEdgeStyle::kNone:
      return "none";
    case penumbra::CaptionEdgeStyle::kRaised:
      return "raised";
    case penumbra::CaptionEdgeStyle::kDepressed:
      return "depressed";
    case penumbra::CaptionEdgeStyle::kUniform:
      return "uniform";
    case penumbra::CaptionEdgeStyle::kDropShadow:
      return "drop_shadow";
  }
  return "none";
}

void WriteNumber(ui::JsonWriter& out, std::string_view key,
                 const std::optional<double>& value) {
  out.Key(key);
  if (value.has_value()) {
    out.Double(*value);
  } else {
    out.Null();
  }
}

void WriteColour(ui::JsonWriter& out, std::string_view key,
                 const std::optional<penumbra::CaptionColor>& value) {
  out.Key(key);
  if (value.has_value()) {
    out.String(ColourText(*value));
  } else {
    out.Null();
  }
}

void WritePreferences(ui::JsonWriter& out,
                      const penumbra::CaptionPreferences& preferences) {
  out.Begin('{');
  out.Key("enabled");
  if (preferences.enabled.has_value()) {
    out.Bool(*preferences.enabled);
  } else {
    out.Null();
  }
  out.Key("font_family");
  if (preferences.font_family.has_value()) {
    out.String(FontFamilyName(*preferences.font_family));
  } else {
    out.Null();
  }
  WriteNumber(out, "font_size_scale", preferences.font_size_scale);
  WriteColour(out, "text_color", preferences.text_color);
  WriteNumber(out, "text_opacity", preferences.text_opacity);
  WriteColour(out, "background_color", preferences.background_color);
  WriteNumber(out, "background_opacity", preferences.background_opacity);
  WriteColour(out, "window_color", preferences.window_color);
  WriteNumber(out, "window_opacity", preferences.window_opacity);
  out.Key("edge_style");
  if (preferences.edge_style.has_value()) {
    out.String(EdgeName(*preferences.edge_style));
  } else {
    out.Null();
  }
  out.Key("position_offset_percent");
  if (preferences.position_offset_percent.has_value()) {
    out.Int(*preferences.position_offset_percent);
  } else {
    out.Null();
  }
  out.End('}');
}

void WriteRun(ui::JsonWriter& out, const player::StyledTextRun& run) {
  out.Begin('{');
  out.Key("text");
  out.String(run.text);
  out.Key("voice");
  out.String(run.voice);
  out.Key("language");
  out.String(run.language);
  out.Key("classes");
  out.Begin('[');
  for (const std::string& name : run.classes) {
    out.String(name);
  }
  out.End(']');
  out.Key("bold");
  out.Bool(run.bold);
  out.Key("italic");
  out.Bool(run.italic);
  out.Key("underline");
  out.Bool(run.underline);
  out.Key("font_family");
  if (run.font_family.empty()) {
    out.Null();
  } else {
    out.String(run.font_family);
  }
  out.Key("font_size");
  out.Double(std::isfinite(run.font_size) && run.font_size > 0 ? run.font_size
                                                               : 0.0);
  out.Key("colour");
  if (run.has_foreground_color) {
    const std::uint32_t argb = run.foreground_argb;
    out.String("#" + Hex(argb & 0xFFFFFFU, 6) + Hex(argb >> 24U, 2));
  } else {
    out.Null();
  }
  out.Key("background");
  if (run.has_background_color) {
    const std::uint32_t argb = run.background_argb;
    out.String("#" + Hex(argb & 0xFFFFFFU, 6) + Hex(argb >> 24U, 2));
  } else {
    out.Null();
  }
  out.End('}');
}

struct CollectedCue {
  std::size_t track = 0;
  player::TextCue cue;
};

void WriteCue(ui::JsonWriter& out, const CollectedCue& collected) {
  const player::TextCue& cue = collected.cue;
  const bool vertical = cue.vertical;
  const bool right_to_left = cue.right_to_left && !IsAss(cue);
  out.Begin('{');
  out.Key("track");
  out.Int(static_cast<std::int64_t>(collected.track));
  out.Key("id");
  out.String(std::to_string(cue.id));
  out.Key("start_us");
  out.Int(Micros(cue.start_time));
  out.Key("end_us");
  out.Int(Micros(cue.end_time));
  out.Key("region");
  if (cue.region.empty()) {
    out.Null();
  } else {
    out.String(cue.region);
  }
  out.Key("writing_mode");
  out.String(WritingModeName(cue));
  out.Key("direction");
  out.String(cue.right_to_left ? "rtl" : "ltr");
  out.Key("text_align");
  switch (AlignmentOf(cue.alignment, right_to_left)) {
    case Anchor::kStart:
      out.String("left");
      break;
    case Anchor::kCentre:
      out.String("centre");
      break;
    case Anchor::kEnd:
      out.String("right");
      break;
  }
  out.Key("placement");
  out.String(cue.ass_placement == player::AssCuePlacement::kPositioned
                 ? "fixed"
                 : "flow");
  const AxisPlacement inline_axis = InlineAxis(cue);
  const AxisPlacement block_axis = BlockAxis(cue);
  AxisPlacement horizontal = vertical ? block_axis : inline_axis;
  AxisPlacement vertical_axis = vertical ? inline_axis : block_axis;
  if (vertical) {
    horizontal.extent.reset();
  } else {
    vertical_axis.extent.reset();
  }
  out.Key("box");
  out.Begin('{');
  out.Key("horizontal");
  WriteAxis(out, horizontal);
  out.Key("vertical");
  WriteAxis(out, vertical_axis);
  out.End('}');
  out.Key("fade_in_us");
  out.Int(Micros(std::max(0.0, cue.fade_in_seconds)));
  out.Key("fade_out_us");
  out.Int(Micros(std::max(0.0, cue.fade_out_seconds)));
  out.Key("line_height");
  out.Double(std::isfinite(cue.line_height) && cue.line_height > 0
                 ? cue.line_height
                 : 0.0);
  out.Key("font_size_basis_height");
  out.Double(std::isfinite(cue.font_size_basis_height) &&
                     cue.font_size_basis_height > 0
                 ? cue.font_size_basis_height
                 : 0.0);
  out.Key("runs");
  out.Begin('[');
  for (const player::StyledTextRun& run : cue.runs) {
    WriteRun(out, run);
  }
  out.End(']');
  out.Key("ruby");
  if (cue.ruby_annotation.empty()) {
    out.Null();
  } else {
    out.String(cue.ruby_annotation);
  }
  out.End('}');
}

bool HasRegionBackground(const player::TextCue& cue) {
  return cue.has_region_box && cue.has_region_background &&
         !cue.region.empty() && (cue.region_background_argb >> 24U) != 0U &&
         std::isfinite(cue.region_x_percent) &&
         std::isfinite(cue.region_y_percent) &&
         std::isfinite(cue.region_width_percent) &&
         std::isfinite(cue.region_height_percent);
}

void WriteRegionBackground(ui::JsonWriter& out, const CollectedCue& collected) {
  const player::TextCue& cue = collected.cue;
  const double x = Clamped(cue.region_x_percent, 0.0);
  const double y = Clamped(cue.region_y_percent, 0.0);
  out.Begin('{');
  out.Key("track");
  out.Int(static_cast<std::int64_t>(collected.track));
  out.Key("region");
  out.String(cue.region);
  out.Key("x");
  out.Double(x);
  out.Key("y");
  out.Double(y);
  out.Key("width");
  out.Double(
      std::min(Clamped(cue.region_width_percent, 0.0), kFullPercent - x));
  out.Key("height");
  out.Double(
      std::min(Clamped(cue.region_height_percent, 0.0), kFullPercent - y));
  out.Key("colour");
  const std::uint32_t argb = cue.region_background_argb;
  out.String("#" + Hex(argb & 0xFFFFFFU, 6) + Hex(argb >> 24U, 2));
  out.End('}');
}

void WriteRegionBackgrounds(ui::JsonWriter& out,
                            const std::vector<CollectedCue>& cues) {
  std::vector<const CollectedCue*> written;
  out.Begin('[');
  for (const CollectedCue& collected : cues) {
    if (!HasRegionBackground(collected.cue) ||
        std::ranges::any_of(written, [&](const CollectedCue* earlier) {
          return earlier->track == collected.track &&
                 earlier->cue.region == collected.cue.region;
        })) {
      continue;
    }
    written.push_back(&collected);
    WriteRegionBackground(out, collected);
  }
  out.End(']');
}

bool HasRegionFlow(const player::TextCue& cue) {
  return cue.region_mode != player::CueRegionMode::kPlaced &&
         cue.has_region_box && !cue.region.empty() && !IsAss(cue) &&
         std::isfinite(cue.region_x_percent) &&
         std::isfinite(cue.region_y_percent) &&
         std::isfinite(cue.region_width_percent) &&
         std::isfinite(cue.region_height_percent);
}

void WriteRegionFlow(ui::JsonWriter& out, const CollectedCue& collected) {
  const player::TextCue& cue = collected.cue;
  const double x = Clamped(cue.region_x_percent, 0.0);
  const double y = Clamped(cue.region_y_percent, 0.0);
  out.Begin('{');
  out.Key("track");
  out.Int(static_cast<std::int64_t>(collected.track));
  out.Key("region");
  out.String(cue.region);
  out.Key("x");
  out.Double(x);
  out.Key("y");
  out.Double(y);
  out.Key("width");
  out.Double(
      std::min(Clamped(cue.region_width_percent, 0.0), kFullPercent - x));
  out.Key("height");
  out.Double(
      std::min(Clamped(cue.region_height_percent, 0.0), kFullPercent - y));
  out.Key("scroll");
  out.Bool(cue.region_mode == player::CueRegionMode::kScrollUp);
  out.End('}');
}

void WriteRegionFlows(ui::JsonWriter& out,
                      const std::vector<CollectedCue>& cues) {
  std::vector<const CollectedCue*> written;
  out.Begin('[');
  for (const CollectedCue& collected : cues) {
    if (!HasRegionFlow(collected.cue) ||
        std::ranges::any_of(written, [&](const CollectedCue* earlier) {
          return earlier->track == collected.track &&
                 earlier->cue.region == collected.cue.region;
        })) {
      continue;
    }
    written.push_back(&collected);
    WriteRegionFlow(out, collected);
  }
  out.End(']');
}

struct Collected {
  std::size_t showing = 0;
  std::vector<CollectedCue> cues;
  std::vector<player::BitmapCue> bitmaps;
};

bool CarriesCaptions(const player::TextTrack& track) {
  return track.mode() == player::TextTrackMode::kShowing &&
         (track.kind() == player::TextTrackKind::kCaptions ||
          track.kind() == player::TextTrackKind::kSubtitles);
}

Collected Collect(player::Player& player, bool ass_enabled) {
  Collected collected;
  double now = 0;
  bool have_now = false;
  const player::TextTrackList& tracks = player.text_tracks();
  for (std::size_t index = 0; index < tracks.length(); ++index) {
    const std::shared_ptr<player::TextTrack> track = tracks.item(index);
    if (track == nullptr || !CarriesCaptions(*track)) {
      continue;
    }
    ++collected.showing;
    std::vector<player::TextCue> active = track->active_cues();
    for (player::TextCue& cue : active) {
      if (!ass_enabled &&
          cue.ass_placement != player::AssCuePlacement::kNotAss) {
        continue;
      }
      if (std::cmp_less(collected.cues.size(), kMaxCues)) {
        collected.cues.push_back({.track = index, .cue = std::move(cue)});
      }
    }
    std::vector<player::BitmapCue> bitmaps = track->bitmap_cues();
    if (!bitmaps.empty() && !have_now) {
      now = player.current_time();
      have_now = true;
    }
    for (player::BitmapCue& bitmap : bitmaps) {
      if (bitmap.start_time <= now && now < bitmap.end_time &&
          std::cmp_less(collected.bitmaps.size(), kMaxCues)) {
        collected.bitmaps.push_back(std::move(bitmap));
      }
    }
  }
  return collected;
}

penumbra::CaptionPreferences PlatformPreferences(player::Player& player) {
  const std::shared_ptr<penumbra::Port> port =
      player::internal::GetPort(player);
  if (port == nullptr) {
    return {};
  }
  const auto platform = port->GetCaptionPreferences();
  return platform.ok() ? *platform : penumbra::CaptionPreferences{};
}

std::string WriteDocument(const Collected& collected,
                          const settings::Snapshot& settings,
                          const penumbra::CaptionPreferences& preferences,
                          std::uint64_t version) {
  ui::JsonWriter out(ui::JsonStyle::kCompact);
  out.Begin('{');
  out.Key("version");
  out.Int(static_cast<std::int64_t>(version));
  out.Key("showing");
  out.Int(static_cast<std::int64_t>(collected.showing));
  out.Key("safe_area");
  out.Begin('{');
  out.Key("inset_percent");
  out.Double((kFullPercent - static_cast<double>(settings.Get(
                                 settings::kTextLayoutSafeAreaPercent))) /
             2.0);
  out.End('}');
  out.Key("avoid_controls");
  out.Bool(settings.Get(settings::kTextLayoutAvoidControls));
  out.Key("preferences");
  WritePreferences(out, preferences);
  out.Key("cues");
  out.Begin('[');
  for (const CollectedCue& cue : collected.cues) {
    WriteCue(out, cue);
  }
  out.End(']');
  out.Key("region_backgrounds");
  WriteRegionBackgrounds(out, collected.cues);
  out.Key("region_flows");
  WriteRegionFlows(out, collected.cues);
  out.Key("bitmap_cues");
  out.Begin('[');
  for (const player::BitmapCue& bitmap : collected.bitmaps) {
    out.Begin('{');
    out.Key("id");
    out.String(std::to_string(bitmap.id));
    out.Key("start_us");
    out.Int(Micros(bitmap.start_time));
    out.Key("end_us");
    out.Int(Micros(bitmap.end_time));
    out.Key("width");
    out.Int(bitmap.width);
    out.Key("height");
    out.Int(bitmap.height);
    out.End('}');
  }
  out.End(']');
  out.End('}');
  return out.Take();
}

}

CaptionFrameProjector::CaptionFrameProjector(player::Player& player)
    : player_(&player) {}

CaptionFrameInfo CaptionFrameProjector::Take() {
  const settings::Snapshot settings =
      player::internal::SettingsAccess::Snapshot(player_->settings());
  const Collected collected =
      Collect(*player_, settings.Get(settings::kTextAssEnabled));
  const penumbra::CaptionPreferences preferences =
      text::ResolveCaptionPreferences(settings, PlatformPreferences(*player_));
  std::string fingerprint = WriteDocument(collected, settings, preferences, 0);
  const bool changed = version_ == 0 || fingerprint != fingerprint_;
  if (changed) {
    ++version_;
    fingerprint_ = std::move(fingerprint);
    json_ = WriteDocument(collected, settings, preferences, version_);
    cue_count_ = collected.cues.size();
    showing_ = collected.showing;
  }
  return {.version = version_,
          .changed = changed,
          .showing = showing_,
          .cue_count = cue_count_};
}

}
