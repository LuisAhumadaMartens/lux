#include "umbra/text/ttml_parser.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/charconv.h"
#include "umbra/base/error_catalogue.h"
#include "umbra/base/status.h"
#include "umbra/base/url_redactor.h"
#include "umbra/base/xml_character_reference.h"
#include "umbra/player/text_track.h"

namespace umbra::text {
namespace {

struct Node {
  std::string name;
  std::map<std::string, std::string, std::less<>> attributes;
  std::vector<std::string> text_segments{1};
  std::vector<Node> children;
};

std::string_view LocalName(std::string_view name) {
  const std::size_t colon = name.rfind(':');
  return colon == std::string_view::npos ? name : name.substr(colon + 1);
}

absl::Status Invalid(std::string reason) {
  return base::MakeError(base::ErrorCode::kMediaCorrupt, base::UrlRedactor{},
                         {{"reason", std::move(reason)}});
}

class XmlReader {
 public:
  XmlReader(std::string_view input, std::size_t max_depth,
            std::size_t max_nodes)
      : input_(input), max_depth_(max_depth), max_nodes_(max_nodes) {}

  absl::StatusOr<Node> Parse() {
    SkipSpace();
    if (StartsWith("<?xml")) {
      absl::Status status = SkipProcessingInstruction();
      if (!status.ok()) {
        return status;
      }
    }
    Node root;
    std::vector<Node*> stack;
    while (position_ < input_.size()) {
      absl::Status status;
      if (StartsWith("<!--")) {
        status = SkipComment();
      } else if (StartsWith("<!")) {
        return Invalid("DTD and declarations are disabled");
      } else if (StartsWith("<?")) {
        status = SkipProcessingInstruction();
      } else if (StartsWith("</")) {
        status = CloseElement(stack);
      } else if (StartsWith("<")) {
        status = OpenElement(root, stack);
      } else {
        status = ReadText(stack);
      }
      if (!status.ok()) {
        return status;
      }
    }
    if (!stack.empty() || root.name.empty()) {
      return Invalid("incomplete XML document");
    }
    return root;
  }

 private:
  absl::Status SkipComment() {
    const std::size_t end = input_.find("-->", position_ + 4);
    if (end == std::string_view::npos) {
      return Invalid("unterminated XML comment");
    }
    position_ = end + 3;
    return absl::OkStatus();
  }

  absl::Status SkipProcessingInstruction() {
    const std::size_t end = input_.find("?>", position_ + 2);
    if (end == std::string_view::npos) {
      return Invalid("unterminated processing instruction");
    }
    position_ = end + 2;
    return absl::OkStatus();
  }

  absl::Status CloseElement(std::vector<Node*>& stack) {
    position_ += 2;
    auto name = ReadName();
    if (!name.ok()) {
      return name.status();
    }
    SkipSpace();
    if (!Consume(">") || stack.empty() || stack.back()->name != *name) {
      return Invalid("mismatched XML closing tag");
    }
    stack.pop_back();
    return absl::OkStatus();
  }

  absl::Status OpenElement(Node& root, std::vector<Node*>& stack) {
    if (stack.size() >= max_depth_) {
      return Invalid("XML nesting depth limit exceeded");
    }
    if (++node_count_ > max_nodes_) {
      return Invalid("XML node limit exceeded");
    }
    position_++;
    auto name = ReadName();
    if (!name.ok()) {
      return name.status();
    }
    Node node;
    node.name = std::move(*name);
    bool self_closing = false;
    while (true) {
      SkipSpace();
      if (Consume("/>")) {
        self_closing = true;
        break;
      }
      if (Consume(">")) {
        break;
      }
      const absl::Status status = ReadAttribute(node);
      if (!status.ok()) {
        return status;
      }
    }
    if (stack.empty()) {
      if (!root.name.empty()) {
        return Invalid("multiple XML root elements");
      }
      root = std::move(node);
      if (!self_closing) {
        stack.push_back(&root);
      }
    } else {
      stack.back()->children.push_back(std::move(node));
      stack.back()->text_segments.emplace_back();
      if (!self_closing) {
        stack.push_back(&stack.back()->children.back());
      }
    }
    return absl::OkStatus();
  }

  absl::Status ReadAttribute(Node& node) {
    auto key = ReadName();
    if (!key.ok()) {
      return key.status();
    }
    SkipSpace();
    if (!Consume("=")) {
      return Invalid("XML attribute has no value");
    }
    SkipSpace();
    auto value = ReadQuotedValue();
    if (!value.ok()) {
      return value.status();
    }
    if (*key == "xml:space" && *value != "default" && *value != "preserve") {
      return Invalid("invalid xml:space value");
    }
    const std::string local =
        *key == "xml:space" ? *key : std::string(LocalName(*key));
    if (!node.attributes.emplace(local, std::move(*value)).second) {
      return Invalid("duplicate XML attribute");
    }
    return absl::OkStatus();
  }

  absl::Status ReadText(std::vector<Node*>& stack) {
    const std::size_t end = input_.find('<', position_);
    const std::size_t length =
        (end == std::string_view::npos ? input_.size() : end) - position_;
    auto text = Decode(input_.substr(position_, length), true);
    if (!text.ok()) {
      return text.status();
    }
    if (!stack.empty()) {
      stack.back()->text_segments.back().append(*text);
    } else if (!text->empty() && !OnlySpace(*text)) {
      return Invalid("text outside the XML root element");
    }
    position_ += length;
    return absl::OkStatus();
  }

