#ifndef PENUMBRA_DESKTOP_VIDEO_METAL_PRESENTER_H_
#define PENUMBRA_DESKTOP_VIDEO_METAL_PRESENTER_H_

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/desktop/video/overlay_frame.h"
#include "penumbra/desktop/video/presentation_timing.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/rational.h"

namespace penumbra::desktop {

struct MetalResourceCounters {
  std::atomic<int64_t> textures{0};
  std::atomic<int64_t> buffers{0};
  std::atomic<int64_t> libraries{0};
  std::atomic<int64_t> pipelines{0};
  std::atomic<int64_t> samplers{0};
  std::atomic<int64_t> command_buffers{0};

  [[nodiscard]] int64_t Live() const {
    return textures.load() + buffers.load() + libraries.load() +
           pipelines.load() + samplers.load();
  }
};

struct MetalBoundPlane {
  const void* io_surface = nullptr;
  uint32_t io_surface_plane = 0;
  int32_t width = 0;
  int32_t height = 0;
};

struct MetalPresenterOptions {
  PixelSize offscreen_logical_size{.width = 640, .height = 360};
  float offscreen_pixel_density = 1.0F;
  ScalingFilter scaling_filter = ScalingFilter::kLinear;
  DisplayRateMatch display_rate_match = DisplayRateMatch::kSeamless;
};

class MetalPresenter final : public Presenter {
 public:
  static absl::StatusOr<std::unique_ptr<MetalPresenter>> Create(
      const MetalPresenterOptions& options);

  ~MetalPresenter() override;
  MetalPresenter(const MetalPresenter&) = delete;
  MetalPresenter& operator=(const MetalPresenter&) = delete;

  absl::Status Present(const PresentRequest& request) override;
  absl::Status SetScalingFilter(ScalingFilter filter) override;
  void SetObserver(std::shared_ptr<PresenterObserver> observer) override;
  void SetContentFrameRate(Rational frame_rate) override;
  void RequestRefresh(RefreshDemand demand) override;
  void SetOverlaySource(std::shared_ptr<OverlaySource> source) override;
  [[nodiscard]] RefreshRate CurrentRefreshRate() const override;
  [[nodiscard]] PresenterStats Stats() const override;
  [[nodiscard]] PresenterCapabilities Capabilities() const override;

  absl::Status ResizeOffscreen(PixelSize logical_size, float pixel_density);
  absl::StatusOr<RgbaImage> ReadbackTarget();
  absl::StatusOr<std::shared_ptr<const GpuSurfaceHandle>> CreateTestSurface(
      const DecodedVideoFrame& frame);

  [[nodiscard]] std::shared_ptr<MetalResourceCounters> Counters() const;
  [[nodiscard]] PixelSize TargetPixels() const;
  [[nodiscard]] float PixelDensity() const;
  [[nodiscard]] PixelRect VideoRect() const;
  [[nodiscard]] std::string DeviceName() const;
  [[nodiscard]] std::vector<MetalBoundPlane> BoundPlanes() const;
  void WaitIdle();

 private:
  class Impl;

  explicit MetalPresenter(std::unique_ptr<Impl> impl);

  std::unique_ptr<Impl> impl_;
};

}

#endif
