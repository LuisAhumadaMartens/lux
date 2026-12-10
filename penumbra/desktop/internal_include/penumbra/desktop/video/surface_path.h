#ifndef PENUMBRA_DESKTOP_VIDEO_SURFACE_PATH_H_
#define PENUMBRA_DESKTOP_VIDEO_SURFACE_PATH_H_

#include <cstdint>
#include <mutex>
#include <string_view>

#include "absl/status/statusor.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/presenter_selection.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/decoder_types.h"

namespace penumbra::desktop {

enum class SurfacePath : uint8_t {
  kCpu,
  kImported,
  kMapped,
  kUnsupported,
};

constexpr std::string_view SurfacePathName(SurfacePath path) {
  switch (path) {
    case SurfacePath::kCpu:
      return "cpu";
    case SurfacePath::kImported:
      return "imported";
    case SurfacePath::kMapped:
      return "mapped";
    case SurfacePath::kUnsupported:
      return "unsupported";
  }
  return "unknown";
}

[[nodiscard]] SurfacePath ResolveSurfacePath(
    const PresenterCapabilities& capabilities, SurfaceKind kind,
    SurfaceLayout layout, bool mappable);

[[nodiscard]] PresenterCapabilities SdlGpuSurfaceCapabilities();

[[nodiscard]] PresenterCapabilities MetalSurfaceCapabilities();

[[nodiscard]] PresenterCapabilities SurfaceCapabilitiesFor(
    PresenterBackend backend);

[[nodiscard]] SurfacePath CoreVideoPathFor(
    const PresenterCapabilities& capabilities);

[[nodiscard]] bool AllowsHardwareCandidate(HardwarePreference preference,
                                           SurfacePath path);

struct PresentableFrame {
  DecodedVideoFrame frame;
  SurfacePath path = SurfacePath::kCpu;
};

[[nodiscard]] absl::StatusOr<PresentableFrame> PrepareFrameForPresenter(
    const DecodedVideoFrame& frame, const PresenterCapabilities& capabilities);

struct SurfacePathCounters {
  uint64_t cpu_frames = 0;
  uint64_t imported_frames = 0;
  uint64_t mapped_frames = 0;
  uint64_t refused_frames = 0;
};

class SurfacePathTally {
 public:
  void Record(SurfacePath path);
  void RecordRefused();
  [[nodiscard]] SurfacePathCounters Snapshot() const;

 private:
  mutable std::mutex mutex_;
  SurfacePathCounters counters_;
};

}

#endif