  [[nodiscard]] bool StartsWith(std::string_view value) const {
    return input_.substr(position_).starts_with(value);
  }

  bool Consume(std::string_view value) {
    if (!StartsWith(value)) {
      return false;
    }
    position_ += value.size();
    return true;
  }

  void SkipSpace() {
    while (position_ < input_.size() &&
           (input_[position_] == ' ' || input_[position_] == '\t' ||
            input_[position_] == '\r' || input_[position_] == '\n')) {
      position_++;
    }
  }

  absl::StatusOr<std::string> ReadName() {
    const std::size_t begin = position_;
    while (position_ < input_.size()) {
      const char value = input_[position_];
      if ((value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z') ||
          (value >= '0' && value <= '9') || value == '_' || value == '-' ||
          value == ':' || value == '.') {
        position_++;
      } else {
        break;
      }
    }
    if (position_ == begin) {
      return Invalid("invalid XML name");
    }
    return std::string(input_.substr(begin, position_ - begin));
  }

  absl::StatusOr<std::string> ReadQuotedValue() {
    if (position_ >= input_.size() ||
        (input_[position_] != '\'' && input_[position_] != '"')) {
      return Invalid("XML attribute is not quoted");
    }
    const char quote = input_[position_++];
    const std::size_t end = input_.find(quote, position_);
    if (end == std::string_view::npos) {
      return Invalid("unterminated XML attribute");
    }
    auto value = Decode(input_.substr(position_, end - position_));
    position_ = end + 1;
    return value;
  }

  static bool OnlySpace(std::string_view value) {
    return std::ranges::all_of(value, [](char character) {
      return character == ' ' || character == '\t' || character == '\r' ||
             character == '\n';
    });
  }

  static absl::StatusOr<std::string> Decode(std::string_view value,
                                            bool normalize_lines = false) {
    std::string result;
    result.reserve(value.size());
    for (std::size_t index = 0; index < value.size(); index++) {
      if (value[index] != '&') {
        if (normalize_lines && value[index] == '\r') {
          result.push_back('\n');
          if (index + 1 < value.size() && value[index + 1] == '\n') {
            ++index;
          }
          continue;
        }
        result.push_back(value[index]);
        continue;
      }
      const std::size_t end = value.find(';', index + 1);
      if (end == std::string_view::npos) {
        return Invalid("unterminated XML entity reference");
      }
      const std::string_view entity = value.substr(index + 1, end - index - 1);
      if (entity == "amp") {
        result.push_back('&');
      } else if (entity == "lt") {
        result.push_back('<');
      } else if (entity == "gt") {
        result.push_back('>');
      } else if (entity == "quot") {
        result.push_back('"');
      } else if (entity == "apos") {
        result.push_back('\'');
      } else if (entity.starts_with('#')) {
        const auto code_point = base::ParseXmlCharacterReference(
            value.substr(index, end - index + 1));
        if (!code_point.has_value()) {
          return Invalid("invalid XML character reference");
        }
        base::AppendXmlCharacterUtf8(*code_point, result);
      } else {
        return Invalid("unsupported XML entity reference");
      }
      index = end;
    }
    return result;
  }

  std::string_view input_;
  std::size_t max_depth_;
  std::size_t max_nodes_;
  std::size_t node_count_ = 0;
  std::size_t position_ = 0;
};

std::optional<double> Number(std::string_view value) {
  const char* const first = std::to_address(value.begin());
  const char* const last = std::to_address(value.end());
  double result = 0.0;
  const absl::from_chars_result parsed = absl::from_chars(first, last, result);
  if (parsed.ec != std::errc() || parsed.ptr != last ||
      !std::isfinite(result)) {
    return std::nullopt;
  }
  return result;
}

bool IsXmlSpace(char value) {
  return value == ' ' || value == '\t' || value == '\r' || value == '\n';
}

std::optional<std::array<std::uint64_t, 2>> ParseFrameRateMultiplier(
    std::string_view value) {
  std::array<std::uint64_t, 2> parts{};
  std::size_t position = 0;
  for (std::uint64_t& part : parts) {
    while (position < value.size() && IsXmlSpace(value[position])) {
      position++;
    }
    const std::size_t start = position;
    while (position < value.size() && !IsXmlSpace(value[position])) {
      position++;
    }
    if (start == position) {
      return std::nullopt;
    }
    const std::string_view token = value.substr(start, position - start);
    if (!std::ranges::all_of(token, [](char character) {
          return character >= '0' && character <= '9';
        })) {
      return std::nullopt;
    }
    const char* const first = std::to_address(token.begin());
    const char* const last = std::to_address(token.end());
    const auto parsed = std::from_chars(first, last, part);
    if (parsed.ec != std::errc() || parsed.ptr != last || part == 0) {
      return std::nullopt;
    }
  }
  while (position < value.size() && IsXmlSpace(value[position])) {
    position++;
  }
  if (position != value.size()) {
    return std::nullopt;
  }
  return parts;
}

bool Digits(std::string_view value) {
  return !value.empty() && std::ranges::all_of(value, [](char character) {
    return character >= '0' && character <= '9';
  });
}

std::optional<double> ClockSeconds(std::string_view value, bool has_frames) {
  const std::size_t dot = value.find('.');
  const std::string_view seconds = value.substr(0, dot);
  if (seconds.size() != 2 || !Digits(seconds) ||
      (dot != std::string_view::npos &&
       (has_frames || !Digits(value.substr(dot + 1))))) {
    return std::nullopt;
  }
  if (seconds == "60" && dot != std::string_view::npos &&
      !std::ranges::all_of(value.substr(dot + 1),
                           [](char digit) { return digit == '0'; })) {
    return std::nullopt;
  }
  const auto parsed = Number(value);
  if (!parsed.has_value() || *parsed > 60.0) {
    return std::nullopt;
  }
  return parsed;
}

std::optional<double> ClockFrames(std::string_view value,
                                  double nominal_frame_rate,
                                  double sub_frame_rate) {
  const std::size_t dot = value.find('.');
  const std::string_view frames = value.substr(0, dot);
  if (frames.size() < 2 || !Digits(frames)) {
    return std::nullopt;
  }
  const auto parsed = Number(frames);
  if (!parsed.has_value() || *parsed >= nominal_frame_rate) {
    return std::nullopt;
  }
  if (dot == std::string_view::npos) {
    return parsed;
  }
  const std::string_view digits = value.substr(dot + 1);
  if (!Digits(digits)) {
    return std::nullopt;
  }
  const auto sub_frames = Number(digits);
  if (!sub_frames.has_value() || *sub_frames >= sub_frame_rate) {
    return std::nullopt;
  }
  return *parsed + (*sub_frames / sub_frame_rate);
}

std::optional<double> ParseClockTime(std::string_view value,
                                     double nominal_frame_rate,
                                     double frame_rate, double sub_frame_rate) {
  std::array<std::string_view, 4> parts{};
  std::size_t start = 0;
  std::size_t count = 0;
  while (count < parts.size()) {
    const std::size_t end = value.find(':', start);
    const std::size_t stop = end == std::string_view::npos ? value.size() : end;
    parts.at(count++) = value.substr(start, stop - start);
    start = stop + 1;
    if (end == std::string_view::npos) {
      break;
    }
  }
  if ((count != 3 && count != 4) || start <= value.size()) {
    return std::nullopt;
  }
  if (parts[0].size() < 2 || !Digits(parts[0]) || parts[1].size() != 2 ||
      !Digits(parts[1])) {
    return std::nullopt;
  }
  const auto hours_value = Number(parts[0]);
  const auto minutes_value = Number(parts[1]);
  const auto seconds_value = ClockSeconds(parts[2], count == 4);
  if (!hours_value.has_value() || !minutes_value.has_value() ||
      !seconds_value.has_value() || *minutes_value >= 60.0) {
    return std::nullopt;
  }
  const double clock =
      (*hours_value * 3600.0) + (*minutes_value * 60.0) + *seconds_value;
  if (count == 3) {
    return clock;
  }
  const auto frames = ClockFrames(parts[3], nominal_frame_rate, sub_frame_rate);
  return frames.has_value()
             ? std::optional<double>(clock + (*frames / frame_rate))
             : std::nullopt;
}

bool IsOffsetNumber(std::string_view value) {
  std::size_t index = 0;
  while (index < value.size() && value[index] >= '0' && value[index] <= '9') {
    ++index;
  }
  if (index == 0) {
    return false;
  }
  if (index < value.size() && value[index] == '.') {
    const std::size_t fraction_start = ++index;
    while (index < value.size() && value[index] >= '0' && value[index] <= '9') {
      ++index;
    }
    if (index == fraction_start) {
      return false;
    }
  }
  return index == value.size();
}

std::optional<double> ParseOffsetTime(std::string_view value, double frame_rate,
                                      double tick_rate) {
  if (value.ends_with("ms")) {
    const std::string_view digits = value.substr(0, value.size() - 2);
    if (!IsOffsetNumber(digits)) {
      return std::nullopt;
    }
    const auto number = Number(digits);
    return number.has_value() ? std::optional<double>(*number / 1000.0)
                              : std::nullopt;
  }
  if (value.ends_with("h") || value.ends_with("m") || value.ends_with("s") ||
      value.ends_with("f") || value.ends_with("t")) {
    const char unit = value.back();
    const std::string_view digits = value.substr(0, value.size() - 1);
    if (!IsOffsetNumber(digits)) {
      return std::nullopt;
    }
    const auto number = Number(digits);
    if (!number.has_value()) {
      return std::nullopt;
    }
    if (unit == 'h') {
      return *number * 3600.0;
    }
    if (unit == 'm') {
      return *number * 60.0;
    }
    if (unit == 'f') {
      return frame_rate > 0.0 ? std::optional<double>(*number / frame_rate)
                              : std::nullopt;
    }
    if (unit == 't') {
      return tick_rate > 0.0 ? std::optional<double>(*number / tick_rate)
                             : std::nullopt;
    }
    return number;
  }
  return std::nullopt;
}

std::optional<double> ParseTime(std::string_view value,
                                double nominal_frame_rate, double frame_rate,
                                double sub_frame_rate, double tick_rate) {
  if (value.find(':') != std::string_view::npos) {
    return ParseClockTime(value, nominal_frame_rate, frame_rate,
                          sub_frame_rate);
  }
  return ParseOffsetTime(value, frame_rate, tick_rate);
}

std::string Attribute(const Node& node, std::string_view name) {
  const auto found = node.attributes.find(name);
  return found == node.attributes.end() ? std::string() : found->second;
}

struct Length {
  double value = 0.0;
  bool pixels = false;
};

std::optional<std::array<Length, 2>> ParseLengths(std::string_view value) {
  std::array<Length, 2> result{};
  std::size_t position = 0;
  for (Length& length : result) {
    while (position < value.size() && IsXmlSpace(value[position])) {
      ++position;
    }
    const std::size_t start = position;
    while (position < value.size() && !IsXmlSpace(value[position])) {
      ++position;
    }
    std::string_view token = value.substr(start, position - start);
    const bool pixels = token.ends_with("px");
    if (!pixels && !token.ends_with('%')) {
      return std::nullopt;
    }
    token.remove_suffix(pixels ? 2 : 1);
    std::string_view digits = token;
    if (digits.starts_with('-') || digits.starts_with('+')) {
      digits.remove_prefix(1);
    }
    if (!IsOffsetNumber(digits) &&
        !(digits.starts_with('.') && Digits(digits.substr(1)))) {
      return std::nullopt;
    }
    const auto parsed = Number(token.starts_with('+') ? digits : token);
    if (!parsed.has_value()) {
      return std::nullopt;
    }
    length = {.value = *parsed, .pixels = pixels};
  }
  while (position < value.size() && IsXmlSpace(value[position])) {
    ++position;
  }
  return position == value.size() ? std::optional(result) : std::nullopt;
}

std::optional<std::array<double, 2>> ParsePixelExtent(std::string_view value) {
  const auto lengths = ParseLengths(value);
  if (!lengths.has_value() ||
      !std::ranges::all_of(*lengths, [](const Length& length) {
        return length.pixels && length.value > 0.0;
      })) {
    return std::nullopt;
  }
  return std::array{(*lengths)[0].value, (*lengths)[1].value};
}

struct Timing {
  double begin = 0.0;
  std::optional<double> end;
  double nominal_frame_rate = 30.0;
  double frame_rate = 30.0;
  double sub_frame_rate = 1.0;
  double tick_rate = 1.0;
};

absl::StatusOr<double> ParseTickRate(const Node& root, double frame_rate,
                                     double sub_frame_rate,
                                     bool has_frame_rate) {
  const std::string tick_rate_value = Attribute(root, "tickRate");
  if (!tick_rate_value.empty()) {
    const auto parsed = Number(tick_rate_value);
    if (!parsed.has_value() || *parsed <= 0.0) {
      return Invalid("invalid TTML tick rate");
    }
    return *parsed;
  }
  const double tick_rate = has_frame_rate ? frame_rate * sub_frame_rate : 1.0;
  if (!std::isfinite(tick_rate)) {
    return Invalid("invalid TTML tick rate");
  }
  return tick_rate;
}

absl::StatusOr<Timing> ParseTimingParameters(const Node& root) {
  Timing timing;
  double frame_rate = 30.0;
  const std::string frame_rate_value = Attribute(root, "frameRate");
  if (!frame_rate_value.empty()) {
    const auto parsed = Number(frame_rate_value);
    if (!parsed.has_value() || *parsed <= 0.0) {
      return Invalid("invalid TTML frame rate");
    }
    frame_rate = *parsed;
  }
  timing.nominal_frame_rate = frame_rate;
  const std::string sub_frame_rate = Attribute(root, "subFrameRate");
  if (!sub_frame_rate.empty()) {
    std::uint64_t parsed_rate = 0;
    const char* const first = std::to_address(sub_frame_rate.begin());
    const char* const last = std::to_address(sub_frame_rate.end());
    const auto parsed = std::from_chars(first, last, parsed_rate);
    if (parsed.ec != std::errc() || parsed.ptr != last || parsed_rate == 0) {
      return Invalid("invalid TTML sub-frame rate");
    }
    timing.sub_frame_rate = static_cast<double>(parsed_rate);
  }
  const std::string multiplier = Attribute(root, "frameRateMultiplier");
  if (!multiplier.empty()) {
    const auto parsed = ParseFrameRateMultiplier(multiplier);
    if (!parsed.has_value()) {
      return Invalid("invalid TTML frame rate multiplier");
    }
    frame_rate *=
        static_cast<double>((*parsed)[0]) / static_cast<double>((*parsed)[1]);
    if (!std::isfinite(frame_rate) || frame_rate <= 0.0) {
      return Invalid("invalid TTML frame rate multiplier");
    }
  }
  timing.frame_rate = frame_rate;
  const auto tick_rate = ParseTickRate(root, frame_rate, timing.sub_frame_rate,
                                       !frame_rate_value.empty());
  if (!tick_rate.ok()) {
    return tick_rate.status();
  }
  timing.tick_rate = *tick_rate;
  return timing;
}

bool ResolveTiming(const Node& node, const Timing& parent, Timing* result) {
  *result = parent;
  const std::string begin = Attribute(node, "begin");
  if (!begin.empty()) {
    const auto offset =
        ParseTime(begin, parent.nominal_frame_rate, parent.frame_rate,
                  parent.sub_frame_rate, parent.tick_rate);
    if (!offset.has_value() || !std::isfinite(*offset)) {
      return false;
    }
    result->begin = parent.begin + *offset;
    if (!std::isfinite(result->begin)) {
      return false;
    }
  }
  const std::string end = Attribute(node, "end");
  const std::string dur = Attribute(node, "dur");
  if (!end.empty()) {
    const auto offset =
        ParseTime(end, parent.nominal_frame_rate, parent.frame_rate,
                  parent.sub_frame_rate, parent.tick_rate);
    if (!offset.has_value() || !std::isfinite(*offset)) {
      return false;
    }
    result->end = parent.begin + *offset;
    if (!std::isfinite(*result->end)) {
      return false;
    }
  }
  if (!dur.empty()) {
    const auto duration =
        ParseTime(dur, parent.nominal_frame_rate, parent.frame_rate,
                  parent.sub_frame_rate, parent.tick_rate);
    if (!duration.has_value() || !std::isfinite(*duration)) {
      return false;
    }
    const double duration_end = result->begin + *duration;
    if (!std::isfinite(duration_end)) {
      return false;
    }
    if (end.empty() || !result->end.has_value() ||
        duration_end < *result->end) {
      result->end = duration_end;
    }
  }
  if (parent.end.has_value() &&
      (!result->end.has_value() || *result->end > *parent.end)) {
    result->end = parent.end;
  }
  return true;
}

bool PreserveSpace(const Node& node, bool inherited) {
  const auto space = node.attributes.find("xml:space");
  return space == node.attributes.end() ? inherited
                                        : space->second == "preserve";
}

struct TextFragment {
  player::StyledTextRun run;
  bool preserve;
  bool ruby_text;
  bool line_break;
};

struct RunStyle {
  std::optional<bool> bold;
  std::optional<bool> italic;
  std::optional<bool> underline;
  std::optional<bool> right_to_left;
  std::optional<std::string_view> origin;
  std::optional<std::string_view> writing_mode;
};

void MergeStyle(const RunStyle& source, RunStyle* target) {
  if (source.bold.has_value()) {
    target->bold = source.bold;
  }
  if (source.italic.has_value()) {
    target->italic = source.italic;
  }
  if (source.underline.has_value()) {
    target->underline = source.underline;
  }
  if (source.right_to_left.has_value()) {
    target->right_to_left = source.right_to_left;
  }
  if (source.origin.has_value()) {
    target->origin = source.origin;
  }
  if (source.writing_mode.has_value()) {
    target->writing_mode = source.writing_mode;
  }
}

void ApplyInlineStyle(const Node& node, RunStyle* style) {
  if (const auto origin = node.attributes.find("origin");
      origin != node.attributes.end()) {
    style->origin = origin->second;
  }
  if (const auto writing_mode = node.attributes.find("writingMode");
      writing_mode != node.attributes.end()) {
    style->writing_mode = writing_mode->second;
  }
  const std::string direction = Attribute(node, "direction");
  if (!direction.empty()) {
    style->right_to_left = direction == "rtl";
  }
  const std::string weight = Attribute(node, "fontWeight");
  if (weight == "bold" || weight == "normal") {
    style->bold = weight == "bold";
  }
  const std::string font_style = Attribute(node, "fontStyle");
  if (font_style == "italic" || font_style == "oblique" ||
      font_style == "normal") {
    style->italic = font_style != "normal";
  }
  const std::string decoration = Attribute(node, "textDecoration");
  std::string_view remaining = decoration;
  while (!remaining.empty()) {
    const std::size_t start = remaining.find_first_not_of(" \t\r\n");
    if (start == std::string_view::npos) {
      break;
    }
    remaining.remove_prefix(start);
    const std::size_t end = remaining.find_first_of(" \t\r\n");
    const std::string_view token = remaining.substr(0, end);
    if (token == "underline") {
      style->underline = true;
    } else if (token == "noUnderline" || token == "none") {
      style->underline = false;
    }
    if (end == std::string_view::npos) {
      break;
    }
    remaining.remove_prefix(end);
  }
}

std::vector<std::string_view> StyleReferences(const Node& node) {
  std::vector<std::string_view> references;
  const auto found = node.attributes.find("style");
  if (found == node.attributes.end()) {
    return references;
  }
  std::string_view remaining = found->second;
  while (!remaining.empty()) {
    const std::size_t start = remaining.find_first_not_of(" \t\r\n");
    if (start == std::string_view::npos) {
      break;
    }
    remaining.remove_prefix(start);
    const std::size_t end = remaining.find_first_of(" \t\r\n");
    references.push_back(remaining.substr(0, end));
    if (end == std::string_view::npos) {
      break;
    }
    remaining.remove_prefix(end);
  }
  return references;
}

class StyleResolver {
 public:
  absl::Status Initialize(const Node& root) {
    pixel_extent_ = ParsePixelExtent(Attribute(root, "extent"));
    absl::Status status = IndexDefinitions(root);
    if (!status.ok()) {
      return status;
    }
    return ResolveDefinitions();
  }

