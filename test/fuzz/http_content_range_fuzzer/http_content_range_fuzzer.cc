#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <string>
#include <string_view>

#include "penumbra/desktop/http_content_range.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
  const std::string_view input(reinterpret_cast<const char*>(data), size);
  const auto result = penumbra::desktop::ParseContentRange(input);
  if (!result.has_value()) {
    return 0;
  }
  if (!result->unsatisfied &&
      (result->first > result->last ||
       result->last - result->first ==
           std::numeric_limits<std::uint64_t>::max() ||
       (result->total.has_value() && result->last >= *result->total))) {
    std::abort();
  }
  const std::string total =
      result->total.has_value() ? std::to_string(*result->total) : "*";
  const std::string range =
      result->unsatisfied
          ? "*"
          : std::to_string(result->first) + "-" + std::to_string(result->last);
  const auto reparsed =
      penumbra::desktop::ParseContentRange("bytes " + range + "/" + total);
  if (!reparsed.has_value() || reparsed->unsatisfied != result->unsatisfied ||
      reparsed->first != result->first || reparsed->last != result->last ||
      reparsed->total != result->total) {
    std::abort();
  }
  return 0;
}
