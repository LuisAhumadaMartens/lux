#include "frame_stamp_tool.h"

#include <cstddef>
#include <cstdint>
#include <ios>
#include <istream>
#include <optional>
#include <ostream>
#include <span>
#include <string_view>
#include <vector>

#include "penumbra/interface/evidence.h"
#include "penumbra/reference_player/frame_stamp.h"

namespace penumbra {
namespace {

constexpr int32_t kLargestSide = 16384;

std::optional<int32_t> ParseSide(std::string_view text) {
  constexpr size_t kLongestText = 5;
  if (text.empty() || text.size() > kLongestText) {
    return std::nullopt;
  }
  int32_t value = 0;
  for (const char digit : text) {
    if (digit < '0' || digit > '9') {
      return std::nullopt;
    }
    value = (value * 10) + (digit - '0');
  }
  if (value < 1 || value > kLargestSide) {
    return std::nullopt;
  }
  return value;
}

}

int RunFrameStampTool(std::span<const std::string_view> arguments,
                      std::istream& input, std::ostream& output,
                      std::ostream& errors) {
  const auto width =
      arguments.size() == 2 ? ParseSide(arguments[0]) : std::nullopt;
  const auto height =
      arguments.size() == 2 ? ParseSide(arguments[1]) : std::nullopt;
  if (!width || !height) {
    errors << "usage: frame_stamp_tool WIDTH HEIGHT < luma.raw\n"
              "WIDTH and HEIGHT are between 1 and 16384; the input is "
              "8-bit luma frames without padding.\n";
    return kFrameStampToolUsage;
  }
  const auto frame_bytes =
      static_cast<size_t>(*width) * static_cast<size_t>(*height);
  std::vector<uint8_t> frame(frame_bytes);
  int64_t index = 0;
  int64_t unstamped = 0;
  int64_t first_unstamped = -1;
  while (true) {
    input.read(reinterpret_cast<char*>(frame.data()),
               static_cast<std::streamsize>(frame_bytes));
    const auto received = static_cast<size_t>(input.gcount());
    if (received == 0) {
      break;
    }
    if (received != frame_bytes) {
      errors << "frame " << index << " is truncated: " << received << " of "
             << frame_bytes << " bytes\n";
      return kFrameStampToolInput;
    }
    const auto word = ReadFrameStamp({.bytes = frame,
                                      .width = *width,
                                      .height = *height,
                                      .stride = *width,
                                      .bytes_per_sample = 1,
                                      .shift = 0});
    const auto stamp = word ? UnpackFrameStamp(*word) : std::nullopt;
    if (stamp) {
      output << index << ' ' << stamp->stream << ' ' << stamp->frame << '\n';
    } else {
      if (unstamped == 0) {
        first_unstamped = index;
      }
      ++unstamped;
    }
    ++index;
  }
  if (input.bad()) {
    errors << "the input could not be read\n";
    return kFrameStampToolInput;
  }
  if (unstamped != 0) {
    errors << unstamped << " of " << index
           << " frames carry no readable stamp, the first is frame "
           << first_unstamped << '\n';
    return kFrameStampToolUnstamped;
  }
  return kFrameStampToolStamped;
}

}
