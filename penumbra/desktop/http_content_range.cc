#include "penumbra/desktop/http_content_range.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string_view>

namespace penumbra::desktop {
namespace {

bool ParseRangeNumber(std::string_view text, uint64_t& number) {
  if (text.empty()) {
    return false;
  }
  number = 0;
  for (const char c : text) {
    if (c < '0' || c > '9') {
      return false;
    }
    const auto digit = static_cast<uint64_t>(c - '0');
    if (number > (std::numeric_limits<uint64_t>::max() - digit) / 10) {
      return false;
    }
    number = (number * 10) + digit;
  }
  return true;
}

std::string_view TrimOptionalWhitespace(std::string_view value) {
  while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) {
    value.remove_prefix(1);
  }
  while (!value.empty() && (value.back() == ' ' || value.back() == '\t')) {
    value.remove_suffix(1);
  }
  return value;
}

bool IsBytesUnit(std::string_view value) {
  constexpr std::string_view kBytes = "bytes";
  return value.size() == kBytes.size() &&
         std::ranges::equal(value, kBytes, [](char left, char right) {
           const char lower = left >= 'A' && left <= 'Z'
                                  ? static_cast<char>(left - 'A' + 'a')
                                  : left;
           return lower == right;
         });
}

}

std::optional<ParsedContentRange> ParseContentRange(std::string_view value) {
  value = TrimOptionalWhitespace(value);
  const size_t unit_end = value.find_first_of(" \t");
  if (unit_end == std::string_view::npos ||
      !IsBytesUnit(value.substr(0, unit_end))) {
    return std::nullopt;
  }
  value.remove_prefix(unit_end);
  while (!value.empty() && (value.front() == ' ' || value.front() == '\t')) {
    value.remove_prefix(1);
  }
  const size_t slash = value.find('/');
  if (slash == std::string_view::npos ||
      value.find('/', slash + 1) != std::string_view::npos) {
    return std::nullopt;
  }
  const std::string_view range = value.substr(0, slash);
  const std::string_view total_text = value.substr(slash + 1);
  std::optional<uint64_t> total;
  if (total_text != "*") {
    uint64_t parsed_total = 0;
    if (!ParseRangeNumber(total_text, parsed_total)) {
      return std::nullopt;
    }
    total = parsed_total;
  }
  if (range == "*") {
    return ParsedContentRange{
        .unsatisfied = true, .first = 0, .last = 0, .total = total};
  }
  const size_t dash = range.find('-');
  uint64_t first = 0;
  uint64_t last = 0;
  if (dash == std::string_view::npos ||
      range.find('-', dash + 1) != std::string_view::npos ||
      !ParseRangeNumber(range.substr(0, dash), first) ||
      !ParseRangeNumber(range.substr(dash + 1), last) || first > last ||
      last - first == std::numeric_limits<uint64_t>::max() ||
      (total.has_value() && last >= *total)) {
    return std::nullopt;
  }
  return ParsedContentRange{
      .unsatisfied = false, .first = first, .last = last, .total = total};
}

}