  [[nodiscard]] std::optional<std::array<double, 2>> ResolveOrigin(
      std::string_view value) const {
    const auto lengths = ParseLengths(value);
    if (!lengths.has_value()) {
      return std::nullopt;
    }
    const auto& [x, y] = *lengths;
    if (!pixel_extent_.has_value() && (x.pixels || y.pixels)) {
      return std::nullopt;
    }
    const auto [width, height] =
        pixel_extent_.value_or(std::array{100.0, 100.0});
    const auto percentage = [](const Length& length, double extent) {
      if (length.pixels) {
        return (std::clamp(length.value, 0.0, extent) / extent) * 100.0;
      }
      return std::clamp(length.value, 0.0, 100.0);
    };
    return std::array{percentage(x, width), percentage(y, height)};
  }

  absl::Status Resolve(const Node& node, RunStyle* resolved) const {
    absl::Status status = ResolveReferences(node, resolved);
    if (!status.ok()) {
      return status;
    }
    ApplyInlineStyle(node, resolved);
    return absl::OkStatus();
  }

  absl::Status ResolveRegion(const Node& node, RunStyle* resolved) const {
    absl::Status status = ResolveReferences(node, resolved);
    if (!status.ok()) {
      return status;
    }
    for (const Node& child : node.children) {
      if (LocalName(child.name) != "style") {
        continue;
      }
      status = Resolve(child, resolved);
      if (!status.ok()) {
        return status;
      }
    }
    ApplyInlineStyle(node, resolved);
    return absl::OkStatus();
  }

