#include <cstddef>
#include <iostream>
#include <span>
#include <string_view>
#include <vector>

#include "frame_stamp_tool.h"

int main(int argc, char** argv) {
  std::vector<std::string_view> arguments;
  const std::span<char* const> all(argv, static_cast<size_t>(argc));
  if (!all.empty()) {
    for (const char* argument : all.subspan(1)) {
      arguments.emplace_back(argument);
    }
  }
  std::ios::sync_with_stdio(false);
  return penumbra::RunFrameStampTool(arguments, std::cin, std::cout, std::cerr);
}
