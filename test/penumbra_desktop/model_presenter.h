#ifndef TEST_PENUMBRA_DESKTOP_MODEL_PRESENTER_H_
#define TEST_PENUMBRA_DESKTOP_MODEL_PRESENTER_H_

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/desktop/video/overlay_frame.h"
#include "penumbra/desktop/video/present_feedback.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/rational.h"

namespace penumbra::desktop::test {

struct ModelPresenterOptions {
  RefreshDrive drive = RefreshDrive::kBlockingPresent;
  bool platform_timing = false;
  std::vector<SurfaceKind> imported_surface_kinds = {
      SurfaceKind::kTexturePlanes};
  std::vector<PixelFormat> cpu_formats = {
      PixelFormat::kI420, PixelFormat::kNv12, PixelFormat::kP010};
  PixelSize target_pixels{.width = 64, .height = 64};
};

class ModelPresenter final : public Presenter {
 public:
  explicit ModelPresenter(ModelPresenterOptions options = {})
      : options_(std::move(options)) {}

  absl::Status Present(const PresentRequest& request) override {
    DeliverFeedback();
    if (absl::Status status = Accept(request); !status.ok()) {
      if (request.frame != nullptr) {
        ++stats_.dropped_frames;
      }
      return status;
    }
    if (absl::Status status = BuildOverlay(); !status.ok()) {
      if (request.frame != nullptr) {
        ++stats_.dropped_frames;
      }
      return status;
    }
    const bool new_frame = request.frame != nullptr;
    if (new_frame) {
      last_frame_ = *request.frame;
      bound_storage_ = request.frame->format == PixelFormat::kOpaque
                           ? request.frame->storage
                           : nullptr;
      ++stats_.presented_frames;
      stats_.last_presented_media_time = request.frame->presentation_time;
    } else {
      ++stats_.repeated_refreshes;
    }
    ++stats_.submitted_refreshes;
    ++refresh_sequence_;
    if (!open_deadline_.has_value()) {
      ticks_ns_ += kRefreshNs;
    }
    stats_.last_acquire_ticks_ns = ticks_ns_;
    stats_.last_submit_ticks_ns = ticks_ns_;
    bounds_ = request.bounds;
    PresentRecord record;
    record.refresh_sequence = refresh_sequence_;
    record.new_frame = new_frame;
    record.media_time =
        new_frame ? request.frame->presentation_time : MediaTime::Unknown();
    record.acquire_ticks_ns = ticks_ns_;
    record.submit_ticks_ns = ticks_ns_;
    if (options_.platform_timing) {
      record.deadline_ticks_ns = open_deadline_.has_value()
                                     ? open_deadline_->deadline_ticks_ns
                                     : ticks_ns_ + kRefreshNs;
      static_cast<void>(feedback_.Submitted(refresh_sequence_));
    }
    if (observer_ != nullptr) {
      observer_->OnPresented(record);
    }
    return absl::OkStatus();
  }

  absl::Status SetScalingFilter(ScalingFilter filter) override {
    static_cast<void>(filter);
    return absl::OkStatus();
  }

  void SetObserver(std::shared_ptr<PresenterObserver> observer) override {
    observer_ = std::move(observer);
  }

  void SetContentFrameRate(Rational frame_rate) override {
    static_cast<void>(frame_rate);
  }

  void RequestRefresh(RefreshDemand demand) override { demand_ = demand; }

  [[nodiscard]] bool CanPresent() const override {
    return options_.drive != RefreshDrive::kDisplayLink ||
           open_deadline_.has_value();
  }

  void SetOverlaySource(std::shared_ptr<OverlaySource> source) override {
    overlay_source_ = std::move(source);
  }

  [[nodiscard]] RefreshRate CurrentRefreshRate() const override {
    return RefreshRate{.hertz = Rational::Of(60, 1)};
  }

  [[nodiscard]] PresenterStats Stats() const override { return stats_; }

  [[nodiscard]] PresenterCapabilities Capabilities() const override {
    PresenterCapabilities capabilities;
    capabilities.backend = "model";
    capabilities.offscreen = true;
    capabilities.refresh_drive = options_.drive;
    capabilities.imported_surface_kinds = options_.imported_surface_kinds;
    capabilities.present_timing = options_.platform_timing
                                      ? PresentTimingSupport::kPlatform
                                      : PresentTimingSupport::kNone;
    capabilities.present_timing_fallback_reason =
        options_.platform_timing ? "" : "the model has no display";
    capabilities.cpu_formats = options_.cpu_formats;
    return capabilities;
  }

