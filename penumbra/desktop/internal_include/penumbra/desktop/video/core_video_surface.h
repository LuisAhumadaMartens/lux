#ifndef PENUMBRA_DESKTOP_VIDEO_CORE_VIDEO_SURFACE_H_
#define PENUMBRA_DESKTOP_VIDEO_CORE_VIDEO_SURFACE_H_

#include <memory>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/desktop/video/presenter.h"

namespace penumbra::desktop {

class CoreVideoSurface final : public GpuSurfaceHandle {
 public:
  [[nodiscard]] static absl::StatusOr<std::shared_ptr<const CoreVideoSurface>>
  Create(void* pixel_buffer);

  CoreVideoSurface(const CoreVideoSurface&) = delete;
  CoreVideoSurface& operator=(const CoreVideoSurface&) = delete;
  ~CoreVideoSurface() override;

  [[nodiscard]] SurfaceKind Kind() const override {
    return SurfaceKind::kCoreVideoPixelBuffer;
  }
  [[nodiscard]] SurfaceLayout Layout() const override { return layout_; }
  [[nodiscard]] bool Mappable() const override { return true; }
  [[nodiscard]] absl::StatusOr<SurfaceMapping> Map() const override;

  [[nodiscard]] void* PixelBuffer() const { return pixel_buffer_; }
  [[nodiscard]] bool HasIoSurface() const { return has_io_surface_; }

 private:
  CoreVideoSurface(void* pixel_buffer, SurfaceLayout layout,
                   bool has_io_surface)
      : pixel_buffer_(pixel_buffer),
        layout_(layout),
        has_io_surface_(has_io_surface) {}

  void* pixel_buffer_;
  SurfaceLayout layout_;
  bool has_io_surface_;
};

}

#endif
