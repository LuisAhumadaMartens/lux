#ifndef TEST_PENUMBRA_REFERENCE_PLAYER_FRAME_STAMP_TOOL_H_
#define TEST_PENUMBRA_REFERENCE_PLAYER_FRAME_STAMP_TOOL_H_

#include <iosfwd>
#include <span>
#include <string_view>

namespace penumbra {

inline constexpr int kFrameStampToolStamped = 0;
inline constexpr int kFrameStampToolUnstamped = 1;
inline constexpr int kFrameStampToolUsage = 2;
inline constexpr int kFrameStampToolInput = 3;

int RunFrameStampTool(std::span<const std::string_view> arguments,
                      std::istream& input, std::ostream& output,
                      std::ostream& errors);

}

#endif
