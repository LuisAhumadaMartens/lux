#ifndef PENUMBRA_WEB_WEBCODECS_CANVAS_VIDEO_SINK_H_
#define PENUMBRA_WEB_WEBCODECS_CANVAS_VIDEO_SINK_H_

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>

#include "absl/status/status.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/web/webcodecs/frame_output.h"

namespace penumbra::web {

struct MediaClockReading {
  MediaTime time = MediaTime::Unknown();
  double rate = 1.0;
};

using MediaClock = std::function<std::optional<MediaClockReading>()>;

struct VideoPlaybackQuality {
  uint64_t presented_frames = 0;
  uint64_t dropped_frames = 0;
};

[[nodiscard]] TimeDelta FrameLookahead(double interval_ms, double rate);

[[nodiscard]] DrawRequest MakeDrawRequest(uint32_t frame, int32_t width,
                                          int32_t height,
                                          Rational sample_aspect_ratio);

class CanvasVideoSink;

class WebCodecsFrameLoop final : public CanvasDriverSink {
 public:
  WebCodecsFrameLoop(CanvasVideoSink* sink, MediaClock clock);
  WebCodecsFrameLoop(const WebCodecsFrameLoop&) = delete;
  WebCodecsFrameLoop& operator=(const WebCodecsFrameLoop&) = delete;
  ~WebCodecsFrameLoop() override = default;

  void OnTick(const AnimationTick& tick) override;
  void OnContextRestored() override;

  void Detach();
  [[nodiscard]] uint64_t Ticks() const { return ticks_; }

 private:
  CanvasVideoSink* sink_ = nullptr;
  MediaClock clock_;
  uint64_t ticks_ = 0;
};

class CanvasVideoSink final : public VideoSink {
 public:
  CanvasVideoSink(std::shared_ptr<CanvasDriver> driver, MediaClock clock);
  CanvasVideoSink(const CanvasVideoSink&) = delete;
  CanvasVideoSink& operator=(const CanvasVideoSink&) = delete;
  ~CanvasVideoSink() override;

  absl::Status Start(std::shared_ptr<VideoFrameSource> frames) override;
  absl::Status SetBounds(OutputBounds bounds) override;
  absl::Status Stop() override;

  void SetVideoInfo(const VideoInfo& info);
  absl::Status RunFrame(MediaTime media_time);
  void OnContextRestored();
  [[nodiscard]] VideoPlaybackQuality PlaybackQuality() const;
  [[nodiscard]] bool HoldsFrame() const { return on_screen_.has_value(); }

 private:
  void Release();

  std::shared_ptr<CanvasDriver> driver_;
  MediaClock clock_;
  std::shared_ptr<WebCodecsFrameLoop> loop_;
  std::shared_ptr<VideoFrameSource> frames_;
  std::optional<DecodedVideoFrame> on_screen_;
  Rational sample_aspect_ratio_ = Rational::Of(1, 1);
  uint64_t presented_frames_ = 0;
  uint64_t refused_frames_ = 0;
  bool stopped_ = false;
};

}

#endif
