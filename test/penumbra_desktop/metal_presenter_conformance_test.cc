#include <memory>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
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

class MetalHarness final : public PresenterHarness {
 public:
  explicit MetalHarness(std::unique_ptr<MetalPresenter> presenter)
      : presenter_(std::move(presenter)) {}

  Presenter& GetPresenter() override { return *presenter_; }

  absl::Status Refresh(const PresentRequest& request) override {
    return presenter_->Present(request);
  }

  void SettleFeedback() override {}

  DecodedVideoFrame MakeCpuFrame(MediaTime presentation_time) override {
    return MakeUniformI420Frame(presentation_time);
  }

 private:
  std::unique_ptr<MetalPresenter> presenter_;
};

std::unique_ptr<PresenterHarness> MakeMetalHarness() {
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
  return std::make_unique<MetalHarness>(*std::move(presenter));
}

INSTANTIATE_TEST_SUITE_P(Metal, PresenterConformanceTest,
                         ::testing::Values(PresenterCase{
                             .name = "Offscreen", .make = MakeMetalHarness}),
                         PresenterCaseName);

}
}
