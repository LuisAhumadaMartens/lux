#ifndef PENUMBRA_DESKTOP_VIDEO_HEADLESS_VIDEO_SINK_H_
#define PENUMBRA_DESKTOP_VIDEO_HEADLESS_VIDEO_SINK_H_

#include <functional>
#include <memory>
#include <mutex>
#include <optional>

#include "absl/status/status.h"
#include "absl/time/time.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/task_runner.h"

namespace penumbra::desktop {

class HeadlessVideoSink final : public VideoSink {
 public:
  using ClockSource = std::function<std::optional<MediaTime>()>;

  static constexpr absl::Duration kPollInterval = absl::Nanoseconds(16666667);

  HeadlessVideoSink(std::shared_ptr<ControlTaskRunner> control,
                    ClockSource clock);
  HeadlessVideoSink(const HeadlessVideoSink&) = delete;
  HeadlessVideoSink& operator=(const HeadlessVideoSink&) = delete;
  ~HeadlessVideoSink() override;

  absl::Status Start(std::shared_ptr<VideoFrameSource> frames) override;
  absl::Status SetBounds(OutputBounds bounds) override;
  absl::Status Stop() override;

 private:
  struct State {
    std::mutex mutex;
    std::shared_ptr<VideoFrameSource> frames;
    std::shared_ptr<ControlTaskRunner> control;
    ClockSource clock;
    bool running = false;
  };

  static void Schedule(const std::shared_ptr<State>& state,
                       absl::Duration delay);
  static void Poll(const std::shared_ptr<State>& state);

  std::shared_ptr<State> state_;
  bool started_ = false;
  bool stopped_ = false;
};

}

#endif
