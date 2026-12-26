#ifndef PENUMBRA_DESKTOP_VIDEO_METAL_PRESENTER_H_
#define PENUMBRA_DESKTOP_VIDEO_METAL_PRESENTER_H_

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_video.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/desktop/video/ambient_fill.h"
#include "penumbra/desktop/video/ambient_filter.h"
#include "penumbra/desktop/video/overlay_frame.h"
#include "penumbra/desktop/video/present_feedback.h"
#include "penumbra/desktop/video/presentation_timing.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/desktop/video/window_presenter.h"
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
  SDL_Window* window = nullptr;
  PixelSize offscreen_logical_size{.width = 640, .height = 360};
  float offscreen_pixel_density = 1.0F;
  ScalingFilter scaling_filter = ScalingFilter::kLinear;
  DisplayRateMatch display_rate_match = DisplayRateMatch::kSeamless;
  OverlayGamut offscreen_display_gamut = OverlayGamut::kSrgb;
  AmbientFillOptions ambient = {};
};

struct ExtendedRgbaImage {
  PixelSize size;
  std::vector<float> pixels;
};

class MetalPresenter final : public WindowPresenter {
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
  void SetDisplayRateMatch(DisplayRateMatch mode) override;
  void RequestRefresh(RefreshDemand demand) override;
  [[nodiscard]] bool CanPresent() const override;
  void SetOverlaySource(std::shared_ptr<OverlaySource> source) override;
  void SetAmbientEffects(const AmbientEffects& effects) override;
  [[nodiscard]] RefreshRate CurrentRefreshRate() const override;
  [[nodiscard]] PresenterStats Stats() const override;
  [[nodiscard]] PresenterCapabilities Capabilities() const override;
  bool HandleEvent(const SDL_Event& event) override;
  void SetWindowLifetime(std::shared_ptr<void> lifetime) override;
  [[nodiscard]] PixelSize TargetPixels() const override;
  [[nodiscard]] float PixelDensity() const override;
  [[nodiscard]] PixelRect VideoRect() const override;

  absl::Status ResizeOffscreen(PixelSize logical_size, float pixel_density);
  absl::StatusOr<RgbaImage> ReadbackTarget();
  absl::StatusOr<ExtendedRgbaImage> ReadbackExtendedTarget();
  absl::StatusOr<std::shared_ptr<const GpuSurfaceHandle>> CreateTestSurface(
      const DecodedVideoFrame& frame);
  absl::StatusOr<RgbaImage> FilterImage(
      const RgbaImage& input, std::span<const AmbientFilterPass> passes);

  [[nodiscard]] std::shared_ptr<MetalResourceCounters> Counters() const;
  [[nodiscard]] std::string DeviceName() const;
  [[nodiscard]] std::vector<MetalBoundPlane> BoundPlanes() const;
  [[nodiscard]] PresentFeedbackCounters FeedbackCounters() const;
  void WaitIdle();
  [[nodiscard]] int64_t CompletedGpuTimeNs() const;
  [[nodiscard]] int64_t FailedCommandBuffers() const;

 private:
  class Impl;

  explicit MetalPresenter(std::unique_ptr<Impl> impl);

  std::unique_ptr<Impl> impl_;
};

[[nodiscard]] absl::Status CheckMetalAvailable();

[[nodiscard]] bool IsCocoaWindowVisible(SDL_Window* window);

[[nodiscard]] OverlayGamut ReadCocoaWindowGamut(SDL_Window* window);

}

#endif
