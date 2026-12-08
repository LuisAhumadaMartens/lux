#include "penumbra/reference_player/frame_stamp.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <span>
#include <utility>

#include "penumbra/interface/decoded_frame.h"

namespace penumbra {
namespace {

constexpr int32_t kCells = kFrameStampGrid * kFrameStampGrid;
constexpr int32_t kPairs = kCells / 2;
constexpr int32_t kLattice = 4;
constexpr int32_t kLatticeDenominator = 16;
constexpr int32_t kLatticeFirst = 5;

struct Cell {
  int32_t left = 0;
  int32_t top = 0;
  int32_t width = 0;
  int32_t height = 0;
};

bool ValidGeometry(int32_t width, int32_t height, int32_t stride,
                   int32_t bytes_per_sample, size_t available) {
  if (width < kFrameStampMinimumSize || height < kFrameStampMinimumSize ||
      (bytes_per_sample != 1 && bytes_per_sample != 2)) {
    return false;
  }
  const int64_t row_bytes = int64_t{width} * bytes_per_sample;
  if (stride < row_bytes) {
    return false;
  }
  const int64_t needed = (int64_t{stride} * ((height / 2) - 1)) + row_bytes;
  return needed >= 0 && std::cmp_less_equal(needed, available);
}

Cell CellAt(int32_t index, int32_t width, int32_t height) {
  const int32_t column = index % kFrameStampGrid;
  const int32_t row = index / kFrameStampGrid;
  const int32_t divisions = kFrameStampGrid * 2;
  const int32_t left = column * width / divisions;
  const int32_t top = row * height / divisions;
  return {.left = left,
          .top = top,
          .width = ((column + 1) * width / divisions) - left,
          .height = ((row + 1) * height / divisions) - top};
}

int32_t LatticeOffset(int32_t extent, int32_t step) {
  return extent * (kLatticeFirst + 2 * step) / kLatticeDenominator;
}

int32_t Sample(const FrameStampLuma& luma, int32_t x, int32_t y) {
  const size_t offset =
      (static_cast<size_t>(y) * static_cast<size_t>(luma.stride)) +
      (static_cast<size_t>(x) * static_cast<size_t>(luma.bytes_per_sample));
  if (luma.bytes_per_sample == 1) {
    return luma.bytes[offset];
  }
  const int32_t value =
      luma.bytes[offset] | (int32_t{luma.bytes[offset + 1]} << 8);
  return (value >> luma.shift) & 0xFF;
}

int32_t CellLevel(const FrameStampLuma& luma, int32_t index) {
  const Cell cell = CellAt(index, luma.width, luma.height);
  int32_t sum = 0;
  for (int32_t row = 0; row < kLattice; ++row) {
    const int32_t y = cell.top + LatticeOffset(cell.height, row);
    for (int32_t column = 0; column < kLattice; ++column) {
      sum += Sample(luma, cell.left + LatticeOffset(cell.width, column), y);
    }
  }
  return sum / (kLattice * kLattice);
}

bool CellIsLight(uint32_t word, int32_t index) {
  if (index < kPairs) {
    return ((word >> static_cast<uint32_t>(kPairs - 1 - index)) & 1U) != 0;
  }
  return ((word >> static_cast<uint32_t>(kCells - 1 - index)) & 1U) == 0;
}

}

std::optional<uint32_t> ReadFrameStamp(const FrameStampLuma& luma) noexcept {
  if (!ValidGeometry(luma.width, luma.height, luma.stride,
                     luma.bytes_per_sample, luma.bytes.size()) ||
      luma.shift < 0 || luma.shift > 8) {
    return std::nullopt;
  }
  uint32_t word = 0;
  for (int32_t pair = 0; pair < kPairs; ++pair) {
    const int32_t direct = CellLevel(luma, pair);
    const int32_t complement = CellLevel(luma, pair + kPairs);
    if (std::abs(direct - complement) < kFrameStampMinimumContrast) {
      return std::nullopt;
    }
    word = (word << 1U) | (direct > complement ? 1U : 0U);
  }
  if ((word >> 30U) != 2U) {
    return std::nullopt;
  }
  return word;
}

std::optional<uint32_t> ReadFrameStamp(
    const DecodedVideoFrame& frame) noexcept {
  const VideoPlane& plane = frame.planes.front();
  if (plane.data == nullptr || plane.stride <= 0 || frame.height <= 0) {
    return std::nullopt;
  }
  FrameStampLuma luma;
  switch (frame.format) {
    case PixelFormat::kI420:
    case PixelFormat::kNv12:
      break;
    case PixelFormat::kP010:
      luma.bytes_per_sample = 2;
      luma.shift = 8;
      break;
    case PixelFormat::kI010:
      luma.bytes_per_sample = 2;
      luma.shift = 2;
      break;
    case PixelFormat::kUnknown:
    case PixelFormat::kOpaque:
      return std::nullopt;
  }
  luma.width = frame.width;
  luma.height = frame.height;
  luma.stride = plane.stride;
  luma.bytes = std::span<const uint8_t>(
      plane.data,
      static_cast<size_t>(plane.stride) * static_cast<size_t>(frame.height));
  return ReadFrameStamp(luma);
}

bool DrawFrameStamp(uint32_t word, std::span<uint8_t> luma, int32_t width,
                    int32_t height, int32_t stride) noexcept {
  if (!ValidGeometry(width, height, stride, 1, luma.size())) {
    return false;
  }
  for (int32_t index = 0; index < kCells; ++index) {
    const Cell cell = CellAt(index, width, height);
    const uint8_t level =
        CellIsLight(word, index) ? kFrameStampLight : kFrameStampDark;
    for (int32_t y = cell.top; y < cell.top + cell.height; ++y) {
      const std::span<uint8_t> row =
          luma.subspan((static_cast<size_t>(y) * static_cast<size_t>(stride)) +
                           static_cast<size_t>(cell.left),
                       static_cast<size_t>(cell.width));
      for (uint8_t& sample : row) {
        sample = level;
      }
    }
  }
  return true;
}

}
