#include "penumbra/desktop/video/headless_video_sink.h"

#include <memory>
#include <mutex>
#include <optional>
#include <utility>

#include "absl/status/status.h"
#include "absl/time/time.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/task_runner.h"

namespace penumbra::desktop {

HeadlessVideoSink::HeadlessVideoSink(std::shared_ptr<ControlTaskRunner> control,
                                     ClockSource clock)
    : state_(std::make_shared<State>()) {
  state_->control = std::move(control);
  state_->clock = std::move(clock);
}

HeadlessVideoSink::~HeadlessVideoSink() { static_cast<void>(Stop()); }

absl::Status HeadlessVideoSink::Start(
    std::shared_ptr<VideoFrameSource> frames) {
  if (frames == nullptr) {
    return absl::InvalidArgumentError("a video sink needs frames");
  }
  if (started_ || stopped_) {
    return absl::FailedPreconditionError("video sink cannot be started");
  }
  started_ = true;
  bool polls = false;
  {
    const std::scoped_lock lock(state_->mutex);
    state_->frames = std::move(frames);
    polls = state_->control != nullptr && state_->clock != nullptr;
    state_->running = polls;
  }
  if (polls) {
    Schedule(state_, absl::ZeroDuration());
  }
  return absl::OkStatus();
}

absl::Status HeadlessVideoSink::SetBounds(OutputBounds bounds) {
  if (bounds.width < 0 || bounds.height < 0) {
    return absl::InvalidArgumentError("video bounds cannot be negative");
  }
  return absl::OkStatus();
}

absl::Status HeadlessVideoSink::Stop() {
  const std::scoped_lock lock(state_->mutex);
  state_->running = false;
  state_->frames.reset();
  stopped_ = true;
  return absl::OkStatus();
}

void HeadlessVideoSink::Schedule(const std::shared_ptr<State>& state,
                                 absl::Duration delay) {
  std::shared_ptr<ControlTaskRunner> control;
  {
    const std::scoped_lock lock(state->mutex);
    if (!state->running) {
      return;
    }
    control = state->control;
  }
  const absl::Status posted = control->PostTask(
      [weak = std::weak_ptr<State>(state)]() mutable {
        if (auto live = weak.lock()) {
          Poll(live);
        }
      },
      delay);
  if (!posted.ok()) {
    const std::scoped_lock lock(state->mutex);
    state->running = false;
  }
}

void HeadlessVideoSink::Poll(const std::shared_ptr<State>& state) {
  {
    const std::scoped_lock lock(state->mutex);
    if (!state->running || state->frames == nullptr) {
      return;
    }
    const std::optional<MediaTime> time = state->clock();
    if (time.has_value() && time->is_finite()) {
      static_cast<void>(state->frames->TakeDueFrame(*time));
    }
  }
  Schedule(state, kPollInterval);
}

}
