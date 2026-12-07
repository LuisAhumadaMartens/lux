#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "gpu_test_environment.h"
#include "gtest/gtest.h"
#include "penumbra/desktop/video/gpu_presenter.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/sdl_session.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/media_time.h"
#include "presenter_conformance.h"

namespace penumbra::desktop::conformance {
namespace {

class GpuHarness final : public PresenterHarness {
 public:
  GpuHarness(std::unique_ptr<SdlVideoSession> session,
             std::unique_ptr<GpuPresenter> presenter)
      : session_(std::move(session)), presenter_(std::move(presenter)) {}

  Presenter& GetPresenter() override { return *presenter_; }

  absl::Status Refresh(const PresentRequest& request) override {
    return presenter_->Present(request);
  }

  void SettleFeedback() override {}

  DecodedVideoFrame MakeCpuFrame(MediaTime presentation_time) override {
    constexpr int32_t kSide = 16;
    constexpr size_t kLumaBytes = 256;
    constexpr size_t kChromaBytes = 64;
    auto pixels = std::make_shared<const std::vector<uint8_t>>(
        kLumaBytes + (2 * kChromaBytes), 0x80);
    DecodedVideoFrame frame;
    frame.presentation_time = presentation_time;
    frame.width = kSide;
    frame.height = kSide;
    frame.format = PixelFormat::kI420;
    const std::span<const uint8_t> bytes(*pixels);
    frame.planes.at(0) = VideoPlane{.data = bytes.data(), .stride = kSide};
    frame.planes.at(1) = VideoPlane{.data = bytes.subspan(kLumaBytes).data(),
                                    .stride = kSide / 2};
    frame.planes.at(2) =
        VideoPlane{.data = bytes.subspan(kLumaBytes + kChromaBytes).data(),
                   .stride = kSide / 2};
    frame.storage = std::move(pixels);
    return frame;
  }

 private:
  std::unique_ptr<SdlVideoSession> session_;
  std::unique_ptr<GpuPresenter> presenter_;
};

std::unique_ptr<PresenterHarness> MakeGpuHarness() {
  absl::StatusOr<std::unique_ptr<SdlVideoSession>> session =
      SdlVideoSession::Create(SessionMode::kHeadless);
  if (!session.ok()) {
    if (testing::GpuRequired()) {
      ADD_FAILURE() << "A GPU device is required: " << session.status();
    }
    return nullptr;
  }
  GpuPresenterOptions options;
  options.offscreen_logical_size = PixelSize{.width = 64, .height = 64};
  absl::StatusOr<std::unique_ptr<GpuPresenter>> presenter =
      GpuPresenter::Create(options);
  if (!presenter.ok()) {
    if (testing::GpuRequired()) {
      ADD_FAILURE() << "A GPU device is required: " << presenter.status();
    }
    return nullptr;
  }
  return std::make_unique<GpuHarness>(*std::move(session),
                                      *std::move(presenter));
}

INSTANTIATE_TEST_SUITE_P(SdlGpu, PresenterConformanceTest,
                         ::testing::Values(PresenterCase{
                             .name = "Offscreen", .make = MakeGpuHarness}),
                         PresenterCaseName);

}
}
