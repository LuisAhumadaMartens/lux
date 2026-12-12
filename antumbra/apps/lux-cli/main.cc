#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#ifdef LUX_CLI_DESKTOP_UI
#include "lux/desktop_ui/desktop_window.h"
#endif

#include "lux/cli/args.h"
#include "lux/cli/scenario.h"
#include "playback_loop.h"
#include "progress_recorder.h"
#include "scenario_events.h"
#include "scenario_runner.h"
#include "umbra/player/events.h"
#include "umbra/player/observability.h"
#include "umbra/player/player.h"
#include "umbra/player/statistics.h"

namespace {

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

class EvidenceOutput {
 public:
  [[nodiscard]] bool Open(const std::optional<std::string>& path) {
    if (!path.has_value()) {
      return true;
    }
    path_ = *path;
    file_.open(path_, std::ios::out | std::ios::trunc | std::ios::binary);
    return Check();
  }

  [[nodiscard]] std::function<void(std::string_view)> Sink() {
    if (!file_.is_open()) {
      return nullptr;
    }
    return [this](std::string_view line) { file_ << line << '\n'; };
  }

  [[nodiscard]] int Finish(int exit_code) {
    if (!file_.is_open()) {
      return exit_code;
    }
    file_.flush();
    if (Check()) {
      return exit_code;
    }
    return exit_code == 0 ? 1 : exit_code;
  }

 private:
  [[nodiscard]] bool Check() const {
    if (file_) {
      return true;
    }
    std::cerr << "cannot write the evidence log: " << path_ << '\n';
    return false;
  }

  std::ofstream file_;
  std::string path_;
};

std::string FileUrl(const std::string& path) {
  std::string url = "file://";
  const std::string absolute = std::filesystem::absolute(path).generic_string();
  constexpr std::string_view kHex = "0123456789ABCDEF";
  for (const unsigned char character : absolute) {
    if ((character >= 'a' && character <= 'z') ||
        (character >= 'A' && character <= 'Z') ||
        (character >= '0' && character <= '9') || character == '/' ||
        character == '-' || character == '_' || character == '.' ||
        character == '~') {
      url.push_back(static_cast<char>(character));
    } else {
      url.push_back('%');
      url.push_back(kHex.at(character >> 4));
      url.push_back(kHex.at(character & 0x0f));
    }
  }
  return url;
}

std::string ResolveSource(const std::string& source) {
  const std::size_t scheme_end = source.find("://");
  const auto is_alpha = [](char character) noexcept {
    return (character >= 'a' && character <= 'z') ||
           (character >= 'A' && character <= 'Z');
  };
  if (scheme_end != std::string::npos && scheme_end > 0 &&
      is_alpha(source.front())) {
    const std::string_view remainder =
        std::string_view(source).substr(1, scheme_end - 1);
    if (std::ranges::all_of(remainder, [is_alpha](char character) noexcept {
          return is_alpha(character) ||
                 (character >= '0' && character <= '9') || character == '+' ||
                 character == '-' || character == '.';
        })) {
      return source;
    }
  }
  return FileUrl(source);
}

std::vector<std::string> SplitCategories(std::string_view categories) {
  std::vector<std::string> result;
  std::size_t start = 0;
  while (start < categories.size()) {
    const std::size_t separator = categories.find(',', start);
    const std::size_t end =
        separator == std::string_view::npos ? categories.size() : separator;
    result.emplace_back(categories.substr(start, end - start));
    if (separator == std::string_view::npos) {
      break;
    }
    start = separator + 1;
  }
  return result;
}

#ifdef LUX_CLI_DESKTOP_UI
#endif

using PlayerScenarioRunner = lux::cli::ScenarioRunner<umbra::player::Player>;

class ScenarioSession {
 public:
  [[nodiscard]] bool Load(const std::optional<std::string>& path) {
    if (!path.has_value()) {
      return true;
    }
    lux::cli::ScenarioParseResult parsed = lux::cli::ReadScenarioFile(*path);
    if (!parsed.error.empty()) {
      std::cerr << parsed.error << '\n';
      return false;
    }
    scenario_ = std::move(parsed.scenario);
    return true;
  }

