#include <cstddef>
#include <cstdint>
#include <string_view>

#include "lux/cli/scenario.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
  if (size > static_cast<std::size_t>(1024) * 1024) {
    return 0;
  }
  const lux::cli::ScenarioParseResult result = lux::cli::ParseScenario(
      std::string_view(reinterpret_cast<const char*>(data), size));
  if (result.error.empty() == result.scenario.steps.empty()) {
    __builtin_trap();
  }
  return 0;
}
