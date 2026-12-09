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
    if (request.frame != nullptr && !refusal_.ok()) {
      last_refused_ = *request.frame;
      return refusal_;
    }
    if (request.frame != nullptr && drop_silently_) {
      ++stats_.dropped_frames;
      return absl::OkStatus();
    }
    if (request.frame != nullptr) {
      ++stats_.presented_frames;
      last_ = *request.frame;
    } else {
      last_.reset();
    }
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
    static_cast<void>(frame_rate);
  }

  void RequestRefresh(RefreshDemand demand) override {
    static_cast<void>(demand);
  }

  void SetOverlaySource(std::shared_ptr<OverlaySource> source) override {
    static_cast<void>(source);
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

  std::optional<DecodedVideoFrame> TakeLastRefused() {
    return std::exchange(last_refused_, std::nullopt);
  }

  [[nodiscard]] const std::optional<PixelRect>& Bounds() const {
    return bounds_;
  }

  void RefuseFrames(absl::Status status) { refusal_ = std::move(status); }
  void DropFramesSilently() { drop_silently_ = true; }

 private:
  absl::Status refusal_;
  bool drop_silently_ = false;
  PresenterStats stats_;
  std::optional<DecodedVideoFrame> last_;
  std::optional<DecodedVideoFrame> last_refused_;
  std::optional<PixelRect> bounds_;
};

}

#endif
