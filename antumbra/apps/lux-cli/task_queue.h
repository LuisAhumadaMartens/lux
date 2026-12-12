#ifndef LUX_CLI_TASK_QUEUE_H_
#define LUX_CLI_TASK_QUEUE_H_

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <map>
#include <mutex>
#include <thread>
#include <utility>

namespace lux::cli {

class TaskQueue {
 public:
  void Post(std::function<void()> task, std::chrono::microseconds delay) {
    const std::scoped_lock lock(mutex_);
    tasks_.emplace(
        Clock::now() + std::max(delay, std::chrono::microseconds::zero()),
        std::move(task));
    condition_.notify_one();
  }

  [[nodiscard]] bool RunsOnCurrentSequence() const {
    return std::this_thread::get_id() == sequence_;
  }

  void Wait() {
    std::unique_lock lock(mutex_);
    if (tasks_.empty()) {
      condition_.wait(lock);
      return;
    }
    condition_.wait_until(lock, tasks_.begin()->first);
  }

  void RunReady() {
    for (;;) {
      std::function<void()> task;
      {
        const std::scoped_lock lock(mutex_);
        if (tasks_.empty() || tasks_.begin()->first > Clock::now()) {
          return;
        }
        task = std::move(tasks_.begin()->second);
        tasks_.erase(tasks_.begin());
      }
      task();
    }
  }

 private:
  using Clock = std::chrono::steady_clock;
  std::thread::id sequence_ = std::this_thread::get_id();
  std::mutex mutex_;
  std::condition_variable condition_;
  std::multimap<Clock::time_point, std::function<void()>> tasks_;
};

}

#endif
