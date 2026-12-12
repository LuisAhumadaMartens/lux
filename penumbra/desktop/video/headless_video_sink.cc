#include "penumbra/desktop/video/headless_video_sink.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "penumbra/desktop/video/surface_path.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/task_runner.h"

namespace penumbra::desktop {

HeadlessVideoSink::HeadlessVideoSink(std::shared_ptr<ControlTaskRunner> control,
                                     ClockSource clock,
                                     std::shared_ptr<SurfacePathTally> paths,
                                     DisplayBox display)
    : state_(std::make_shared<State>()),
      display_(display.width > 0 && display.height > 0 ? display
                                                       : DisplayBox{}) {
  state_->control = std::move(control);
  state_->clock = std::move(clock);
  state_->paths = std::move(paths);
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

void HeadlessVideoSink::Consume(const State& state,
                                const std::optional<DecodedVideoFrame>& frame) {
  if (!frame.has_value() || state.paths == nullptr) {
    return;
  }
  const absl::StatusOr<PresentableFrame> prepared =
      PrepareFrameForPresenter(*frame, SdlGpuSurfaceCapabilities());
  if (!prepared.ok()) {
    state.paths->RecordRefused();
    state.frames->OnFrameRefused(*frame);
    return;
  }
  state.paths->Record(prepared->path);
}

void HeadlessVideoSink::Poll(const std::shared_ptr<State>& state) {
  {
    const std::scoped_lock lock(state->mutex);
    if (!state->running || state->frames == nullptr) {
      return;
    }
    const std::optional<MediaTime> time = state->clock();
    if (time.has_value() && time->is_finite()) {
      const int64_t now_us = time->InMicroseconds();
      if (state->last_poll_us.has_value()) {
        const int64_t elapsed_us = now_us - *state->last_poll_us;
        const int64_t missed_ticks =
            elapsed_us >= 0 && elapsed_us <= kMaxCatchUpMicros
                ? ((elapsed_us + kTickMicros - 1) / kTickMicros) - 1
                : 0;
        for (int64_t tick = 1; tick <= missed_ticks; ++tick) {
          Consume(*state,
                  state->frames->TakeDueFrame(MediaTime::FromMicroseconds(
                      *state->last_poll_us + (tick * kTickMicros))));
        }
      }
      state->last_poll_us = now_us;
      Consume(*state, state->frames->TakeDueFrame(*time));
    }
  }
  Schedule(state, kPollInterval);
}

}
