#include "penumbra/desktop/video/video_sink.h"

#include <memory>
#include <optional>
#include <utility>

#include "absl/status/status.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"

namespace penumbra::desktop {

DesktopVideoSink::DesktopVideoSink(
    std::shared_ptr<Presenter> presenter,
    std::weak_ptr<DesktopVideoSinkObserver> observer)
    : presenter_(std::move(presenter)), observer_(std::move(observer)) {}

DesktopVideoSink::~DesktopVideoSink() { Release(); }

absl::Status DesktopVideoSink::Start(std::shared_ptr<VideoFrameSource> frames) {
  if (presenter_ == nullptr) {
    return absl::FailedPreconditionError("The video sink is stopped");
  }
  if (frames == nullptr) {
    return absl::InvalidArgumentError("A video sink needs a frame source");
  }
  if (frames_ != nullptr) {
    return absl::FailedPreconditionError("The video sink is already started");
  }
  frames_ = std::move(frames);
  return absl::OkStatus();
}

absl::Status DesktopVideoSink::SetBounds(OutputBounds bounds) {
  if (bounds.width < 0 || bounds.height < 0) {
    return absl::InvalidArgumentError("Video bounds cannot be negative");
  }
  if (bounds.width <= 0 || bounds.height <= 0) {
    bounds_.reset();
    return absl::OkStatus();
  }
  bounds_ = PixelRect{.x = bounds.x,
                      .y = bounds.y,
                      .width = bounds.width,
                      .height = bounds.height};
  return absl::OkStatus();
}

absl::Status DesktopVideoSink::Stop() {
  Release();
  return absl::OkStatus();
}

void DesktopVideoSink::Release() noexcept {
  frames_.reset();
  auto observer = observer_.lock();
  observer_.reset();
  if (observer != nullptr) {
    observer->VideoSinkReleased();
  }
  presenter_.reset();
}

void DesktopVideoSink::SetVideoInfo(const VideoInfo& info) {
  if (presenter_ == nullptr) {
    return;
  }
  sample_aspect_ratio_ = info.sample_aspect_ratio.is_positive()
                             ? info.sample_aspect_ratio
                             : Rational::Of(1, 1);
  presenter_->SetContentFrameRate(info.frame_rate);
}

absl::Status DesktopVideoSink::RunFrame(MediaTime media_time) {
  if (frames_ == nullptr) {
    return absl::FailedPreconditionError("The video sink is not started");
  }
  std::optional<DecodedVideoFrame> due = frames_->TakeDueFrame(media_time);
  PresentRequest request;
  request.frame = due.has_value() ? &*due : nullptr;
  request.sample_aspect_ratio = sample_aspect_ratio_;
  request.bounds = bounds_;
  return presenter_->Present(request);
}

VideoPlaybackQuality DesktopVideoSink::PlaybackQuality() const {
  if (presenter_ == nullptr) {
    return {};
  }
  const PresenterStats stats = presenter_->Stats();
  return VideoPlaybackQuality{.presented_frames = stats.presented_frames,
                              .dropped_frames = stats.dropped_frames};
}

}
