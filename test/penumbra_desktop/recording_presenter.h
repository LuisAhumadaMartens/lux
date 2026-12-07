#ifndef TEST_PENUMBRA_DESKTOP_RECORDING_PRESENTER_H_
#define TEST_PENUMBRA_DESKTOP_RECORDING_PRESENTER_H_

#include <memory>
#include <optional>
#include <utility>

#include "absl/status/status.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/rational.h"

namespace penumbra::desktop::test {

class RecordingPresenter final : public Presenter {
 public:
  absl::Status Present(const PresentRequest& request) override {
    ++stats_.presented_frames;
    last_ = request.frame != nullptr
                ? std::optional<DecodedVideoFrame>(*request.frame)
                : std::nullopt;
    bounds_ = request.bounds;
    return absl::OkStatus();
  }

  absl::Status SetScalingFilter(ScalingFilter filter) override {
    static_cast<void>(filter);
    return absl::OkStatus();
  }

  void SetObserver(std::shared_ptr<PresenterObserver> observer) override {
    static_cast<void>(observer);
  }

  void SetContentFrameRate(Rational frame_rate) override {
    content_frame_rate_ = frame_rate;
  }

  [[nodiscard]] RefreshRate CurrentRefreshRate() const override {
    return RefreshRate{.hertz = Rational::Of(60, 1)};
  }

  [[nodiscard]] PresenterStats Stats() const override { return stats_; }

  [[nodiscard]] PresenterCapabilities Capabilities() const override {
    return {};
  }

  std::optional<DecodedVideoFrame> TakeLastFrame() {
    return std::exchange(last_, std::nullopt);
  }

  [[nodiscard]] const std::optional<PixelRect>& Bounds() const {
    return bounds_;
  }

  [[nodiscard]] Rational ContentFrameRate() const {
    return content_frame_rate_;
  }

 private:
  PresenterStats stats_;
  std::optional<DecodedVideoFrame> last_;
  std::optional<PixelRect> bounds_;
  Rational content_frame_rate_;
};

}

#endif
