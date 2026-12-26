#ifndef TEST_PENUMBRA_DESKTOP_RECORDING_PRESENTER_H_
#define TEST_PENUMBRA_DESKTOP_RECORDING_PRESENTER_H_

#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/stream_info.h"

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
    hdr_static_metadata_ = request.hdr_static_metadata;
    hdr_output_ = request.hdr_output;
    tone_mapping_ = request.tone_mapping;
    fit_ = request.fit;
    fill_ = request.fill;
    source_ = request.source;
    protected_content_ = request.protected_content;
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

  void SetDisplayRateMatch(DisplayRateMatch mode) override {
    rate_match_modes_.push_back(mode);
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
    PresenterCapabilities capabilities;
    capabilities.frame_sampling = frame_sampling_;
    return capabilities;
  }

  void SetFrameSampling(FrameSampling sampling) { frame_sampling_ = sampling; }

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

  [[nodiscard]] const HdrStaticMetadata& LastHdrStaticMetadata() const {
    return hdr_static_metadata_;
  }

  [[nodiscard]] HdrOutputMode LastHdrOutput() const { return hdr_output_; }

  [[nodiscard]] ToneMappingAlgorithm LastToneMapping() const {
    return tone_mapping_;
  }

  [[nodiscard]] VideoFit LastFit() const { return fit_; }

  [[nodiscard]] VideoFill LastFill() const { return fill_; }

  [[nodiscard]] uint64_t LastSource() const { return source_; }

  [[nodiscard]] bool LastProtectedContent() const { return protected_content_; }

  [[nodiscard]] Rational ContentFrameRate() const {
    return content_frame_rate_;
  }

  [[nodiscard]] const std::vector<DisplayRateMatch>& RateMatchModes() const {
    return rate_match_modes_;
  }

 private:
  absl::Status refusal_;
  bool drop_silently_ = false;
  PresenterStats stats_;
  std::optional<DecodedVideoFrame> last_;
  std::optional<DecodedVideoFrame> last_refused_;
  std::optional<PixelRect> bounds_;
  HdrStaticMetadata hdr_static_metadata_;
  HdrOutputMode hdr_output_ = HdrOutputMode::kAuto;
  ToneMappingAlgorithm tone_mapping_ = ToneMappingAlgorithm::kBt2390;
  VideoFit fit_ = VideoFit::kContain;
  VideoFill fill_;
  uint64_t source_ = 0;
  bool protected_content_ = false;
  FrameSampling frame_sampling_ = FrameSampling::kEveryFrame;
  Rational content_frame_rate_;
  std::vector<DisplayRateMatch> rate_match_modes_;
};

}

#endif
