#ifndef UMBRA_SOURCE_CMSD_H_
#define UMBRA_SOURCE_CMSD_H_

#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include "penumbra/interface/http_transport.h"

namespace umbra::source {

struct CmsdHints {
  std::optional<std::int64_t> estimated_throughput_kbps;
  std::optional<std::int64_t> max_bitrate_kbps;
};

[[nodiscard]] CmsdHints ParseCmsdDynamic(std::string_view value);
[[nodiscard]] CmsdHints CmsdHintsFromHeaders(
    const std::vector<penumbra::HttpHeader>& headers);

}

#endif
