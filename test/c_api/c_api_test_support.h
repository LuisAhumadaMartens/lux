#ifndef TEST_C_API_C_API_TEST_SUPPORT_H_
#define TEST_C_API_C_API_TEST_SUPPORT_H_

#include <chrono>
#include <functional>
#include <memory>
#include <utility>

#include "absl/status/status.h"
#include "absl/time/time.h"
#include "fake_port.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/task_runner.h"
#include "umbra/player/player.h"

namespace lux::test {

class OptionsRunner final : public penumbra::ControlTaskRunner {
 public:
  explicit OptionsRunner(umbra::player::PlayerOptions& options)
      : post_task_(options.post_task),
        runs_on_sequence_(options.runs_on_sequence) {}

  absl::Status PostTask(Task task, absl::Duration delay) override {
    auto task_ptr = std::make_shared<Task>(std::move(task));
    post_task_([task_ptr] { std::move (*task_ptr)(); },
               absl::ToChronoMicroseconds(delay));
    return absl::OkStatus();
  }

  [[nodiscard]] bool RunsTasksInCurrentSequence() const override {
    return !runs_on_sequence_ || runs_on_sequence_();
  }

 private:
  std::function<void(std::function<void()>, std::chrono::microseconds)>
      post_task_;
  std::function<bool()> runs_on_sequence_;
};

inline std::shared_ptr<penumbra::PlayerFactory> BorrowFactory(
    penumbra::test::FakePort& port) {
  return {std::shared_ptr<void>(),
          static_cast<penumbra::PlayerFactory*>(&port)};
}

inline std::shared_ptr<penumbra::CapabilityProvider> BorrowCapabilities(
    penumbra::test::FakePort& port) {
  return {std::shared_ptr<void>(),
          static_cast<penumbra::CapabilityProvider*>(&port)};
}

}

#endif