  absl::Status RunRefresh(
      const std::function<absl::Status()>& body,
      std::optional<int64_t> deadline_ticks_ns = std::nullopt) {
    ticks_ns_ += kRefreshNs;
    open_deadline_ = RefreshDeadline{
        .deadline_ticks_ns =
            deadline_ticks_ns.value_or(ticks_ns_ + (kRefreshNs / 2)),
        .target_present_ticks_ns = ticks_ns_ + kRefreshNs};
    DeliverFeedback();
    if (observer_ != nullptr) {
      observer_->OnRefreshDue(*open_deadline_);
    }
    const absl::Status status = body();
    open_deadline_.reset();
    return status;
  }

  void CompleteFeedback(uint64_t refresh_sequence, int64_t ticks_ns) {
    feedback_.Presented(refresh_sequence, ticks_ns);
  }

  void DiscardFeedback(uint64_t refresh_sequence) {
    feedback_.Discarded(refresh_sequence);
  }

  void DeliverFeedback() {
    for (const PresentFeedback& feedback : feedback_.TakeReady()) {
      if (observer_ != nullptr) {
        observer_->OnPresentFeedback(feedback);
      }
    }
  }

  [[nodiscard]] const std::optional<DecodedVideoFrame>& LastFrame() const {
    return last_frame_;
  }
  [[nodiscard]] const std::optional<PixelRect>& Bounds() const {
    return bounds_;
  }
  [[nodiscard]] RefreshDemand Demand() const { return demand_; }
  [[nodiscard]] uint64_t LastSequence() const { return refresh_sequence_; }
  [[nodiscard]] int64_t LastTicks() const { return ticks_ns_; }
  void ForgetLastFrame() { last_frame_.reset(); }

 private:
  static constexpr int64_t kRefreshNs = 16'666'667;

  template <typename T>
  static bool Contains(const std::vector<T>& values, T value) {
    return std::ranges::find(values, value) != values.end();
  }

  absl::Status BuildOverlay() const {
    if (overlay_source_ == nullptr) {
      return absl::OkStatus();
    }
    const OverlayTargetInfo target{.pixels = options_.target_pixels,
                                   .pixel_density = 1.0F};
    const absl::StatusOr<OverlayFrame> frame =
        overlay_source_->BuildOverlay(target);
    if (!frame.ok()) {
      return frame.status();
    }
    return ValidateOverlayFrame(*frame, target);
  }

  [[nodiscard]] absl::Status Accept(const PresentRequest& request) const {
    if (options_.drive == RefreshDrive::kDisplayLink &&
        !open_deadline_.has_value()) {
      return absl::FailedPreconditionError("No refresh is due");
    }
    if (request.frame == nullptr) {
      return absl::OkStatus();
    }
    if (request.frame->format == PixelFormat::kOpaque) {
      const GpuSurfaceHandle* surface = SurfaceOf(*request.frame);
      if (surface == nullptr) {
        return absl::InvalidArgumentError("Opaque frame has no surface");
      }
      if (!Contains(options_.imported_surface_kinds, surface->Kind())) {
        return absl::UnimplementedError("Surface kind has no import path");
      }
      return absl::OkStatus();
    }
    if (!Contains(options_.cpu_formats, request.frame->format) ||
        request.frame->planes.front().data == nullptr) {
      return absl::InvalidArgumentError("Frame cannot be uploaded");
    }
    return absl::OkStatus();
  }

  ModelPresenterOptions options_;
  PresenterStats stats_;
  PresentFeedbackQueue feedback_;
  std::shared_ptr<PresenterObserver> observer_;
  std::shared_ptr<OverlaySource> overlay_source_;
  std::optional<DecodedVideoFrame> last_frame_;
  std::shared_ptr<const void> bound_storage_;
  std::optional<PixelRect> bounds_;
  std::optional<RefreshDeadline> open_deadline_;
  RefreshDemand demand_ = RefreshDemand::kSingle;
  uint64_t refresh_sequence_ = 0;
  int64_t ticks_ns_ = 1'000'000'000;
};

}

#endif
