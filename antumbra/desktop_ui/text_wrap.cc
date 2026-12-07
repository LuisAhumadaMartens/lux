#include "lux/desktop_ui/text_wrap.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "lux/desktop_ui/text_shaper.h"

namespace lux::desktop_ui {
namespace {

constexpr unsigned char kContinuationMask = 0xC0;
constexpr unsigned char kContinuationTag = 0x80;

std::size_t CodePointLength(std::string_view text, std::size_t index) {
  std::size_t length = 1;
  while (index + length < text.size() &&
         (static_cast<unsigned char>(text[index + length]) &
          kContinuationMask) == kContinuationTag) {
    ++length;
  }
  return length;
}

class Measurer {
 public:
  Measurer(const TextShaper& shaper, TextDirection direction, float font_size)
      : shaper_(&shaper), direction_(direction), font_size_(font_size) {}

  [[nodiscard]] float Width(std::string_view text) const {
    return shaper_->Shape(text, direction_).advance * font_size_;
  }

 private:
  const TextShaper* shaper_;
  TextDirection direction_;
  float font_size_;
};

std::vector<std::string> BreakLongWord(const Measurer& measurer,
                                       std::string_view word, float max_width) {
  std::vector<std::string> pieces;
  std::string piece;
  std::size_t index = 0;
  while (index < word.size()) {
    const std::size_t length = CodePointLength(word, index);
    const std::string candidate =
        piece + std::string(word.substr(index, length));
    if (!piece.empty() && measurer.Width(candidate) > max_width) {
      pieces.push_back(std::move(piece));
      piece.clear();
    }
    piece.append(word.substr(index, length));
    index += length;
  }
  if (!piece.empty()) {
    pieces.push_back(std::move(piece));
  }
  return pieces;
}

}

std::vector<std::string> WrapText(const TextShaper& shaper,
                                  TextDirection direction,
                                  std::string_view text, float font_size,
                                  float max_width) {
  const Measurer measurer(shaper, direction, font_size);
  if (max_width <= 0 || measurer.Width(text) <= max_width) {
    return {std::string(text)};
  }
  std::vector<std::string> lines;
  std::string line;
  std::size_t start = 0;
  while (start <= text.size()) {
    std::size_t end = text.find(' ', start);
    if (end == std::string_view::npos) {
      end = text.size();
    }
    const std::string word(text.substr(start, end - start));
    start = end + 1;
    if (word.empty()) {
      continue;
    }
    std::string candidate = line;
    if (!candidate.empty()) {
      candidate.push_back(' ');
    }
    candidate.append(word);
    if (measurer.Width(candidate) <= max_width) {
      line = std::move(candidate);
      continue;
    }
    if (!line.empty()) {
      lines.push_back(std::move(line));
      line.clear();
    }
    if (measurer.Width(word) <= max_width) {
      line = word;
      continue;
    }
    std::vector<std::string> pieces = BreakLongWord(measurer, word, max_width);
    line = std::move(pieces.back());
    pieces.pop_back();
    for (std::string& piece : pieces) {
      lines.push_back(std::move(piece));
    }
  }
  if (!line.empty()) {
    lines.push_back(std::move(line));
  }
  if (lines.empty()) {
    lines.emplace_back(text);
  }
  return lines;
}

}
