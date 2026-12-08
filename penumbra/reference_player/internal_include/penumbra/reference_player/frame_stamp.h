#ifndef PENUMBRA_REFERENCE_PLAYER_FRAME_STAMP_H_
#define PENUMBRA_REFERENCE_PLAYER_FRAME_STAMP_H_

#include <cstdint>
#include <optional>
#include <span>

#include "penumbra/interface/decoded_frame.h"

namespace penumbra {

inline constexpr int32_t kFrameStampGrid = 8;
inline constexpr int32_t kFrameStampMinimumSize = 64;
inline constexpr uint8_t kFrameStampLight = 235;
inline constexpr uint8_t kFrameStampDark = 16;
inline constexpr int32_t kFrameStampMinimumContrast = 48;

struct FrameStampLuma {
  std::span<const uint8_t> bytes;
  int32_t width = 0;
  int32_t height = 0;
  int32_t stride = 0;
  int32_t bytes_per_sample = 1;
  int32_t shift = 0;
};

[[nodiscard]] std::optional<uint32_t> ReadFrameStamp(
    const FrameStampLuma& luma) noexcept;

[[nodiscard]] std::optional<uint32_t> ReadFrameStamp(
    const DecodedVideoFrame& frame) noexcept;

[[nodiscard]] bool DrawFrameStamp(uint32_t word, std::span<uint8_t> luma,
                                  int32_t width, int32_t height,
                                  int32_t stride) noexcept;

}

#endif
