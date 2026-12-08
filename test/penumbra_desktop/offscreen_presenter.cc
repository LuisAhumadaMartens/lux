#include "offscreen_presenter.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "gpu_test_environment.h"
#include "gtest/gtest.h"
#include "penumbra/desktop/video/gpu_presenter.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/sdl_session.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/desktop/video/window_presenter.h"
#include "penumbra/interface/decoded_frame.h"

#ifdef __APPLE__
#include "penumbra/desktop/video/metal_presenter.h"
#endif

namespace penumbra::desktop::testing {
namespace {

class SdlGpuLiveObjects {
 public:
  SdlGpuLiveObjects(std::shared_ptr<SdlVideoSession> session,
                    std::shared_ptr<GpuContext> context)
      : session_(std::move(session)), context_(std::move(context)) {}

  int64_t operator()() const { return context_->counters.Live(); }

 private:
  std::shared_ptr<SdlVideoSession> session_;
  std::shared_ptr<GpuContext> context_;
};

class SdlGpuOffscreen final : public OffscreenPresenter {
 public:
  SdlGpuOffscreen(std::shared_ptr<SdlVideoSession> session,
                  std::unique_ptr<GpuPresenter> presenter)
      : session_(std::move(session)), presenter_(std::move(presenter)) {}

  Presenter& Get() override { return *presenter_; }
  WindowPresenter& Window() override { return *presenter_; }

  absl::Status ResizeOffscreen(PixelSize logical_size,
                               float pixel_density) override {
    return presenter_->ResizeOffscreen(logical_size, pixel_density);
  }

  absl::StatusOr<RgbaImage> ReadbackTarget() override {
    return presenter_->ReadbackTarget();
  }

  absl::StatusOr<std::shared_ptr<const GpuSurfaceHandle>> CreateTestSurface(
      const DecodedVideoFrame& frame) override {
    return presenter_->CreateTestSurface(frame);
  }

  [[nodiscard]] PixelSize TargetPixels() const override {
    return presenter_->TargetPixels();
  }

  [[nodiscard]] std::function<int64_t()> LiveObjects() const override {
    return SdlGpuLiveObjects(session_, presenter_->Context());
  }

 private:
  std::shared_ptr<SdlVideoSession> session_;
  std::unique_ptr<GpuPresenter> presenter_;
};

std::unique_ptr<OffscreenPresenter> CreateSdlGpu(
    const OffscreenOptions& options) {
  absl::StatusOr<std::unique_ptr<SdlVideoSession>> session =
      SdlVideoSession::Create(SessionMode::kHeadless);
  if (!session.ok()) {
    if (GpuRequired()) {
      ADD_FAILURE() << "A GPU device is required: " << session.status();
    }
    return nullptr;
  }
  GpuPresenterOptions gpu_options;
  gpu_options.offscreen_logical_size = options.logical_size;
  gpu_options.offscreen_pixel_density = options.pixel_density;
  gpu_options.scaling_filter = options.scaling_filter;
  absl::StatusOr<std::unique_ptr<GpuPresenter>> presenter =
      GpuPresenter::Create(gpu_options);
  if (!presenter.ok()) {
    if (GpuRequired()) {
      ADD_FAILURE() << "A GPU device is required: " << presenter.status();
    }
    return nullptr;
  }
  return std::make_unique<SdlGpuOffscreen>(*std::move(session),
                                           *std::move(presenter));
}

#ifdef __APPLE__

class MetalOffscreen final : public OffscreenPresenter {
 public:
  explicit MetalOffscreen(std::unique_ptr<MetalPresenter> presenter)
      : presenter_(std::move(presenter)) {}

  Presenter& Get() override { return *presenter_; }
  WindowPresenter& Window() override { return *presenter_; }

  absl::Status ResizeOffscreen(PixelSize logical_size,
                               float pixel_density) override {
    return presenter_->ResizeOffscreen(logical_size, pixel_density);
  }

  absl::StatusOr<RgbaImage> ReadbackTarget() override {
    return presenter_->ReadbackTarget();
  }

  absl::StatusOr<std::shared_ptr<const GpuSurfaceHandle>> CreateTestSurface(
      const DecodedVideoFrame& frame) override {
    return presenter_->CreateTestSurface(frame);
  }

  [[nodiscard]] PixelSize TargetPixels() const override {
    return presenter_->TargetPixels();
  }

  [[nodiscard]] std::function<int64_t()> LiveObjects() const override {
    std::shared_ptr<MetalResourceCounters> counters = presenter_->Counters();
    return [counters = std::move(counters)] { return counters->Live(); };
  }

 private:
  std::unique_ptr<MetalPresenter> presenter_;
};

std::unique_ptr<OffscreenPresenter> CreateMetal(
    const OffscreenOptions& options) {
  MetalPresenterOptions metal_options;
  metal_options.offscreen_logical_size = options.logical_size;
  metal_options.offscreen_pixel_density = options.pixel_density;
  metal_options.scaling_filter = options.scaling_filter;
  absl::StatusOr<std::unique_ptr<MetalPresenter>> presenter =
      MetalPresenter::Create(metal_options);
  if (!presenter.ok()) {
    if (GpuRequired()) {
      ADD_FAILURE() << "A Metal device is required: " << presenter.status();
    }
    return nullptr;
  }
  return std::make_unique<MetalOffscreen>(*std::move(presenter));
}

#endif

}

std::string BackendName(PresenterBackend backend) {
  switch (backend) {
    case PresenterBackend::kSdlGpu:
      return "SdlGpu";
    case PresenterBackend::kMetal:
      return "Metal";
  }
  return "Unknown";
}

std::vector<PresenterBackend> AvailableBackends() {
  std::vector<PresenterBackend> backends = {PresenterBackend::kSdlGpu};
#ifdef __APPLE__
  backends.push_back(PresenterBackend::kMetal);
#endif
  return backends;
}

std::unique_ptr<OffscreenPresenter> CreateOffscreenPresenter(
    PresenterBackend backend, const OffscreenOptions& options) {
  switch (backend) {
    case PresenterBackend::kSdlGpu:
      return CreateSdlGpu(options);
    case PresenterBackend::kMetal:
#ifdef __APPLE__
      return CreateMetal(options);
#else
      return nullptr;
#endif
  }
  return nullptr;
}

}