  void Attach(umbra::player::Player& player, TaskQueue& queue) {
    if (!scenario_.has_value()) {
      return;
    }
    runner_.emplace(
        *scenario_,
        [] {
          return std::chrono::duration_cast<std::chrono::microseconds>(
              std::chrono::steady_clock::now().time_since_epoch());
        },
        [&queue](std::chrono::microseconds delay) { queue.Post([] {}, delay); },
        std::cerr);
    listeners_ = lux::cli::SubscribeScenarioEvents(player, *runner_);
  }

  void Detach() { listeners_.clear(); }

  [[nodiscard]] PlayerScenarioRunner* Runner() {
    return runner_.has_value() ? &*runner_ : nullptr;
  }

 private:
  std::optional<lux::cli::Scenario> scenario_;
  std::optional<PlayerScenarioRunner> runner_;
  std::vector<umbra::player::Subscription> listeners_;
};

int RunPlayback(umbra::player::Player& player, TaskQueue& queue,
                const lux::cli::Options& options, PlayerScenarioRunner* scenario
#ifdef LUX_CLI_DESKTOP_UI
                ,
                lux::desktop_ui::DesktopWindow* desktop_window
#endif
) {
#ifdef LUX_CLI_DESKTOP_UI
  const bool windowed = !options.headless && desktop_window != nullptr;
  const auto pump_window = [desktop_window] {
    if (desktop_window != nullptr) {
      if (!desktop_window->PumpEvents()) {
        return false;
      }
      static_cast<void>(desktop_window->RenderFrame());
    }
    return true;
  };
#else
  constexpr bool windowed = false;
  const auto pump_window = [] { return true; };
#endif
  if (scenario != nullptr) {
    return lux::cli::RunScenarioLoop(player, queue, *scenario, windowed,
                                     pump_window, std::cerr);
  }
  return lux::cli::RunPlaybackLoop(player, queue, options.start_seconds,
                                   windowed, pump_window, std::cerr);
}

int Run(const lux::cli::Options& options) {
#ifndef LUX_CLI_DESKTOP_UI
  if (!options.headless) {
    std::cerr << "windowed playback requires the desktop UI build\n";
    return 2;
  }
#endif
  TaskQueue queue;
  EvidenceOutput evidence;
  if (!evidence.Open(options.evidence_path)) {
    return 2;
  }
  std::unique_ptr<umbra::player::Player> player;
  ScenarioSession scenario;
  if (!scenario.Load(options.scenario_path)) {
    return 2;
  }
#ifdef LUX_CLI_DESKTOP_UI
  std::unique_ptr<lux::desktop_ui::DesktopWindow> desktop_window;
#endif
  umbra::player::PlayerOptions player_options;
  player_options.headless = options.headless;
  if (options.display_size.has_value()) {
    player_options.headless_display_width = options.display_size->width;
    player_options.headless_display_height = options.display_size->height;
  }
  player_options.ca_bundle_path = options.ca_bundle_path;
  player_options.log_sink = [](const umbra::player::LogRecord& record) {
    std::cerr << record.message << '\n';
  };
  player_options.trace_sink = [](const umbra::player::TraceRecord& record) {
    std::cerr << record.name << '\n';
  };
  player_options.post_task = [&queue](std::function<void()> task,
                                      std::chrono::microseconds delay) {
    queue.Post(std::move(task), delay);
  };
  player_options.runs_on_sequence = [&queue] {
    return queue.RunsOnCurrentSequence();
  };
  player_options.on_events_available = [&queue] { queue.Post([] {}, {}); };
  player_options.evidence_sink = evidence.Sink();
  player = umbra::player::Player::Create(std::move(player_options));
  if (!player) {
    std::cerr << "could not create player\n";
    return 1;
  }
  const lux::cli::AssignmentParseResult assignments =
      lux::cli::ParseAssignments(options);
  if (!assignments.error.empty()) {
    std::cerr << assignments.error << '\n';
    return 2;
  }
  for (const auto& assignment : assignments.assignments) {
    const auto error = player->settings().Set(assignment.key, assignment.value);
    if (error.has_value()) {
      const auto reason = error->context.find("reason");
      std::cerr << (reason == error->context.end() ? "invalid setting"
                                                   : reason->second)
                << '\n';
      return 2;
    }
  }
  if (options.log_level) {
    const auto error =
        player->settings().Set("observability.log.level", *options.log_level);
    if (error.has_value()) {
      std::cerr << "invalid observability setting\n";
      return 2;
    }
  }
  if (options.trace_categories) {
    const auto error =
        player->settings().Set("observability.trace.categories",
                               SplitCategories(*options.trace_categories));
    if (error.has_value()) {
      std::cerr << "invalid observability setting\n";
      return 2;
    }
  }
  queue.RunReady();
#ifdef LUX_CLI_DESKTOP_UI
  if (!options.headless) {
    desktop_window = lux::desktop_ui::DesktopWindow::Create(*player);
    if (desktop_window == nullptr) {
      std::cerr << "could not create the desktop window\n";
      return 1;
    }
  }
#endif
  lux::cli::ProgressRecorder progress;
  auto progress_listener =
      player->AddEventListener<umbra::player::TimeUpdateEvent>(
          [&progress](const umbra::player::TimeUpdateEvent& event) {
            progress.Record(event.state.current_time, event.state.duration);
          });
  scenario.Attach(*player, queue);
  player->set_src(ResolveSource(options.source));
  player->Load();
#ifdef LUX_CLI_DESKTOP_UI
  const int exit_code = RunPlayback(*player, queue, options, scenario.Runner(),
                                    desktop_window.get());
#else
  const int exit_code = RunPlayback(*player, queue, options, scenario.Runner());
#endif
  if (options.stats) {
    const auto stats = player->Statistics();
    if (stats.average_playback_bitrate_kbps.value) {
      std::cout << "average_playback_bitrate_kbps="
                << *stats.average_playback_bitrate_kbps.value << '\n';
    }
    if (stats.dropped_frames.value) {
      std::cout << "dropped_frames=" << *stats.dropped_frames.value << '\n';
    }
    progress.Print(std::cout);
  }
  progress_listener.Cancel();
  scenario.Detach();
  player.reset();
#ifdef LUX_CLI_DESKTOP_UI
  desktop_window.reset();
#endif
  return evidence.Finish(exit_code);
}

}

int main(int argc, char** argv) noexcept {
  try {
    std::vector<std::string> arguments;
    bool executable_name = true;
    for (const char* argument :
         std::span<char*>(argv, static_cast<std::size_t>(argc))) {
      if (executable_name) {
        executable_name = false;
      } else {
        arguments.emplace_back(argument);
      }
    }
    const lux::cli::ParseResult parsed = lux::cli::ParseArguments(arguments);
    if (!parsed.error.empty()) {
      std::cerr << parsed.error << '\n';
      return 2;
    }
    if (parsed.options.help) {
      std::cout << lux::cli::HelpText();
      return 0;
    }
    if (parsed.options.version) {
      std::cout << lux::cli::VersionText();
      return 0;
    }
    if (parsed.options.list_settings) {
      std::cout << lux::cli::ListSettings();
      return 0;
    }
    const std::string setting_error =
        lux::cli::ValidateAssignments(parsed.options);
    if (!setting_error.empty()) {
      std::cerr << setting_error << '\n';
      return 2;
    }
    return Run(parsed.options);
  } catch (...) {
    std::cerr << "unexpected command-line failure\n";
    return 1;
  }
}