  absl::Status Apply(
      const Node& node, player::StyledTextRun* style,
      std::optional<bool>* right_to_left = nullptr,
      std::optional<std::string_view>* writing_mode = nullptr) const {
    const std::string_view name = LocalName(node.name);
    style->bold = style->bold || name == "b";
    style->italic = style->italic || name == "i";
    style->underline = style->underline || name == "u";
    RunStyle resolved;
    absl::Status status = Resolve(node, &resolved);
    if (!status.ok()) {
      return status;
    }
    if (resolved.bold.has_value()) {
      style->bold = *resolved.bold;
    }
    if (resolved.italic.has_value()) {
      style->italic = *resolved.italic;
    }
    if (resolved.underline.has_value()) {
      style->underline = *resolved.underline;
    }
    if (right_to_left != nullptr && resolved.right_to_left.has_value()) {
      *right_to_left = resolved.right_to_left;
    }
    if (writing_mode != nullptr && resolved.writing_mode.has_value()) {
      *writing_mode = resolved.writing_mode;
    }
    return absl::OkStatus();
  }

 private:
  absl::Status ResolveReferences(const Node& node, RunStyle* resolved) const {
    for (const std::string_view reference : StyleReferences(node)) {
      const auto found = index_.find(reference);
      if (found == index_.end()) {
        return Invalid("unknown TTML style reference");
      }
      MergeStyle(definitions_[found->second].style, resolved);
    }
    return absl::OkStatus();
  }

