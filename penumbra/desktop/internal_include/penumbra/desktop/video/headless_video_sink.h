#ifndef PENUMBRA_DESKTOP_VIDEO_HEADLESS_VIDEO_SINK_H_
#define PENUMBRA_DESKTOP_VIDEO_HEADLESS_VIDEO_SINK_H_

#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>

#include "absl/status/status.h"
#include "absl/time/time.h"
#include "penumbra/desktop/video/surface_path.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/task_runner.h"

namespace penumbra::desktop {

class HeadlessVideoSink final : public VideoSink {
 public:
  using ClockSource = std::function<std::optional<MediaTime>()>;

  static constexpr absl::Duration kPollInterval = absl::Nanoseconds(16666667);

  HeadlessVideoSink(std::shared_ptr<ControlTaskRunner> control,
                    ClockSource clock,
                    std::shared_ptr<SurfacePathTally> paths = nullptr,
                    DisplayBox display = DisplayBox{});
  HeadlessVideoSink(const HeadlessVideoSink&) = delete;
  HeadlessVideoSink& operator=(const HeadlessVideoSink&) = delete;
  ~HeadlessVideoSink() override;

  absl::Status Start(std::shared_ptr<VideoFrameSource> frames) override;
  absl::Status SetBounds(OutputBounds bounds) override;
  absl::Status Stop() override;
  [[nodiscard]] DisplayBox GetDisplayBox() const override { return display_; }

 private:
  struct State {
    std::mutex mutex;
    std::shared_ptr<VideoFrameSource> frames;
    std::shared_ptr<ControlTaskRunner> control;
    ClockSource clock;
    std::shared_ptr<SurfacePathTally> paths;
    std::optional<int64_t> last_poll_us;
    bool running = false;
  };

  static constexpr int64_t kTickMicros = 16'667;
  static constexpr int64_t kMaxCatchUpMicros = 2'000'000;

  static void Schedule(const std::shared_ptr<State>& state,
                       absl::Duration delay);
  static void Poll(const std::shared_ptr<State>& state);
  static void Consume(const State& state,
                      const std::optional<DecodedVideoFrame>& frame);

  std::shared_ptr<State> state_;
  DisplayBox display_;
  bool started_ = false;
  bool stopped_ = false;
};

}

#endif
