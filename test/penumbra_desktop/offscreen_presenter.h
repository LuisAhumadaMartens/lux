#ifndef TEST_PENUMBRA_DESKTOP_OFFSCREEN_PRESENTER_H_
#define TEST_PENUMBRA_DESKTOP_OFFSCREEN_PRESENTER_H_

#include <cstdint>
#include <functional>
#include <memory>
#include <ostream>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/desktop/video/window_presenter.h"
#include "penumbra/interface/decoded_frame.h"

namespace penumbra::desktop::testing {

enum class PresenterBackend : uint8_t {
  kSdlGpu,
  kMetal,
};

std::string BackendName(PresenterBackend backend);

std::vector<PresenterBackend> AvailableBackends();

struct OffscreenOptions {
  PixelSize logical_size{.width = 640, .height = 360};
  float pixel_density = 1.0F;
  ScalingFilter scaling_filter = ScalingFilter::kLinear;
};

class OffscreenPresenter {
 public:
  virtual ~OffscreenPresenter() = default;
  virtual Presenter& Get() = 0;
  virtual WindowPresenter& Window() = 0;
  virtual absl::Status ResizeOffscreen(PixelSize logical_size,
                                       float pixel_density) = 0;
  virtual absl::StatusOr<RgbaImage> ReadbackTarget() = 0;
  virtual absl::StatusOr<std::shared_ptr<const GpuSurfaceHandle>>
  CreateTestSurface(const DecodedVideoFrame& frame) = 0;
  [[nodiscard]] virtual PixelSize TargetPixels() const = 0;
  [[nodiscard]] virtual std::function<int64_t()> LiveObjects() const = 0;
};

std::unique_ptr<OffscreenPresenter> CreateOffscreenPresenter(
    PresenterBackend backend, const OffscreenOptions& options);

inline std::ostream& operator<<(std::ostream& stream,
                                PresenterBackend backend) {
  return stream << BackendName(backend);
}

}

#endif
