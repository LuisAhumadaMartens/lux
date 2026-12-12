#include "umbra/player/ass_parser.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "absl/strings/charconv.h"
#include "umbra/player/text_track.h"

namespace umbra::player {
namespace {

constexpr std::size_t kHardScriptLimit = 16ULL * 1024ULL * 1024ULL;
constexpr std::size_t kHardEventLimit = 100000;
constexpr std::size_t kHardEventTextLimit = 1024ULL * 1024ULL;

constexpr int kBoldWeight = 600;

struct Margins {
  int left = 0;
  int right = 0;
  int vertical = 0;
};

struct Style {
  std::string font;
  double size = 36.0;
  uint32_t color = 0xFFFFFFFF;
  bool has_color = true;
  bool bold = false;
  bool italic = false;
  bool underline = false;
  int alignment = 2;
  Margins margins;
};

std::string_view Trim(std::string_view value) {
  while (!value.empty() && (value.front() == ' ' || value.front() == '\t' ||
                            value.front() == '\r')) {
    value.remove_prefix(1);
  }
  while (!value.empty() && (value.back() == ' ' || value.back() == '\t' ||
                            value.back() == '\r')) {
    value.remove_suffix(1);
  }
  return value;
}

std::string Lower(std::string_view value) {
  std::string result(value);
  for (char& character : result) {
    if (character >= 'A' && character <= 'Z') {
      character = static_cast<char>(character - 'A' + 'a');
    }
  }
  return result;
}

std::vector<std::string_view> Split(std::string_view value, char delimiter) {
  std::vector<std::string_view> fields;
  std::size_t begin = 0;
  while (begin <= value.size()) {
    const std::size_t end = value.find(delimiter, begin);
    fields.push_back(value.substr(begin, end == std::string_view::npos
                                             ? value.size() - begin
                                             : end - begin));
    if (end == std::string_view::npos) {
      break;
    }
    begin = end + 1;
  }
  return fields;
}

bool Number(std::string_view value, double* output) {
  value = Trim(value);
  if (value.empty()) {
    return false;
  }
  double parsed = 0.0;
  const char* const value_begin = std::to_address(value.begin());
  const char* const value_end = std::to_address(value.end());
  const absl::from_chars_result conversion =
      absl::from_chars(value_begin, value_end, parsed);
  if (conversion.ec != std::errc() || conversion.ptr != value_end ||
      !std::isfinite(parsed)) {
    return false;
  }
  *output = parsed;
  return true;
}

bool Timestamp(std::string_view value, double* output) {
  const std::vector<std::string_view> parts = Split(value, ':');
  if (parts.size() != 3) {
    return false;
  }
  double hours = 0.0;
  double minutes = 0.0;
  double seconds = 0.0;
  if (!Number(parts[0], &hours) || !Number(parts[1], &minutes) ||
      !Number(parts[2], &seconds) || hours < 0.0 || minutes < 0.0 ||
      minutes >= 60.0 || seconds < 0.0 || seconds >= 60.0) {
    return false;
  }
  *output = (hours * 3600.0) + (minutes * 60.0) + seconds;
  return std::isfinite(*output);
}

bool Integer(std::string_view value, int* output) {
  value = Trim(value);
  if (value.empty()) {
    return false;
  }
  int parsed = 0;
  const char* const value_begin = std::to_address(value.begin());
  const char* const value_end = std::to_address(value.end());
  const auto conversion = std::from_chars(value_begin, value_end, parsed);
  if (conversion.ec != std::errc() || conversion.ptr != value_end) {
    return false;
  }
  *output = parsed;
  return true;
}

bool AssColor(std::string_view value, uint32_t* output) {
  value = Trim(value);
  if (value.starts_with("&H") || value.starts_with("&h")) {
    value.remove_prefix(2);
  }
  if (!value.empty() && (value.back() == '&')) {
    value.remove_suffix(1);
  }
  if (value.size() != 6 && value.size() != 8) {
    return false;
  }
  uint32_t parsed = 0;
  const char* const value_begin = std::to_address(value.begin());
  const char* const value_end = std::to_address(value.end());
  const auto conversion = std::from_chars(value_begin, value_end, parsed, 16);
  if (conversion.ec != std::errc() || conversion.ptr != value_end) {
    return false;
  }
  if (value.size() <= 6) {
    parsed |= 0xFF000000;
  }
  const uint32_t alpha = (parsed >> 24) & 0xFF;
  const uint32_t blue = (parsed >> 16) & 0xFF;
  const uint32_t green = (parsed >> 8) & 0xFF;
  const uint32_t red = parsed & 0xFF;
  *output = ((0xFF - alpha) << 24) | (red << 16) | (green << 8) | blue;
  return true;
}

std::vector<std::string> Names(std::string_view format) {
  std::vector<std::string> result;
  for (const std::string_view field : Split(format, ',')) {
    result.push_back(Lower(Trim(field)));
  }
  return result;
}

std::map<std::string, std::string> Fields(
    const std::vector<std::string>& names,
    const std::vector<std::string_view>& values) {
  std::map<std::string, std::string> result;
  const std::size_t count = std::min(names.size(), values.size());
  for (std::size_t index = 0; index < count; ++index) {
    result[names[index]] = std::string(Trim(values[index]));
  }
  return result;
}

std::vector<std::string_view> SplitEventFields(std::string_view value,
                                               std::size_t field_count) {
  std::vector<std::string_view> fields;
  if (field_count == 0) {
    return fields;
  }
  std::size_t begin = 0;
  for (std::size_t index = 0; index + 1 < field_count; ++index) {
    const std::size_t end = value.find(',', begin);
    if (end == std::string_view::npos) {
      return {};
    }
    fields.push_back(value.substr(begin, end - begin));
    begin = end + 1;
  }
  fields.push_back(value.substr(begin));
  return fields;
}

int NumpadAlignment(int legacy) {
  if (legacy >= 1 && legacy <= 3) {
    return legacy;
  }
  if (legacy >= 5 && legacy <= 7) {
    return legacy + 2;
  }
  if (legacy >= 9 && legacy <= 11) {
    return legacy - 5;
  }
  return 0;
}

void ApplyMargin(std::string_view value, int* margin) {
  int parsed = 0;
  if (Integer(value, &parsed)) {
    *margin = std::max(parsed, 0);
  }
}

bool StyleFlag(std::string_view value) {
  int parsed = 0;
  return Integer(value, &parsed) && parsed != 0;
}

bool ApplyStyleMargin(std::string_view name, std::string_view value,
                      Margins* margins) {
  if (name == "marginl") {
    ApplyMargin(value, &margins->left);
  } else if (name == "marginr") {
    ApplyMargin(value, &margins->right);
  } else if (name == "marginv") {
    ApplyMargin(value, &margins->vertical);
  } else {
    return false;
  }
  return true;
}

void ApplyStyle(const std::map<std::string, std::string>& fields,
                bool legacy_alignment, Style* style) {
  for (const auto& [name, value] : fields) {
    if (ApplyStyleMargin(name, value, &style->margins)) {
      continue;
    }
    if (name == "fontname") {
      style->font = value;
    } else if (name == "fontsize") {
      Number(value, &style->size);
    } else if (name == "primarycolour" || name == "primarycolor") {
      style->has_color = AssColor(value, &style->color);
    } else if (name == "bold") {
      style->bold = StyleFlag(value);
    } else if (name == "italic") {
      style->italic = StyleFlag(value);
    } else if (name == "underline") {
      style->underline = StyleFlag(value);
    } else if (name == "alignment") {
      int parsed = 0;
      if (Integer(value, &parsed)) {
        style->alignment = legacy_alignment ? NumpadAlignment(parsed) : parsed;
      }
    }
  }
  if (style->alignment < 1 || style->alignment > 9) {
    style->alignment = 2;
  }
  if (!std::isfinite(style->size) || style->size <= 0.0) {
    style->size = 36.0;
  }
}

void AddWarning(AssResult* result, std::size_t line, std::string reason) {
  result->warnings.push_back({line, std::move(reason)});
}

void SetAlignment(int alignment, TextCue* cue) {
  const bool positioned = cue->ass_placement == AssCuePlacement::kPositioned;
  const int horizontal = (alignment - 1) % 3;
  if (horizontal == 0) {
    cue->alignment = "left";
    cue->position_alignment = "line-left";
    if (!positioned) {
      cue->position = 0.0;
    }
  } else if (horizontal == 1) {
    cue->alignment = "center";
    cue->position_alignment = "center";
    if (!positioned) {
      cue->position = 50.0;
    }
  } else {
    cue->alignment = "right";
    cue->position_alignment = "line-right";
    if (!positioned) {
      cue->position = 100.0;
    }
  }
  const int vertical = (alignment - 1) / 3;
  if (vertical == 0) {
    if (!positioned) {
      cue->line = 100.0;
    }
    cue->line_alignment = "end";
  } else if (vertical == 1) {
    if (!positioned) {
      cue->line = 50.0;
    }
    cue->line_alignment = "center";
  } else {
    if (!positioned) {
      cue->line = 0.0;
    }
    cue->line_alignment = "start";
  }
  cue->snap_to_lines = false;
}

void ApplyMargins(const Margins& margins, int play_res_x, int play_res_y,
                  TextCue* cue) {
  if (play_res_x <= 0 || play_res_y <= 0) {
    return;
  }
  const double width = play_res_x;
  const double height = play_res_y;
  const double left = std::clamp(static_cast<double>(margins.left), 0.0, width);
  const double right =
      std::clamp(static_cast<double>(margins.right), 0.0, width);
  const double available = width - left - right;
  if (available > 0.0) {
    cue->size = (available * 100.0) / width;
    if (cue->alignment == "left") {
      cue->position = (left * 100.0) / width;
    } else if (cue->alignment == "right") {
      cue->position = ((width - right) * 100.0) / width;
    } else {
      cue->position = ((left + (available / 2.0)) * 100.0) / width;
    }
  }
  const double vertical =
      std::clamp(static_cast<double>(margins.vertical), 0.0, height);
  if (cue->line_alignment == "end") {
    cue->line = 100.0 - ((vertical * 100.0) / height);
  } else if (cue->line_alignment == "start") {
    cue->line = (vertical * 100.0) / height;
  }
}

bool ApplyToggle(std::string_view tag, Style* style, bool* unsupported) {
  if (tag.empty() ||
      (tag.front() != 'b' && tag.front() != 'i' && tag.front() != 'u')) {
    return false;
  }
  int enabled = 1;
  if (tag.size() > 1 && !Integer(tag.substr(1), &enabled)) {
    *unsupported = true;
    return true;
  }
  if (tag.front() == 'b') {
    style->bold = enabled == 1 || enabled >= kBoldWeight;
  } else if (tag.front() == 'i') {
    style->italic = enabled != 0;
  } else {
    style->underline = enabled != 0;
  }
  return true;
}

bool ApplyColor(std::string_view tag, Style* style, bool* unsupported) {
  if (!tag.starts_with("1c") && !tag.starts_with("c")) {
    return false;
  }
  const std::size_t offset = tag.starts_with("1c") ? 2 : 1;
  uint32_t color = 0;
  if (AssColor(tag.substr(offset), &color)) {
    style->color = color;
    style->has_color = true;
  } else {
    *unsupported = true;
  }
  return true;
}

bool ApplyAlignment(std::string_view tag, Style* style, TextCue* cue,
                    bool* unsupported) {
  const bool legacy =
      tag.size() > 1 && tag.front() == 'a' && tag[1] >= '0' && tag[1] <= '9';
  if ((!tag.starts_with("an") || tag.size() <= 2) && !legacy) {
    return false;
  }
  int alignment = 0;
  const bool valid = legacy ? Integer(tag.substr(1), &alignment)
                            : Integer(tag.substr(2), &alignment);
  if (legacy) {
    alignment = NumpadAlignment(alignment);
  }
  if (valid && alignment >= 1 && alignment <= 9) {
    style->alignment = alignment;
    SetAlignment(alignment, cue);
  } else {
    *unsupported = true;
  }
  return true;
}

bool ApplyPosition(std::string_view tag, TextCue* cue, int play_res_x,
                   int play_res_y, bool* unsupported) {
  if (!tag.starts_with("pos(") || tag.back() != ')') {
    return false;
  }
  const std::vector<std::string_view> xy =
      Split(tag.substr(4, tag.size() - 5), ',');
  double x = 0.0;
  double y = 0.0;
  if (xy.size() == 2 && Number(xy[0], &x) && Number(xy[1], &y) &&
      play_res_x > 0 && play_res_y > 0) {
    cue->position = std::clamp((x * 100.0) / play_res_x, 0.0, 100.0);
    cue->line = std::clamp((y * 100.0) / play_res_y, 0.0, 100.0);
    cue->snap_to_lines = false;
    cue->ass_placement = AssCuePlacement::kPositioned;
  } else {
    *unsupported = true;
  }
  return true;
}

bool ApplyFade(std::string_view tag, TextCue* cue, bool* unsupported) {
  if (!tag.starts_with("fad(") || tag.back() != ')') {
    return false;
  }
  const std::vector<std::string_view> values =
      Split(tag.substr(4, tag.size() - 5), ',');
  int fade_in_ms = 0;
  int fade_out_ms = 0;
  if (values.size() == 2 && Integer(values[0], &fade_in_ms) &&
      Integer(values[1], &fade_out_ms) && fade_in_ms >= 0 && fade_out_ms >= 0) {
    cue->fade_in_seconds = static_cast<double>(fade_in_ms) / 1000.0;
    cue->fade_out_seconds = static_cast<double>(fade_out_ms) / 1000.0;
  } else {
    *unsupported = true;
  }
  return true;
}

bool ApplyFont(std::string_view tag, const Style& base, Style* style,
               bool* unsupported) {
  if (tag.starts_with("fn")) {
    style->font = tag.size() > 2 ? std::string(Trim(tag.substr(2))) : base.font;
    return true;
  }
  const bool size =
      tag.starts_with("fs") &&
      (tag.size() == 2 || (tag[2] >= '0' && tag[2] <= '9') || tag[2] == '.');
  if (!size) {
    return false;
  }
  double parsed = 0.0;
  if (tag.size() == 2) {
    style->size = base.size;
  } else if (Number(tag.substr(2), &parsed) && parsed > 0.0) {
    style->size = parsed;
  } else {
    *unsupported = true;
  }
  return true;
}

void ApplyOverride(std::string_view tag, const Style& base_style, Style* style,
                   TextCue* cue, int play_res_x, int play_res_y,
                   bool* unsupported) {
  if (tag.empty()) {
    return;
  }
  if (ApplyToggle(tag, style, unsupported) ||
      ApplyColor(tag, style, unsupported) ||
      ApplyAlignment(tag, style, cue, unsupported) ||
      ApplyPosition(tag, cue, play_res_x, play_res_y, unsupported) ||
      ApplyFade(tag, cue, unsupported) ||
      ApplyFont(tag, base_style, style, unsupported)) {
    return;
  }
  if (tag == "r") {
    *style = base_style;
    SetAlignment(style->alignment, cue);
    return;
  }
  if (tag.starts_with("r")) {
    *unsupported = true;
    return;
  }
  *unsupported = true;
}

void ParseOverrideBlock(std::string_view block, const Style& base,
                        Style* current, TextCue* cue, int play_res_x,
                        int play_res_y, bool* unsupported) {
  std::size_t tag_start = 0;
  int depth = 0;
  while (tag_start < block.size()) {
    const std::size_t slash = block.find('\\', tag_start);
    if (slash == std::string_view::npos) {
      break;
    }
    std::size_t next = block.find('\\', slash + 1);
    if (next == std::string_view::npos) {
      next = block.size();
    }
    const std::string_view tag = block.substr(slash + 1, next - slash - 1);
    if (depth == 0) {
      ApplyOverride(tag, base, current, cue, play_res_x, play_res_y,
                    unsupported);
    }
    depth = std::max(0, depth + static_cast<int>(std::ranges::count(tag, '(')) -
                            static_cast<int>(std::ranges::count(tag, ')')));
    tag_start = next;
  }
}

bool AppendEscapedText(std::string_view text, std::size_t* index,
                       std::string* segment) {
  if (text[*index] != '\\' || *index + 1 >= text.size()) {
    return false;
  }
  const char escaped = text[*index + 1];
  if (escaped == 'N' || escaped == 'n') {
    segment->push_back('\n');
  } else if (escaped == 'h') {
    *segment += "\xC2\xA0";
  } else {
    return false;
  }
  *index += 2;
  return true;
}

std::vector<StyledTextRun> ParseText(std::string_view text, const Style& base,
                                     TextCue* cue, int play_res_x,
                                     int play_res_y, bool* unsupported) {
  Style current = base;
  std::vector<StyledTextRun> runs;
  std::string segment;
  auto flush = [&] {
    if (segment.empty()) {
      return;
    }
    StyledTextRun run;
    run.text = std::move(segment);
    run.bold = current.bold;
    run.italic = current.italic;
    run.underline = current.underline;
    run.font_family = current.font;
    run.font_size = current.size;
    run.foreground_argb = current.color;
    run.has_foreground_color = current.has_color;
    runs.push_back(std::move(run));
    segment.clear();
  };
  for (std::size_t index = 0; index < text.size();) {
    if (text[index] == '{') {
      const std::size_t end = text.find('}', index + 1);
      if (end == std::string_view::npos) {
        segment.append(text.substr(index));
        break;
      }
      flush();
      ParseOverrideBlock(text.substr(index + 1, end - index - 1), base,
                         &current, cue, play_res_x, play_res_y, unsupported);
      index = end + 1;
      continue;
    }
    if (AppendEscapedText(text, &index, &segment)) {
      continue;
    }
    segment.push_back(text[index++]);
  }
  flush();
  return runs;
}

std::string TimestampText(double seconds) {
  const auto centiseconds = static_cast<int64_t>(std::llround(seconds * 100.0));
  const int64_t hours = centiseconds / 360000;
  const int64_t minutes = (centiseconds / 6000) % 60;
  const int64_t rest = centiseconds % 6000;
  const int64_t whole = rest / 100;
  const int64_t fraction = rest % 100;
  auto two = [](int64_t value) {
    std::string result = std::to_string(value);
    if (result.size() < 2) {
      result.insert(result.begin(), '0');
    }
    return result;
  };
  return std::to_string(hours) + ":" + two(minutes) + ":" + two(whole) + "." +
         two(fraction);
}

struct ParseState {
  std::map<std::string, Style> styles;
  Style default_style;
  bool has_style = false;
  bool legacy_alignment = false;
  std::vector<std::string> style_format;
  std::vector<std::string> event_format;
  bool in_styles = false;
  bool in_events = false;
  std::size_t event_count = 0;
};

std::string StyleKey(std::string_view name) {
  name = Trim(name);
  if (name.starts_with('*')) {
    name.remove_prefix(1);
  }
  return Lower(name);
}

void ParseStyleLine(std::string_view line, ParseState* state) {
  const std::vector<std::string_view> values = Split(Trim(line.substr(6)), ',');
  const auto fields = Fields(state->style_format, values);
  Style style;
  ApplyStyle(fields, state->legacy_alignment, &style);
  const auto name = fields.find("name");
  if (name == fields.end() || name->second.empty()) {
    return;
  }
  const std::string key = StyleKey(name->second);
  state->styles[key] = style;
  if (!state->has_style) {
    state->default_style = style;
    state->has_style = true;
  }
  if (key == "default") {
    state->default_style = style;
  }
}

void ApplyEventMargin(const std::map<std::string, std::string>& fields,
                      const std::string& name, int* margin) {
  const auto found = fields.find(name);
  int parsed = 0;
  if (found != fields.end() && Integer(found->second, &parsed) && parsed > 0) {
    *margin = parsed;
  }
}

void ParseDialogueLine(std::string_view line, std::size_t line_number,
                       const AssOptions& options, ParseState* state,
                       AssResult* result) {
  if (state->event_count >= options.max_events) {
    AddWarning(result, line_number, "ASS event count limit exceeded");
    return;
  }
  if (line.size() > options.max_event_bytes) {
    AddWarning(result, line_number, "ASS event exceeds configured byte limit");
    return;
  }
  ++state->event_count;
  const std::vector<std::string_view> values =
      SplitEventFields(Trim(line.substr(9)), state->event_format.size());
  if (values.size() < state->event_format.size() ||
      state->event_format.empty()) {
    AddWarning(result, line_number, "invalid ASS dialogue event");
    return;
  }
  const auto fields = Fields(state->event_format, values);
  double start_time = 0.0;
  double end_time = 0.0;
  const auto start = fields.find("start");
  const auto finish = fields.find("end");
  const auto text = fields.find("text");
  if (start == fields.end() || finish == fields.end() || text == fields.end() ||
      !Timestamp(start->second, &start_time) ||
      !Timestamp(finish->second, &end_time) || end_time <= start_time) {
    AddWarning(result, line_number, "invalid ASS dialogue event");
    return;
  }
  Style style = state->default_style;
  bool unknown_style = false;
  const auto style_name = fields.find("style");
  if (style_name != fields.end() && !style_name->second.empty()) {
    const auto found = state->styles.find(StyleKey(style_name->second));
    if (found != state->styles.end()) {
      style = found->second;
    } else {
      unknown_style = true;
    }
  }
  Margins margins = style.margins;
  ApplyEventMargin(fields, "marginl", &margins.left);
  ApplyEventMargin(fields, "marginr", &margins.right);
  ApplyEventMargin(fields, "marginv", &margins.vertical);
  TextCue cue;
  cue.ass_placement = AssCuePlacement::kAligned;
  cue.id = result->cues.size() + 1;
  cue.start_time = start_time;
  cue.end_time = end_time;
  SetAlignment(style.alignment, &cue);
  bool unsupported = false;
  cue.runs = ParseText(text->second, style, &cue, result->play_res_x,
                       result->play_res_y, &unsupported);
  if (cue.ass_placement == AssCuePlacement::kAligned) {
    ApplyMargins(margins, result->play_res_x, result->play_res_y, &cue);
  }
  const double duration = cue.end_time - cue.start_time;
  cue.fade_in_seconds = std::min(cue.fade_in_seconds, duration);
  cue.fade_out_seconds = std::min(cue.fade_out_seconds, duration);
  if (unknown_style) {
    AddWarning(result, line_number,
               "unknown ASS style; using the default style");
  }
  if (unsupported) {
    AddWarning(result, line_number,
               "out-of-subset override tags degraded to styled text");
  }
  result->cues.push_back(std::move(cue));
}

void ParseScriptLine(std::string_view line, std::size_t line_number,
                     const AssOptions& options, ParseState* state,
                     AssResult* result) {
  if (!line.empty() && line.front() == '[' && line.back() == ']') {
    const std::string section = Lower(line);
    state->in_styles = section == "[v4+ styles]" || section == "[v4 styles]";
    state->legacy_alignment = section == "[v4 styles]";
    state->in_events = section == "[events]";
    return;
  }
  if (line.starts_with("PlayResX:")) {
    Integer(Trim(line.substr(9)), &result->play_res_x);
  } else if (line.starts_with("PlayResY:")) {
    Integer(Trim(line.substr(9)), &result->play_res_y);
  } else if (state->in_styles &&
             (line.starts_with("Format:") || line.starts_with("Format :"))) {
    state->style_format = Names(Trim(line.substr(line.find(':') + 1)));
  } else if (state->in_styles && line.starts_with("Style:")) {
    ParseStyleLine(line, state);
  } else if (state->in_events && line.starts_with("Format:")) {
    state->event_format = Names(Trim(line.substr(7)));
  } else if (state->in_events && line.starts_with("Dialogue:")) {
    ParseDialogueLine(line, line_number, options, state, result);
  }
}

std::vector<std::string> MatroskaEventFormat(std::string_view codec_private) {
  bool in_events = false;
  std::size_t begin = 0;
  while (begin <= codec_private.size()) {
    const std::size_t end = codec_private.find('\n', begin);
    const std::string_view line = Trim(codec_private.substr(
        begin, end == std::string_view::npos ? codec_private.size() - begin
                                             : end - begin));
    if (!line.empty() && line.front() == '[' && line.back() == ']') {
      in_events = Lower(line) == "[events]";
    } else if (in_events && line.starts_with("Format:")) {
      return Names(Trim(line.substr(7)));
    }
    if (end == std::string_view::npos) {
      break;
    }
    begin = end + 1;
  }
  return {};
}

void AddEventTimes(std::vector<std::string>* fields) {
  const auto start = std::ranges::find(*fields, "start");
  const auto end = std::ranges::find(*fields, "end");
  if (start != fields->end() && end != fields->end()) {
    return;
  }
  const auto layer = std::ranges::find(*fields, "layer");
  auto insertion = layer == fields->end() ? fields->begin() : std::next(layer);
  insertion = fields->insert(insertion, "start");
  fields->insert(std::next(insertion), "end");
}

std::map<std::string, std::string> MatroskaBlockFields(
    const std::vector<std::string>& event_fields, std::string_view event,
    uint64_t* cue_id) {
  if (std::ranges::find(event_fields, "start") == event_fields.end() &&
      std::ranges::find(event_fields, "end") == event_fields.end() &&
      std::ranges::find(event_fields, "readorder") == event_fields.end()) {
    return Fields(event_fields, SplitEventFields(event, event_fields.size()));
  }
  const std::vector<std::string_view> wire = SplitEventFields(event, 9);
  int read_order = 0;
  int layer = 0;
  if (!wire.empty() && Integer(wire[0], &read_order) && read_order >= 0 &&
      Integer(wire[1], &layer)) {
    *cue_id = static_cast<uint64_t>(read_order) + 1;
    return Fields({"readorder", "layer", "style", "name", "marginl", "marginr",
                   "marginv", "effect", "text"},
                  wire);
  }
  std::vector<std::string> fields;
  for (const std::string& name : event_fields) {
    if (name != "start" && name != "end") {
      fields.push_back(name);
    }
  }
  return Fields(fields, SplitEventFields(event, fields.size()));
}

void AppendMatroskaHeader(std::string* assembled,
                          std::string_view codec_private,
                          const std::vector<std::string>& event_fields) {
  bool in_events_section = false;
  bool format_replaced = false;
  std::size_t begin = 0;
  while (begin <= codec_private.size()) {
    const std::size_t end = codec_private.find('\n', begin);
    const std::string_view line = Trim(codec_private.substr(
        begin, end == std::string_view::npos ? codec_private.size() - begin
                                             : end - begin));
    if (!line.empty() && line.front() == '[' && line.back() == ']') {
      in_events_section = Lower(line) == "[events]";
    }
    if (in_events_section && !format_replaced && line.starts_with("Format:")) {
      *assembled += "Format: ";
      for (std::size_t index = 0; index < event_fields.size(); ++index) {
        if (index != 0) {
          assembled->push_back(',');
        }
        *assembled += event_fields[index];
      }
      format_replaced = true;
    } else {
      assembled->append(codec_private.substr(
          begin, end == std::string_view::npos ? codec_private.size() - begin
                                               : end - begin));
    }
    if (end == std::string_view::npos) {
      break;
    }
    assembled->push_back('\n');
    begin = end + 1;
  }
}

void AppendMatroskaDialogue(std::string* assembled,
                            const std::vector<std::string>& event_fields,
                            const std::map<std::string, std::string>& supplied,
                            double start_time, double end_time) {
  *assembled += "Dialogue: ";
  for (std::size_t index = 0; index < event_fields.size(); ++index) {
    if (index != 0) {
      assembled->push_back(',');
    }
    const std::string& name = event_fields[index];
    if (name == "start") {
      *assembled += TimestampText(start_time);
    } else if (name == "end") {
      *assembled += TimestampText(end_time);
    } else {
      const auto field = supplied.find(name);
      if (field != supplied.end()) {
        *assembled += field->second;
      }
    }
  }
  assembled->push_back('\n');
}

std::string AssembleMatroskaEvent(
    std::string_view codec_private,
    const std::vector<std::string>& event_fields,
    const std::map<std::string, std::string>& supplied, double start_time,
    double end_time) {
  std::string assembled;
  AppendMatroskaHeader(&assembled, codec_private, event_fields);
  if (!assembled.empty() && assembled.back() != '\n') {
    assembled.push_back('\n');
  }
  AppendMatroskaDialogue(&assembled, event_fields, supplied, start_time,
                         end_time);
  return assembled;
}

}

AssResult AssParser::Parse(std::string_view script, AssOptions options) {
  AssResult result;
  options.max_script_bytes =
      std::min(options.max_script_bytes, kHardScriptLimit);
  options.max_events = std::min(options.max_events, kHardEventLimit);
  options.max_event_bytes =
      std::min(options.max_event_bytes, kHardEventTextLimit);
  if (script.size() > options.max_script_bytes) {
    AddWarning(&result, 0, "ASS script exceeds configured byte limit");
    return result;
  }
  ParseState state;
  std::size_t line_number = 0;
  std::size_t begin = 0;
  while (begin <= script.size()) {
    ++line_number;
    const std::size_t end = script.find('\n', begin);
    const std::string_view line = Trim(script.substr(
        begin,
        end == std::string_view::npos ? script.size() - begin : end - begin));
    ParseScriptLine(line, line_number, options, &state, &result);
    if (end == std::string_view::npos) {
      break;
    }
    begin = end + 1;
  }
  if (result.play_res_x <= 0 || result.play_res_y <= 0) {
    result.play_res_x = 384;
    result.play_res_y = 288;
    AddWarning(&result, 0, "invalid PlayRes; using default layout resolution");
  }
  for (TextCue& cue : result.cues) {
    cue.ass_script_height = static_cast<double>(result.play_res_y);
  }
  return result;
}

AssResult AssParser::ParseMatroskaEvent(std::string_view codec_private,
                                        std::string_view event,
                                        double start_time, double end_time,
                                        AssOptions options) {
  if (codec_private.size() > options.max_script_bytes ||
      !std::isfinite(start_time) || !std::isfinite(end_time) ||
      start_time < 0.0 || end_time <= start_time) {
    AssResult result;
    AddWarning(&result, 0, "invalid Matroska ASS event or script header");
    return result;
  }
  const double maximum_timestamp =
      (static_cast<double>(std::numeric_limits<int64_t>::max()) / 100.0) - 1.0;
  if (end_time > maximum_timestamp) {
    AssResult result;
    AddWarning(&result, 0, "Matroska ASS event time is out of range");
    return result;
  }
  std::vector<std::string> event_fields = MatroskaEventFormat(codec_private);
  if (event_fields.empty()) {
    AssResult result = Parse(codec_private, options);
    AddWarning(&result, 0, "Matroska ASS header has no event format");
    return result;
  }
  uint64_t cue_id = 1;
  const auto supplied = MatroskaBlockFields(event_fields, event, &cue_id);
  if (supplied.empty()) {
    AssResult result = Parse(codec_private, options);
    AddWarning(&result, 0, "Matroska ASS event has too few fields");
    return result;
  }
  AddEventTimes(&event_fields);
  const std::string assembled = AssembleMatroskaEvent(
      codec_private, event_fields, supplied, start_time, end_time);
  AssResult result = Parse(assembled, options);
  if (result.cues.size() == 1) {
    result.cues.front().id = cue_id;
  }
  return result;
}

}