  struct Definition {
    const Node* node;
    std::vector<std::string_view> references;
    RunStyle style;
    int state;
  };

  absl::Status IndexDefinitions(const Node& root) {
    std::vector<std::pair<const Node*, bool>> nodes{{&root, false}};
    std::map<std::string_view, const Node*, std::less<>> ids;
    while (!nodes.empty()) {
      const auto [node, in_styling] = nodes.back();
      nodes.pop_back();
      const auto id = node->attributes.find("id");
      if (id != node->attributes.end() && !id->second.empty()) {
        if (!ids.emplace(id->second, node).second) {
          return Invalid("duplicate TTML identifier");
        }
        if (in_styling && LocalName(node->name) == "style") {
          index_.emplace(id->second, definitions_.size());
          definitions_.push_back({node, StyleReferences(*node), {}, 0});
        }
      }
      const bool child_in_styling =
          in_styling || LocalName(node->name) == "styling";
      for (const Node& child : node->children) {
        nodes.emplace_back(&child, child_in_styling);
      }
    }
    return absl::OkStatus();
  }

  absl::Status ResolveDefinitions() {
    struct Frame {
      std::size_t index;
      std::size_t next = 0;
    };
    for (std::size_t i = 0; i < definitions_.size(); ++i) {
      if (definitions_[i].state == 2) {
        continue;
      }
      definitions_[i].state = 1;
      std::vector<Frame> stack{{i}};
      while (!stack.empty()) {
        Frame& frame = stack.back();
        Definition& definition = definitions_[frame.index];
        if (frame.next == definition.references.size()) {
          ApplyInlineStyle(*definition.node, &definition.style);
          definition.state = 2;
          stack.pop_back();
          continue;
        }
        const auto found = index_.find(definition.references[frame.next]);
        if (found == index_.end()) {
          return Invalid("unknown TTML style reference");
        }
        Definition& referenced = definitions_[found->second];
        if (referenced.state == 1) {
          return Invalid("cyclic TTML style reference");
        }
        if (referenced.state == 0) {
          referenced.state = 1;
          stack.push_back({found->second});
        } else {
          MergeStyle(referenced.style, &definition.style);
          ++frame.next;
        }
      }
    }
    return absl::OkStatus();
  }

