#include <cstddef>
#include <cstdint>
#include <string_view>

#include "umbra/source/cmcd.h"
#include "umbra/source/cmsd.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
  const std::string_view input(reinterpret_cast<const char*>(data), size);
  const umbra::source::CmsdHints hints = umbra::source::ParseCmsdDynamic(input);
  if (hints.estimated_throughput_kbps.has_value() &&
      (*hints.estimated_throughput_kbps <= 0 ||
       *hints.estimated_throughput_kbps > umbra::source::kCmcdMaxInteger)) {
    __builtin_trap();
  }
  if (hints.max_bitrate_kbps.has_value() &&
      (*hints.max_bitrate_kbps <= 0 ||
       *hints.max_bitrate_kbps > umbra::source::kCmcdMaxInteger)) {
    __builtin_trap();
  }
  return 0;
}
