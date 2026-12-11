#include "penumbra/desktop/video/surface_path.h"

#include <algorithm>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/presenter_selection.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/decoder_types.h"

namespace penumbra::desktop {
namespace {

struct MappedStorage {
  std::shared_ptr<const void> surface;
  std::shared_ptr<const void> mapping;
};

template <typename T>
bool Contains(const std::vector<T>& values, T value) {
  return std::ranges::find(values, value) != values.end();
}

bool HasPlanes(const SurfaceMapping& mapping) {
  if (mapping.planes.front().data == nullptr ||
      mapping.planes.front().stride <= 0) {
    return false;
  }
  return std::ranges::all_of(mapping.planes, [](const VideoPlane& plane) {
    return (plane.data == nullptr) == (plane.stride == 0) && plane.stride >= 0;
  });
}

}

SurfacePath ResolveSurfacePath(const PresenterCapabilities& capabilities,
                               SurfaceKind kind, SurfaceLayout layout,
                               bool mappable) {
  if (Contains(capabilities.imported_surface_kinds, kind)) {
    return SurfacePath::kImported;
  }
  if (mappable && Contains(capabilities.cpu_formats, layout.format)) {
    return SurfacePath::kMapped;
  }
  return SurfacePath::kUnsupported;
}

PresenterCapabilities SdlGpuSurfaceCapabilities() {
  PresenterCapabilities capabilities;
  capabilities.imported_surface_kinds = {SurfaceKind::kTexturePlanes};
  capabilities.cpu_formats = {PixelFormat::kI420, PixelFormat::kNv12,
                              PixelFormat::kP010};
  return capabilities;
}

PresenterCapabilities MetalSurfaceCapabilities() {
  PresenterCapabilities capabilities;
  capabilities.imported_surface_kinds = {SurfaceKind::kTexturePlanes,
                                         SurfaceKind::kCoreVideoPixelBuffer};
  capabilities.cpu_formats = {PixelFormat::kI420, PixelFormat::kNv12,
                              PixelFormat::kP010};
  return capabilities;
}

PresenterCapabilities SurfaceCapabilitiesFor(PresenterBackend backend) {
  switch (backend) {
    case PresenterBackend::kSdlGpu:
      return SdlGpuSurfaceCapabilities();
    case PresenterBackend::kMetal:
      return MetalSurfaceCapabilities();
  }
  return SdlGpuSurfaceCapabilities();
}

void SurfacePathTally::Record(SurfacePath path) {
  const std::scoped_lock lock(mutex_);
  switch (path) {
    case SurfacePath::kCpu:
      ++counters_.cpu_frames;
      break;
    case SurfacePath::kImported:
      ++counters_.imported_frames;
      break;
    case SurfacePath::kMapped:
      ++counters_.mapped_frames;
      break;
    case SurfacePath::kUnsupported:
      ++counters_.refused_frames;
      break;
  }
}

void SurfacePathTally::RecordRefused() {
  const std::scoped_lock lock(mutex_);
  ++counters_.refused_frames;
}

SurfacePathCounters SurfacePathTally::Snapshot() const {
  const std::scoped_lock lock(mutex_);
  return counters_;
}

SurfacePath CoreVideoPathFor(const PresenterCapabilities& capabilities) {
  return ResolveSurfacePath(
      capabilities, SurfaceKind::kCoreVideoPixelBuffer,
      SurfaceLayout{.format = PixelFormat::kNv12, .size = PixelSize{}}, true);
}

bool AllowsHardwareCandidate(HardwarePreference preference, SurfacePath path) {
  switch (preference) {
    case HardwarePreference::kNever:
      return false;
    case HardwarePreference::kAuto:
      return path == SurfacePath::kImported;
    case HardwarePreference::kAlways:
      return path == SurfacePath::kImported || path == SurfacePath::kMapped;
  }
  return false;
}

absl::StatusOr<PresentableFrame> PrepareFrameForPresenter(
    const DecodedVideoFrame& frame, const PresenterCapabilities& capabilities) {
  if (frame.format != PixelFormat::kOpaque) {
    return PresentableFrame{.frame = frame, .path = SurfacePath::kCpu};
  }
  const GpuSurfaceHandle* surface = SurfaceOf(frame);
  if (surface == nullptr) {
    return absl::InvalidArgumentError("Opaque frame has no surface storage");
  }
  const SurfaceLayout layout = surface->Layout();
  const SurfacePath path = ResolveSurfacePath(capabilities, surface->Kind(),
                                              layout, surface->Mappable());
  if (path == SurfacePath::kImported) {
    return PresentableFrame{.frame = frame, .path = path};
  }
  if (path != SurfacePath::kMapped) {
    return absl::UnimplementedError(
        absl::StrCat("The ", capabilities.backend,
                     " presenter neither imports nor uploads this surface"));
  }
  absl::StatusOr<SurfaceMapping> mapping = surface->Map();
  if (!mapping.ok()) {
    return mapping.status();
  }
  if (mapping->format != layout.format || mapping->size != layout.size ||
      mapping->keep_alive == nullptr || !HasPlanes(*mapping)) {
    return absl::InternalError("The surface mapping contradicts its layout");
  }
  DecodedVideoFrame mapped = frame;
  mapped.format = mapping->format;
  mapped.width = mapping->size.width;
  mapped.height = mapping->size.height;
  mapped.planes = mapping->planes;
  mapped.storage = std::make_shared<const MappedStorage>(MappedStorage{
      .surface = frame.storage, .mapping = std::move(mapping->keep_alive)});
  return PresentableFrame{.frame = std::move(mapped), .path = path};
}

}
