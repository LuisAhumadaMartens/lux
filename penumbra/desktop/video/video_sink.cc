#include "penumbra/desktop/video/video_sink.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/surface_path.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"

namespace penumbra::desktop {

DesktopVideoSink::DesktopVideoSink(
    std::shared_ptr<Presenter> presenter,
    std::weak_ptr<DesktopVideoSinkObserver> observer,
    std::shared_ptr<SurfacePathTally> paths)
    : presenter_(std::move(presenter)),
      paths_(paths != nullptr ? std::move(paths)
                              : std::make_shared<SurfacePathTally>()),
      observer_(std::move(observer)) {
  if (presenter_ != nullptr) {
    capabilities_ = presenter_->Capabilities();
  }
}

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
  if (bounds.width == 0 || bounds.height == 0) {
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

DisplayBox DesktopVideoSink::GetDisplayBox() const {
  if (presenter_ == nullptr) {
    return DisplayBox{};
  }
  if (bounds_.has_value()) {
    return DisplayBox{.width = bounds_->width, .height = bounds_->height};
  }
  const PixelSize pixels = presenter_->TargetPixels();
  if (pixels.width <= 0 || pixels.height <= 0) {
    return DisplayBox{};
  }
  return DisplayBox{.width = pixels.width, .height = pixels.height};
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
  if (!presenter_->CanPresent()) {
    return absl::FailedPreconditionError(
        "No refresh is open for the presenter");
  }
  const std::optional<DecodedVideoFrame> due =
      frames_->TakeDueFrame(media_time);
  PresentRequest request;
  request.sample_aspect_ratio = sample_aspect_ratio_;
  request.bounds = bounds_;
  if (!due.has_value()) {
    return presenter_->Present(request);
  }
  const absl::StatusOr<PresentableFrame> prepared =
      PrepareFrameForPresenter(*due, capabilities_);
  if (!prepared.ok()) {
    paths_->RecordRefused();
    frames_->OnFrameRefused(*due);
    const absl::Status repeated = presenter_->Present(request);
    return repeated.ok() ? prepared.status() : repeated;
  }
  paths_->Record(prepared->path);
  request.frame = &prepared->frame;
  const uint64_t dropped_before = presenter_->Stats().dropped_frames;
  const absl::Status presented = presenter_->Present(request);
  if (!presented.ok() || presenter_->Stats().dropped_frames > dropped_before) {
    frames_->OnFrameRefused(*due);
  }
  return presented;
}

VideoPlaybackQuality DesktopVideoSink::PlaybackQuality() const {
  if (presenter_ == nullptr) {
    return {};
  }
  const PresenterStats stats = presenter_->Stats();
  return VideoPlaybackQuality{
      .presented_frames = stats.presented_frames,
      .dropped_frames =
          stats.dropped_frames + paths_->Snapshot().refused_frames};
}

}
