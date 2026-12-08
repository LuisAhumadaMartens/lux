#ifndef TEST_PENUMBRA_DESKTOP_CORE_VIDEO_BUFFERS_H_
#define TEST_PENUMBRA_DESKTOP_CORE_VIDEO_BUFFERS_H_

#include <CoreVideo/CoreVideo.h>
#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <utility>

#include "absl/status/statusor.h"
#include "penumbra/desktop/video/core_video_surface.h"
#include "penumbra/desktop/video/plane_layout.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/interface/decoded_frame.h"
#include "test_frames.h"

namespace penumbra::desktop::testing {

constexpr int32_t kDefaultBufferWidth = 64;
constexpr int32_t kDefaultBufferHeight = 48;

struct BufferOptions {
  PixelFormat format = PixelFormat::kNv12;
  bool full_range = false;
  int32_t width = kDefaultBufferWidth;
  int32_t height = kDefaultBufferHeight;
  bool io_surface = true;
  size_t row_alignment = 0;
};

inline OSType CoreVideoFormat(PixelFormat format, bool full_range) {
  if (format == PixelFormat::kP010) {
    return full_range ? kCVPixelFormatType_420YpCbCr10BiPlanarFullRange
                      : kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange;
  }
  return full_range ? kCVPixelFormatType_420YpCbCr8BiPlanarFullRange
                    : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
}

class OwnedBuffer {
 public:
  OwnedBuffer() = default;
  explicit OwnedBuffer(CVPixelBufferRef buffer) : buffer_(buffer) {}
  OwnedBuffer(const OwnedBuffer&) = delete;
  OwnedBuffer& operator=(const OwnedBuffer&) = delete;
  OwnedBuffer(OwnedBuffer&& other) noexcept
      : buffer_(std::exchange(other.buffer_, nullptr)) {}
  OwnedBuffer& operator=(OwnedBuffer&& other) noexcept {
    if (this != &other) {
      Reset();
      buffer_ = std::exchange(other.buffer_, nullptr);
    }
    return *this;
  }
  ~OwnedBuffer() { Reset(); }

  [[nodiscard]] CVPixelBufferRef Get() const { return buffer_; }

 private:
  void Reset() {
    if (buffer_ != nullptr) {
      CVPixelBufferRelease(buffer_);
      buffer_ = nullptr;
    }
  }

  CVPixelBufferRef buffer_ = nullptr;
};

template <typename T>
class CfOwner {
 public:
  explicit CfOwner(T value) : value_(value) {}
  CfOwner(const CfOwner&) = delete;
  CfOwner& operator=(const CfOwner&) = delete;
  ~CfOwner() {
    if (value_ != nullptr) {
      CFRelease(value_);
    }
  }
  [[nodiscard]] T Get() const { return value_; }

 private:
  T value_;
};

inline CfOwner<CFNumberRef> Number(size_t value) {
  const auto number = static_cast<int64_t>(value);
  return CfOwner<CFNumberRef>(
      CFNumberCreate(nullptr, kCFNumberSInt64Type, &number));
}

inline OwnedBuffer CreateBuffer(const BufferOptions& options) {
  const CfOwner<CFMutableDictionaryRef> attributes(
      CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks,
                                &kCFTypeDictionaryValueCallBacks));
  const CfOwner<CFDictionaryRef> empty(CFDictionaryCreate(
      nullptr, nullptr, nullptr, 0, &kCFTypeDictionaryKeyCallBacks,
      &kCFTypeDictionaryValueCallBacks));
  if (options.io_surface) {
    CFDictionarySetValue(attributes.Get(), kCVPixelBufferIOSurfacePropertiesKey,
                         empty.Get());
  }
  const CfOwner<CFNumberRef> alignment = Number(options.row_alignment);
  if (options.row_alignment != 0) {
    CFDictionarySetValue(attributes.Get(),
                         kCVPixelBufferBytesPerRowAlignmentKey,
                         alignment.Get());
  }
  CVPixelBufferRef buffer = nullptr;
  const CVReturn created =
      CVPixelBufferCreate(nullptr, static_cast<size_t>(options.width),
                          static_cast<size_t>(options.height),
                          CoreVideoFormat(options.format, options.full_range),
                          attributes.Get(), &buffer);
  EXPECT_EQ(created, kCVReturnSuccess);
  return OwnedBuffer(created == kCVReturnSuccess ? buffer : nullptr);
}

