#ifndef PENUMBRA_DESKTOP_VIDEO_VIDEO_SINK_H_
#define PENUMBRA_DESKTOP_VIDEO_VIDEO_SINK_H_

#include <cstdint>
#include <memory>
#include <optional>

#include "absl/status/status.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/surface_path.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"

namespace penumbra::desktop {

struct VideoPlaybackQuality {
  uint64_t presented_frames = 0;
  uint64_t dropped_frames = 0;
};

class DesktopVideoSinkObserver {
 public:
  virtual ~DesktopVideoSinkObserver() = default;
  virtual void VideoSinkReleased() noexcept = 0;
};

class DesktopVideoSink final : public VideoSink {
 public:
  explicit DesktopVideoSink(
      std::shared_ptr<Presenter> presenter,
      std::weak_ptr<DesktopVideoSinkObserver> observer = {},
      std::shared_ptr<SurfacePathTally> paths = nullptr);
  DesktopVideoSink(const DesktopVideoSink&) = delete;
  DesktopVideoSink& operator=(const DesktopVideoSink&) = delete;
  ~DesktopVideoSink() override;

  absl::Status Start(std::shared_ptr<VideoFrameSource> frames) override;
  absl::Status SetBounds(OutputBounds bounds) override;
  absl::Status Stop() override;
  [[nodiscard]] DisplayBox GetDisplayBox() const override;
  [[nodiscard]] FrameSampling GetFrameSampling() const override;
  void SetVideoInfo(const VideoInfo& info) override;
  void SetDisplaySettings(const DisplaySettings& display) override;

  absl::Status RunFrame(MediaTime media_time, bool protected_content = false);
  [[nodiscard]] VideoPlaybackQuality PlaybackQuality() const;
  [[nodiscard]] SurfacePathCounters SurfacePaths() const {
    return paths_->Snapshot();
  }

 private:
  void Release() noexcept;

  std::shared_ptr<Presenter> presenter_;
  PresenterCapabilities capabilities_;
  std::shared_ptr<SurfacePathTally> paths_;
  std::weak_ptr<DesktopVideoSinkObserver> observer_;
  std::shared_ptr<VideoFrameSource> frames_;
  std::optional<PixelRect> bounds_;
  Rational sample_aspect_ratio_ = Rational::Of(1, 1);
  HdrStaticMetadata hdr_static_metadata_;
  HdrOutputMode hdr_output_ = HdrOutputMode::kAuto;
  ToneMappingAlgorithm tone_mapping_ = ToneMappingAlgorithm::kBt2390;
  VideoFit fit_ = VideoFit::kContain;
  VideoFill fill_;
  uint64_t source_ = 0;
  bool protected_content_ = false;
};

}

#endif
