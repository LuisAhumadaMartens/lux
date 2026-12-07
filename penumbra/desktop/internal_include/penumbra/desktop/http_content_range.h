#ifndef PENUMBRA_DESKTOP_HTTP_CONTENT_RANGE_H_
#define PENUMBRA_DESKTOP_HTTP_CONTENT_RANGE_H_

#include <cstdint>
#include <optional>
#include <string_view>

namespace penumbra::desktop {

struct ParsedContentRange {
  bool unsatisfied;
  uint64_t first;
  uint64_t last;
  std::optional<uint64_t> total;
};

[[nodiscard]] std::optional<ParsedContentRange> ParseContentRange(
    std::string_view value);

}

#endif
