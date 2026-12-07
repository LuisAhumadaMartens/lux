#include "penumbra/desktop/video/core_video_surface.h"

#import <CoreFoundation/CoreFoundation.h>
#import <CoreVideo/CoreVideo.h>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/interface/decoded_frame.h"

namespace penumbra::desktop {
namespace {

constexpr size_t kBiPlanarPlaneCount = 2;
constexpr CVPixelBufferLockFlags kReadOnlyLock = kCVPixelBufferLock_ReadOnly;

CVPixelBufferRef AsPixelBuffer(void* pixel_buffer) {
  return static_cast<CVPixelBufferRef>(pixel_buffer);
}

PixelFormat PlaneFormatOf(OSType pixel_format) {
  switch (pixel_format) {
    case kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange:
    case kCVPixelFormatType_420YpCbCr8BiPlanarFullRange:
      return PixelFormat::kNv12;
    case kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange:
    case kCVPixelFormatType_420YpCbCr10BiPlanarFullRange:
      return PixelFormat::kP010;
    default:
      return PixelFormat::kUnknown;
  }
}

void UnlockAndRelease(CVPixelBufferRef buffer) {
  CVPixelBufferUnlockBaseAddress(buffer, kReadOnlyLock);
  CVPixelBufferRelease(buffer);
}

}

absl::StatusOr<std::shared_ptr<const CoreVideoSurface>> CoreVideoSurface::Create(
    void* pixel_buffer) {
  if (pixel_buffer == nullptr) {
    return absl::InvalidArgumentError("The Core Video pixel buffer is null");
  }
  CVPixelBufferRef buffer = AsPixelBuffer(pixel_buffer);
  const OSType pixel_format = CVPixelBufferGetPixelFormatType(buffer);
  const PixelFormat format = PlaneFormatOf(pixel_format);
  if (format == PixelFormat::kUnknown) {
    return absl::UnimplementedError(absl::StrCat("The Core Video pixel format ", pixel_format,
                                                 " is not bi-planar 4:2:0 in 8 or 10 bits"));
  }
  const size_t width = CVPixelBufferGetWidth(buffer);
  const size_t height = CVPixelBufferGetHeight(buffer);
  constexpr auto kLimit = static_cast<size_t>(std::numeric_limits<int32_t>::max());
  if (width == 0 || height == 0 || width > kLimit || height > kLimit ||
      CVPixelBufferGetPlaneCount(buffer) != kBiPlanarPlaneCount) {
    return absl::InvalidArgumentError("The Core Video pixel buffer has no usable planes");
  }
  const bool has_io_surface = CVPixelBufferGetIOSurface(buffer) != nullptr;
  const SurfaceLayout layout{.format = format,
                             .size = PixelSize{.width = static_cast<int32_t>(width),
                                               .height = static_cast<int32_t>(height)}};
  CVPixelBufferRetain(buffer);
  return std::shared_ptr<const CoreVideoSurface>(
      new CoreVideoSurface(buffer, layout, has_io_surface));
}

CoreVideoSurface::~CoreVideoSurface() { CVPixelBufferRelease(AsPixelBuffer(pixel_buffer_)); }

absl::StatusOr<SurfaceMapping> CoreVideoSurface::Map() const {
  CVPixelBufferRef buffer = AsPixelBuffer(pixel_buffer_);
  const CVReturn locked = CVPixelBufferLockBaseAddress(buffer, kReadOnlyLock);
  if (locked != kCVReturnSuccess) {
    return absl::ResourceExhaustedError(
        absl::StrCat("The pixel buffer could not be locked: ", locked));
  }
  CVPixelBufferRetain(buffer);
  const std::shared_ptr<const void> keep_alive(buffer, UnlockAndRelease);
  SurfaceMapping mapping;
  mapping.format = layout_.format;
  mapping.size = layout_.size;
  mapping.keep_alive = keep_alive;
  for (size_t plane = 0; plane < kBiPlanarPlaneCount; ++plane) {
    const void* base = CVPixelBufferGetBaseAddressOfPlane(buffer, plane);
    const size_t stride = CVPixelBufferGetBytesPerRowOfPlane(buffer, plane);
    if (base == nullptr || stride == 0 ||
        stride > static_cast<size_t>(std::numeric_limits<int32_t>::max())) {
      return absl::InternalError("The locked pixel buffer has no readable plane");
    }
    mapping.planes.at(plane) = VideoPlane{.data = static_cast<const uint8_t*>(base),
                                          .stride = static_cast<int32_t>(stride)};
  }
  return mapping;
}

}
