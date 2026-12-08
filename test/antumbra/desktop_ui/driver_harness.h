#ifndef TEST_ANTUMBRA_DESKTOP_UI_DRIVER_HARNESS_H_
#define TEST_ANTUMBRA_DESKTOP_UI_DRIVER_HARNESS_H_

#include <algorithm>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

#include "absl/time/time.h"
#include "fake_ui_player.h"
#include "umbra/base/test_support/fake_tick_clock.h"
#include "umbra/base/time_ticks.h"
#include "umbra/ui/driver.h"
#include "umbra/ui/input.h"
#include "umbra/ui/types.h"

namespace lux::desktop_ui::testing {

class DriverHarness {
 public:
  explicit DriverHarness(umbra::ui::UiConfig config = {}) {
    umbra::ui::UiDriver::Options options;
    options.config = std::move(config);
    options.post_delayed_task = [this](std::function<void()> task,
                                       umbra::ui::Micros delay_us) {
      tasks_.push_back(
          {.due_us = NowMicros() + delay_us, .run = std::move(task)});
    };
    driver_ = std::make_unique<umbra::ui::UiDriver>(clock_, player_,
                                                    std::move(options));
  }

  void Send(const umbra::ui::Input& input) { driver_->Dispatch(input); }

  void Advance(absl::Duration delta) {
    const umbra::ui::Micros target =
        NowMicros() + absl::ToInt64Microseconds(delta);
    for (;;) {
      const auto due = std::ranges::min_element(
          tasks_, [](const Task& lhs, const Task& rhs) {
            return lhs.due_us < rhs.due_us;
          });
      if (due == tasks_.end() || due->due_us > target) {
        break;
      }
      const Task task = std::move(*due);
      tasks_.erase(due);
      clock_.SetNowTicks(umbra::base::TimeTicks::FromSinceOrigin(
          absl::Microseconds(std::max(task.due_us, NowMicros()))));
      task.run();
    }
    clock_.SetNowTicks(
        umbra::base::TimeTicks::FromSinceOrigin(absl::Microseconds(target)));
  }

  void AdvanceMillis(int millis) { Advance(absl::Milliseconds(millis)); }

  void Prepare(bool playing) {
    Send(umbra::ui::LoadStarted{});
    Send(umbra::ui::DurationChanged{.duration_us = 600'000'000, .live = false});
    Send(umbra::ui::CanPlay{});
    if (playing) {
      Send(umbra::ui::TogglePlay{});
      Send(umbra::ui::PlaybackStarted{});
    }
  }

  [[nodiscard]] umbra::ui::Micros NowMicros() const {
    return absl::ToInt64Microseconds(clock_.NowTicks().SinceOrigin());
  }
  [[nodiscard]] umbra::ui::UiDriver& Driver() { return *driver_; }
  [[nodiscard]] umbra::ui::FakeUiPlayer& Player() { return player_; }

 private:
  struct Task {
    umbra::ui::Micros due_us = 0;
    std::function<void()> run;
  };

  umbra::base::FakeTickClock clock_;
  umbra::ui::FakeUiPlayer player_;
  std::unique_ptr<umbra::ui::UiDriver> driver_;
  std::vector<Task> tasks_;
};

}

#endif
