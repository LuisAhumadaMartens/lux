#include <cstdint>
#include <memory>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "core_video_buffers.h"
#include "gpu_test_environment.h"
#include "gtest/gtest.h"
#include "penumbra/desktop/video/metal_presenter.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/media_time.h"
#include "presenter_conformance.h"

namespace penumbra::desktop::conformance {
namespace {

enum class FrameSource : uint8_t {
  kCpu,
  kCoreVideo,
};

class MetalHarness final : public PresenterHarness {
 public:
  MetalHarness(std::unique_ptr<MetalPresenter> presenter, FrameSource source)
      : presenter_(std::move(presenter)), source_(source) {}

  Presenter& GetPresenter() override { return *presenter_; }

  absl::Status Refresh(const PresentRequest& request) override {
    return presenter_->Present(request);
  }

  void SettleFeedback() override {}

  DecodedVideoFrame MakeCpuFrame(MediaTime presentation_time) override {
    if (source_ == FrameSource::kCpu) {
      return MakeUniformI420Frame(presentation_time);
    }
    DecodedVideoFrame frame = penumbra::desktop::testing::MakeCoreVideoFrame(
        penumbra::desktop::testing::MakeUniformFrame(PixelFormat::kNv12, 16, 16,
                                                     128),
        true);
    frame.presentation_time = presentation_time;
    return frame;
  }

 private:
  std::unique_ptr<MetalPresenter> presenter_;
  FrameSource source_;
};

std::unique_ptr<PresenterHarness> MakeMetalHarness(FrameSource source) {
  MetalPresenterOptions options;
  options.offscreen_logical_size = PixelSize{.width = 64, .height = 64};
  absl::StatusOr<std::unique_ptr<MetalPresenter>> presenter =
      MetalPresenter::Create(options);
  if (!presenter.ok()) {
    if (testing::GpuRequired()) {
      ADD_FAILURE() << "A Metal device is required: " << presenter.status();
    }
    return nullptr;
  }
  return std::make_unique<MetalHarness>(*std::move(presenter), source);
}

INSTANTIATE_TEST_SUITE_P(
    Metal, PresenterConformanceTest,
    ::testing::Values(
        PresenterCase{
            .name = "Offscreen",
            .make = [] { return MakeMetalHarness(FrameSource::kCpu); }},
        PresenterCase{
            .name = "OffscreenImportedSurfaces",
            .make = [] { return MakeMetalHarness(FrameSource::kCoreVideo); }}),
    PresenterCaseName);

}
}
