#include "umbra/source/cmsd.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/strings/ascii.h"
#include "penumbra/interface/http_transport.h"
#include "umbra/source/cmcd.h"

namespace umbra::source {

namespace {

constexpr std::string_view kDynamicHeader = "cmsd-dynamic";
constexpr std::string_view kEstimatedThroughputKey = "etp";
constexpr std::string_view kMaxBitrateKey = "mb";

std::vector<std::string_view> SplitOutsideQuotes(std::string_view text,
                                                 char separator) {
  std::vector<std::string_view> parts;
  std::size_t start = 0;
  bool quoted = false;
  bool escaped = false;
  for (std::size_t index = 0; index < text.size(); ++index) {
    const char c = text[index];
    if (quoted) {
      if (escaped) {
        escaped = false;
      } else if (c == '\\') {
        escaped = true;
      } else if (c == '"') {
        quoted = false;
      }
      continue;
    }
    if (c == '"') {
      quoted = true;
    } else if (c == separator) {
      parts.push_back(text.substr(start, index - start));
      start = index + 1;
    }
  }
  parts.push_back(text.substr(start));
  return parts;
}

bool HasUnquotedEquals(std::string_view text) {
  if (!text.empty() && text.front() == '"') {
    return false;
  }
  return text.find('=') != std::string_view::npos;
}

std::optional<std::int64_t> ParsePositiveInteger(std::string_view text) {
  if (text.empty() || text.size() > 15) {
    return std::nullopt;
  }
  std::int64_t value = 0;
  for (const char c : text) {
    if (c < '0' || c > '9') {
      return std::nullopt;
    }
    value = (value * 10) + (c - '0');
  }
  if (value <= 0 || value > kCmcdMaxInteger) {
    return std::nullopt;
  }
  return value;
}

void Lower(std::optional<std::int64_t>& target,
           std::optional<std::int64_t> candidate) {
  if (candidate.has_value() && (!target.has_value() || *candidate < *target)) {
    target = candidate;
  }
}

void ApplyParameter(std::string_view parameter, CmsdHints& hints) {
  parameter = absl::StripAsciiWhitespace(parameter);
  const std::size_t equals = parameter.find('=');
  if (equals == std::string_view::npos) {
    return;
  }
  const std::string_view key = parameter.substr(0, equals);
  const std::string_view value =
      absl::StripAsciiWhitespace(parameter.substr(equals + 1));
  if (key == kEstimatedThroughputKey) {
    Lower(hints.estimated_throughput_kbps, ParsePositiveInteger(value));
  } else if (key == kMaxBitrateKey) {
    Lower(hints.max_bitrate_kbps, ParsePositiveInteger(value));
  }
}

}

CmsdHints ParseCmsdDynamic(std::string_view value) {
  CmsdHints hints;
  for (const std::string_view member : SplitOutsideQuotes(value, ',')) {
    const std::vector<std::string_view> segments =
        SplitOutsideQuotes(absl::StripAsciiWhitespace(member), ';');
    const bool bare =
        HasUnquotedEquals(absl::StripAsciiWhitespace(segments[0]));
    for (std::size_t index = bare ? 0 : 1; index < segments.size(); ++index) {
      ApplyParameter(segments[index], hints);
    }
  }
  return hints;
}

CmsdHints CmsdHintsFromHeaders(
    const std::vector<penumbra::HttpHeader>& headers) {
  std::string joined;
  for (const penumbra::HttpHeader& header : headers) {
    if (absl::AsciiStrToLower(header.name) != kDynamicHeader) {
      continue;
    }
    if (!joined.empty()) {
      joined += ',';
    }
    joined += header.value;
  }
  return ParseCmsdDynamic(joined);
}

}