inline void Fill(const OwnedBuffer& buffer, const TestFrame& frame) {
  ASSERT_EQ(CVPixelBufferLockBaseAddress(buffer.Get(), 0), kCVReturnSuccess);
  for (size_t plane = 0; plane < frame.Layout().plane_count; ++plane) {
    const PlaneSpec& spec = frame.Layout().planes.at(plane);
    const VideoPlane& source_plane = frame.Frame().planes.at(plane);
    const size_t destination_stride =
        CVPixelBufferGetBytesPerRowOfPlane(buffer.Get(), plane);
    const auto source_stride = static_cast<size_t>(source_plane.stride);
    const auto rows = static_cast<size_t>(spec.height);
    const std::span<uint8_t> destination(
        static_cast<uint8_t*>(
            CVPixelBufferGetBaseAddressOfPlane(buffer.Get(), plane)),
        destination_stride * rows);
    const std::span<const uint8_t> source(source_plane.data,
                                          source_stride * rows);
    for (size_t row = 0; row < rows; ++row) {
      std::memcpy(destination.subspan(row * destination_stride).data(),
                  source.subspan(row * source_stride).data(), spec.RowBytes());
    }
  }
  ASSERT_EQ(CVPixelBufferUnlockBaseAddress(buffer.Get(), 0), kCVReturnSuccess);
}

inline OwnedBuffer BufferFor(const TestFrame& frame,
                             const BufferOptions& options) {
  OwnedBuffer buffer = CreateBuffer(options);
  if (buffer.Get() != nullptr) {
    Fill(buffer, frame);
  }
  return buffer;
}

inline DecodedVideoFrame MakeCoreVideoFrame(const TestFrame& source,
                                            bool full_range,
                                            bool io_surface = true) {
  BufferOptions options;
  options.format = source.Frame().format;
  options.full_range = full_range;
  options.width = source.Frame().width;
  options.height = source.Frame().height;
  options.io_surface = io_surface;
  const OwnedBuffer buffer = BufferFor(source, options);
  DecodedVideoFrame frame;
  frame.format = PixelFormat::kOpaque;
  frame.width = source.Frame().width;
  frame.height = source.Frame().height;
  frame.color = source.Frame().color;
  if (buffer.Get() == nullptr) {
    return frame;
  }
  absl::StatusOr<std::shared_ptr<const CoreVideoSurface>> surface =
      CoreVideoSurface::Create(buffer.Get());
  EXPECT_TRUE(surface.ok()) << surface.status();
  if (surface.ok()) {
    frame.storage = MakeOpaqueStorage(*std::move(surface));
  }
  return frame;
}

inline TestFrame MakeUniformFrame(PixelFormat format, int32_t width,
                                  int32_t height, uint16_t luma,
                                  bool full_range = true) {
  ColorSpace color;
  color.matrix = 1;
  color.full_range = full_range;
  TestFrame frame(format, width, height, color);
  const uint16_t neutral_chroma = format == PixelFormat::kP010 ? 512 : 128;
  for (int32_t y = 0; y < height; ++y) {
    for (int32_t x = 0; x < width; ++x) {
      frame.SetLuma(x, y, luma);
    }
  }
  for (int32_t y = 0; y < frame.Layout().chroma_height; ++y) {
    for (int32_t x = 0; x < frame.Layout().chroma_width; ++x) {
      frame.SetChroma(x, y, neutral_chroma, neutral_chroma);
    }
  }
  return frame;
}

}

#endif