  std::map<std::string_view, std::size_t, std::less<>> index_;
  std::vector<Definition> definitions_;
  std::optional<std::array<double, 2>> pixel_extent_;
};

struct Region {
  RunStyle style;
  Timing timing;
};

using RegionMap = std::map<std::string_view, Region, std::less<>>;

absl::Status IndexRegions(const Node& root, const StyleResolver& styles,
                          const Timing& document_timing, RegionMap* regions) {
  std::vector<std::pair<const Node*, bool>> nodes{{&root, false}};
  while (!nodes.empty()) {
    const auto [node, in_layout] = nodes.back();
    nodes.pop_back();
    if (in_layout && LocalName(node->name) == "region") {
      const auto id = node->attributes.find("id");
      if (id != node->attributes.end() && !id->second.empty()) {
        Region resolved;
        absl::Status status = styles.ResolveRegion(*node, &resolved.style);
        if (!status.ok()) {
          return status;
        }
        if (!ResolveTiming(*node, document_timing, &resolved.timing)) {
          return Invalid("invalid TTML region timing expression");
        }
        regions->emplace(id->second, resolved);
      }
    }
    const bool child_in_layout = in_layout || LocalName(node->name) == "layout";
    for (const Node& child : node->children) {
      nodes.emplace_back(&child, child_in_layout);
    }
  }
  return absl::OkStatus();
}

bool IsVertical(std::string_view mode) {
  return mode == "tb" || mode == "tbrl" || mode == "tblr" || mode == "tb-rl" ||
         mode == "tb-lr";
}

absl::Status CollectText(const Node& node, std::vector<TextFragment>* fragments,
                         const StyleResolver& styles,
                         player::StyledTextRun style, bool preserve,
                         bool ruby_text) {
  preserve = PreserveSpace(node, preserve);
  for (std::size_t index = 0; index < node.text_segments.size(); ++index) {
    if (!node.text_segments[index].empty()) {
      style.text = node.text_segments[index];
      fragments->push_back({style, preserve, ruby_text, false});
    }
    if (index == node.children.size()) {
      break;
    }
    const Node& child = node.children[index];
    if (LocalName(child.name) == "br") {
      player::StyledTextRun newline = style;
      absl::Status status = styles.Apply(child, &newline);
      if (!status.ok()) {
        return status;
      }
      newline.text = "\n";
      fragments->push_back({std::move(newline), true, ruby_text, true});
      continue;
    }
    player::StyledTextRun child_style = style;
    absl::Status status = styles.Apply(child, &child_style);
    if (!status.ok()) {
      return status;
    }
    if (const auto language = child.attributes.find("lang");
        language != child.attributes.end()) {
      child_style.language = language->second;
    }
    status =
        CollectText(child, fragments, styles, std::move(child_style), preserve,
                    ruby_text || Attribute(child, "ruby") == "text");
    if (!status.ok()) {
      return status;
    }
  }
  return absl::OkStatus();
}

void AppendTextFragments(std::vector<TextFragment>* fragments,
                         player::TextCue* cue) {
  for (TextFragment& fragment : *fragments) {
    if (!fragment.run.text.empty()) {
      if (fragment.ruby_text) {
        cue->ruby_annotation += fragment.run.text;
      }
      cue->runs.push_back(std::move(fragment.run));
    }
  }
}

void NormalizeText(std::vector<TextFragment>* fragments, player::TextCue* cue) {
  std::optional<std::size_t> pending_space;
  bool previous_space = false;
  bool line_start = true;
  for (std::size_t index = 0; index < fragments->size(); ++index) {
    TextFragment& fragment = (*fragments)[index];
    const std::string input = std::move(fragment.run.text);
    fragment.run.text.clear();
    for (const char character : input) {
      if (!fragment.preserve && IsXmlSpace(character)) {
        if (!line_start && !previous_space) {
          pending_space = index;
        }
        previous_space = true;
        continue;
      }
      if (fragment.line_break || (fragment.preserve && character == '\n')) {
        pending_space.reset();
        fragment.run.text.push_back(character);
        line_start = true;
        previous_space = true;
        continue;
      }
      if (pending_space.has_value()) {
        (*fragments)[*pending_space].run.text.push_back(' ');
        pending_space.reset();
      }
      fragment.run.text.push_back(character);
      line_start = false;
      previous_space = IsXmlSpace(character);
    }
  }
  AppendTextFragments(fragments, cue);
}

void ApplyCueOrigin(const StyleResolver& styles,
                    const std::optional<std::string_view>& origin,
                    player::TextCue* cue) {
  if (!origin.has_value()) {
    return;
  }
  const auto parsed_origin = styles.ResolveOrigin(*origin);
  if (!parsed_origin.has_value()) {
    return;
  }
  const auto [x, y] = *parsed_origin;
  cue->position = cue->vertical ? y : x;
  cue->line = cue->vertical ? x : y;
  cue->position_alignment = "line-left";
  cue->line_alignment = "start";
  cue->snap_to_lines = false;
}

absl::Status EmitParagraph(const Node& node, const Timing& timing,
                           TtmlDocument* document,
                           const TtmlParserOptions& options,
                           const StyleResolver& styles, std::size_t* next_id,
                           const std::string& region,
                           const std::string& language, bool preserve,
                           player::StyledTextRun style,
                           std::optional<bool> right_to_left,
                           const std::optional<std::string_view>& writing_mode,
                           const RegionMap& regions) {
  if (timing.end.has_value() && *timing.end < timing.begin) {
    return Invalid("TTML paragraph ends before it begins");
  }
  double begin = timing.begin;
  auto end = timing.end.has_value() ? timing.end : options.implicit_end;
  RunStyle layout;
  const auto found = regions.find(region);
  if (found != regions.end()) {
    layout = found->second.style;
    const Timing& region_timing = found->second.timing;
    begin = std::max(begin, region_timing.begin);
    if (region_timing.end.has_value() &&
        (!end.has_value() || *region_timing.end < *end)) {
      end = region_timing.end;
    }
  }
  if (!end.has_value()) {
    return Invalid("TTML paragraph has no resolved end time");
  }
  if (begin >= *end && (found != regions.end() || !timing.end.has_value())) {
    return absl::OkStatus();
  }
  if (document->text_cues.size() >= options.max_cues) {
    return Invalid("TTML cue count limit exceeded");
  }
  player::TextCue cue;
  cue.id = ++*next_id;
  cue.start_time = begin + options.sample_time_offset;
  cue.end_time = *end + options.sample_time_offset;
  if (!std::isfinite(cue.start_time) || !std::isfinite(cue.end_time)) {
    return Invalid("invalid TTML timing expression");
  }
  cue.region = region;
  const bool region_writes_right_to_left =
      layout.writing_mode == "rltb" || layout.writing_mode == "rl";
  cue.right_to_left = right_to_left.value_or(
      layout.right_to_left.value_or(region_writes_right_to_left));
  if (writing_mode.has_value()) {
    layout.writing_mode = writing_mode;
  }
  RunStyle paragraph;
  absl::Status status = styles.Resolve(node, &paragraph);
  if (!status.ok()) {
    return status;
  }
  if (paragraph.origin.has_value()) {
    layout.origin = paragraph.origin;
  }
  if (layout.writing_mode.has_value()) {
    cue.vertical = IsVertical(*layout.writing_mode);
  }
  ApplyCueOrigin(styles, layout.origin, &cue);
  style.language = language;
  std::vector<TextFragment> fragments;
  status =
      CollectText(node, &fragments, styles, std::move(style), preserve, false);
  if (!status.ok()) {
    return status;
  }
  NormalizeText(&fragments, &cue);
  if (!cue.runs.empty()) {
    document->text_cues.push_back(std::move(cue));
  }
  return absl::OkStatus();
}

absl::Status Walk(const Node& node, const Timing& parent,
                  TtmlDocument* document, const TtmlParserOptions& options,
                  const StyleResolver& styles, std::size_t* next_id,
                  std::string region, std::string language, bool preserve,
                  player::StyledTextRun style,
                  std::optional<bool> right_to_left,
                  std::optional<std::string_view> writing_mode,
                  const RegionMap& regions) {
  Timing timing;
  if (!ResolveTiming(node, parent, &timing)) {
    return Invalid("invalid TTML timing expression");
  }
  if (LocalName(node.name) == "region") {
    region = Attribute(node, "id");
  } else if (const auto region_attr = node.attributes.find("region");
             region_attr != node.attributes.end()) {
    region = region_attr->second;
  }
  if (const auto language_attr = node.attributes.find("lang");
      language_attr != node.attributes.end()) {
    language = language_attr->second;
  }
  preserve = PreserveSpace(node, preserve);
  absl::Status style_status =
      styles.Apply(node, &style, &right_to_left, &writing_mode);
  if (!style_status.ok()) {
    return style_status;
  }
  if (LocalName(node.name) == "p") {
    return EmitParagraph(node, timing, document, options, styles, next_id,
                         region, language, preserve, std::move(style),
                         right_to_left, writing_mode, regions);
  }
  for (const Node& child : node.children) {
    absl::Status status =
        Walk(child, timing, document, options, styles, next_id, region,
             language, preserve, style, right_to_left, writing_mode, regions);
    if (!status.ok()) {
      return status;
    }
  }
  return absl::OkStatus();
}

}

absl::StatusOr<TtmlDocument> ParseTtml(std::string_view document,
                                       const TtmlParserOptions& options) {
  if (document.size() > options.max_document_bytes) {
    return Invalid("TTML document byte limit exceeded");
  }
  if (!std::isfinite(options.sample_time_offset) ||
      options.sample_time_offset < 0.0 || options.max_depth == 0 ||
      options.max_nodes == 0 || options.max_cues == 0) {
    return Invalid("invalid TTML parser limits");
  }
  if (options.implicit_end.has_value() &&
      (!std::isfinite(*options.implicit_end) || *options.implicit_end < 0.0)) {
    return Invalid("invalid TTML implicit end time");
  }
  XmlReader reader(document, options.max_depth, options.max_nodes);
  auto root = reader.Parse();
  if (!root.ok()) {
    return root.status();
  }
  if (LocalName(root->name) != "tt") {
    return Invalid("root element is not TTML");
  }
  const auto timing = ParseTimingParameters(*root);
  if (!timing.ok()) {
    return timing.status();
  }
  const std::string time_base = Attribute(*root, "timeBase");
  if (!time_base.empty() && time_base != "media" && time_base != "clock") {
    return Invalid("unsupported TTML time base");
  }
  TtmlDocument result;
  StyleResolver styles;
  absl::Status status = styles.Initialize(*root);
  if (!status.ok()) {
    return status;
  }
  RegionMap regions;
  status = IndexRegions(*root, styles, *timing, &regions);
  if (!status.ok()) {
    return status;
  }
  std::size_t next_id = 0;
  status = Walk(*root, *timing, &result, options, styles, &next_id, {}, {},
                false, {}, std::nullopt, std::nullopt, regions);
  if (!status.ok()) {
    return status;
  }
  return result;
}

}
