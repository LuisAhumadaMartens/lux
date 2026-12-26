#ifndef LUX_CLI_SCENARIO_RUNNER_H_
#define LUX_CLI_SCENARIO_RUNNER_H_

#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "lux/cli/scenario.h"
#include "playback_loop.h"

namespace lux::cli {

inline constexpr int kScenarioFailureExitCode = 3;

template <typename Player>
class ScenarioRunner {
 public:
  using Now = std::function<std::chrono::microseconds()>;
  using Wake = std::function<void(std::chrono::microseconds)>;

  ScenarioRunner(const Scenario& scenario, Now now, Wake wake,
                 std::ostream& errors)
      : steps_(scenario.steps),
        now_(std::move(now)),
        wake_(std::move(wake)),
        errors_(&errors),
        activated_(now_()) {}

  void Notify(std::string_view event, double position_seconds) {
    if (matched_ || failed_ || next_ >= steps_.size()) {
      return;
    }
    const ScenarioStep& step = steps_[next_];
    if (step.wait == ScenarioWait::kEvent) {
      matched_ = step.event == event;
    } else if (step.wait == ScenarioWait::kPosition) {
      matched_ = event == "timeupdate" &&
                 std::llround(position_seconds * 1e6) >= step.wait_value;
    }
  }

  void Advance(Player& player) {
    while (!failed_ && !quit_ && next_ < steps_.size()) {
      const ScenarioStep& step = steps_[next_];
      if (!Ready(step)) {
        return;
      }
      if (!Execute(player, step)) {
        failed_ = true;
        return;
      }
      matched_ = false;
      activated_ = now_();
      quit_ = step.action == ScenarioAction::kQuit;
      ++next_;
    }
  }

  [[nodiscard]] bool Failed() const { return failed_; }
  [[nodiscard]] bool Quit() const { return quit_; }
  [[nodiscard]] bool Finished() const { return next_ == steps_.size(); }
  [[nodiscard]] std::size_t StepsRun() const { return next_; }

  void ReportUnfinished() const {
    *errors_ << "playback ended before scenario step " << next_ + 1 << " of "
             << steps_.size() << " ran\n";
  }

 private:
  bool Ready(const ScenarioStep& step) {
    switch (step.wait) {
      case ScenarioWait::kNone:
        return true;
      case ScenarioWait::kEvent:
      case ScenarioWait::kPosition:
        return matched_;
      case ScenarioWait::kDelay: {
        const std::chrono::microseconds due =
            activated_ + std::chrono::milliseconds(step.wait_value);
        const std::chrono::microseconds now = now_();
        if (now >= due) {
          return true;
        }
        if (wake_due_ != due) {
          wake_due_ = due;
          wake_(due - now);
        }
        return false;
      }
    }
    return false;
  }

  bool Refuse(const ScenarioStep& step, std::string_view reason) {
    *errors_ << "scenario step " << next_ + 1 << " ("
             << ScenarioActionName(step.action) << "): " << reason << '\n';
    return false;
  }

  bool Execute(Player& player, const ScenarioStep& step) {
    switch (step.action) {
      case ScenarioAction::kPlay:
        player.Play([](const auto&) {});
        return true;
      case ScenarioAction::kPause:
        player.Pause();
        return true;
      case ScenarioAction::kQuit:
        return true;
      case ScenarioAction::kSeek: {
        double seconds = static_cast<double>(step.target_us) / 1e6;
        if (step.from_seekable_start) {
          const auto seekable = player.seekable();
          if (seekable.length() == 0) {
            return Refuse(step, "there is no seekable range");
          }
          seconds += seekable.start(0);
        }
        const bool accepted = step.fast ? player.FastSeek(seconds)
                                        : player.set_current_time(seconds);
        return accepted || Refuse(step, "the player refused the seek");
      }
      case ScenarioAction::kSeekToLive:
        return player.SeekToLive() ||
               Refuse(step, "the presentation is not live");
      case ScenarioAction::kRate:
        return player.set_playback_rate(step.rate) ||
               Refuse(step, "the player refused the rate");
      case ScenarioAction::kSelectAudio:
        return SelectAudio(player, step);
      case ScenarioAction::kSelectQuality:
        return SelectQuality(player, step);
      case ScenarioAction::kTheme:
        return !player.settings().Set("ui.theme.id", step.theme).has_value() ||
               Refuse(step, "the player refused the theme");
    }
    return false;
  }

  bool SelectAudio(Player& player, const ScenarioStep& step) {
    const auto tracks = player.audio_tracks();
    if (static_cast<std::size_t>(step.index) >= tracks.size()) {
      return Refuse(step, "there is no audio track " +
                              std::to_string(step.index) + ", only " +
                              std::to_string(tracks.size()));
    }
    return player.SelectAudioTrack(
               tracks[static_cast<std::size_t>(step.index)].id) ||
           Refuse(step, "the player refused the audio track");
  }

  bool SelectQuality(Player& player, const ScenarioStep& step) {
    if (step.automatic) {
      return player.ClearVideoTrackSelection() ||
             Refuse(step, "the player refused automatic quality");
    }
    const auto tracks = player.video_tracks();
    if (static_cast<std::size_t>(step.index) >= tracks.size()) {
      return Refuse(step, "there is no quality " + std::to_string(step.index) +
                              ", only " + std::to_string(tracks.size()));
    }
    return player.SelectVideoTrack(
               tracks[static_cast<std::size_t>(step.index)].id) ||
           Refuse(step, "the player refused the quality");
  }

  std::vector<ScenarioStep> steps_;
  Now now_;
  Wake wake_;
  std::ostream* errors_;
  std::chrono::microseconds activated_;
  std::chrono::microseconds wake_due_{-1};
  std::size_t next_ = 0;
  bool matched_ = false;
  bool failed_ = false;
  bool quit_ = false;
};

template <typename Player, typename Queue, typename PumpWindow,
          typename Interrupted = NeverInterrupted>
int RunScenarioLoop(Player& player, Queue& queue,
                    ScenarioRunner<Player>& runner, bool windowed,
                    PumpWindow pump_window, std::ostream& errors,
                    Interrupted interrupted = {}) {
  const auto playback_error = [&]() -> std::optional<int> {
    if (const auto error = player.error()) {
      errors << error->message() << '\n';
      ReportErrorDetail(error->detail(), error->message(), errors);
      return 10 + static_cast<int>(error->code());
    }
    return std::nullopt;
  };
  for (;;) {
    queue.RunReady();
    player.DispatchEvents();
    runner.Advance(player);
    if (runner.Failed()) {
      return kScenarioFailureExitCode;
    }
    if (const auto result = playback_error()) {
      return *result;
    }
    if (runner.Quit()) {
      return 0;
    }
    if (player.ended()) {
      if (runner.Finished()) {
        return 0;
      }
      runner.ReportUnfinished();
      return kScenarioFailureExitCode;
    }
    if (!KeepRunning(interrupted, windowed, pump_window)) {
      return 0;
    }
    if (!windowed) {
      queue.Wait();
    }
  }
}

}

#endif
