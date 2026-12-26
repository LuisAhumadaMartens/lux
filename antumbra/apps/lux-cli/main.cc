#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifdef LUX_CLI_DESKTOP_UI
#include "lux/desktop_ui/desktop_window.h"
#include "lux/desktop_ui/desktop_window_access.h"
#endif

#include "interrupt.h"
#include "live_evidence.h"
#include "lux/cli/args.h"
#include "lux/cli/scenario.h"
#include "playback_loop.h"
#include "progress_recorder.h"
#include "scenario_events.h"
#include "scenario_runner.h"
#include "seek_latency_recorder.h"
#include "task_queue.h"
#include "umbra/player/events.h"
#include "umbra/player/observability.h"
#include "umbra/player/player.h"
#include "umbra/player/statistics.h"

namespace {

using lux::cli::TaskQueue;

void PrintStatistic(std::string_view name,
                    const umbra::player::Statistic<double>& statistic) {
  if (!statistic.value.has_value()) {
    return;
  }
  const auto flags = std::cout.flags();
  const auto precision = std::cout.precision();
  std::cout << name << '=' << std::fixed << std::setprecision(3)
            << *statistic.value << '\n';
  std::cout.flags(flags);
  std::cout.precision(precision);
}

void PrintStatistics(const umbra::player::StatisticsSnapshot& stats) {
  if (stats.average_playback_bitrate_kbps.value) {
    std::cout << "average_playback_bitrate_kbps="
              << *stats.average_playback_bitrate_kbps.value << '\n';
  }
  if (stats.dropped_frames.value) {
    std::cout << "dropped_frames=" << *stats.dropped_frames.value << '\n';
  }
  PrintStatistic("average_initial_startup_time_s",
                 stats.average_initial_startup_time_s);
  if (stats.startup_failures.value) {
    std::cout << "startup_failures=" << *stats.startup_failures.value << '\n';
  }
  PrintStatistic("playback_failure_percentage",
                 stats.playback_failure_percentage);
  PrintStatistic("average_playback_stalled_count",
                 stats.average_playback_stalled_count);
  PrintStatistic("average_stalled_time_percentage",
                 stats.average_stalled_time_percentage);
}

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
    return [this](std::string_view line) {
      Write(line);
      if (!started_) {
        started_ = true;
        for (const std::string& pending : pending_) {
          Write(pending);
        }
        pending_.clear();
      }
    };
  }

  [[nodiscard]] bool IsOpen() const { return file_.is_open(); }

  void Append(std::string line) {
    if (!file_.is_open()) {
      return;
    }
    if (started_) {
      Write(line);
    } else {
      pending_.push_back(std::move(line));
    }
  }

  [[nodiscard]] int Finish(int exit_code) {
    if (!file_.is_open()) {
      return exit_code;
    }
    if (Check()) {
      return exit_code;
    }
    return exit_code == 0 ? 1 : exit_code;
  }

 private:
  void Write(std::string_view line) { file_ << line << '\n' << std::flush; }

  [[nodiscard]] bool Check() const {
    if (file_) {
      return true;
    }
    std::cerr << "cannot write the evidence log: " << path_ << '\n';
    return false;
  }

  std::ofstream file_;
  std::string path_;
  std::vector<std::string> pending_;
  bool started_ = false;
};

class LiveEvidence {
 public:
  void Attach(umbra::player::Player& player, EvidenceOutput& output) {
    if (!output.IsOpen()) {
      return;
    }
    player_ = &player;
    output_ = &output;
    start_ = std::chrono::steady_clock::now();
    namespace events = umbra::player;
    subscriptions_.push_back(player.AddEventListener<events::TimeUpdateEvent>(
        [this](const events::TimeUpdateEvent&) {
          const std::int64_t elapsed = Elapsed();
          if (last_sample_ms_ < 0 ||
              elapsed - last_sample_ms_ >= kSampleIntervalMs) {
            Record("timeupdate");
          }
        }));
    subscriptions_.push_back(player.AddEventListener<events::PlayingEvent>(
        [this](const events::PlayingEvent&) { Record("playing"); }));
    subscriptions_.push_back(player.AddEventListener<events::PauseEvent>(
        [this](const events::PauseEvent&) { Record("pause"); }));
    subscriptions_.push_back(player.AddEventListener<events::SeekedEvent>(
        [this](const events::SeekedEvent&) { Record("seeked"); }));
    subscriptions_.push_back(player.AddEventListener<events::WarningEvent>(
        [this](const events::WarningEvent& event) {
          output_->Append(
              lux::cli::FormatWarningEvidence(event.detail, Elapsed()));
        }));
  }

  void Detach() { subscriptions_.clear(); }

 private:
  static constexpr std::int64_t kSampleIntervalMs = 1000;

  [[nodiscard]] std::int64_t Elapsed() const {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now() - start_)
        .count();
  }

  void Record(std::string_view trigger) {
    if (!lux::cli::IsLivePresentation(*player_)) {
      return;
    }
    const std::int64_t elapsed = Elapsed();
    last_sample_ms_ = elapsed;
    output_->Append(lux::cli::FormatLiveEvidence(*player_, trigger, elapsed));
  }

  umbra::player::Player* player_ = nullptr;
  EvidenceOutput* output_ = nullptr;
  std::chrono::steady_clock::time_point start_;
  std::int64_t last_sample_ms_ = -1;
  std::vector<umbra::player::Subscription> subscriptions_;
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

#ifdef LUX_CLI_DESKTOP_UI
class ThemeEvidence {
 public:
  explicit ThemeEvidence(EvidenceOutput& output) : output_(&output) {}

  void Record(const lux::desktop_ui::DesktopWindow& window) {
    if (!output_->IsOpen()) {
      return;
    }
    const lux::desktop_ui::internal::ActiveTheme theme =
        lux::desktop_ui::internal::DesktopWindowAccess::Theme(window);
    std::string line = lux::cli::FormatThemeEvidence(theme.theme, theme.layout);
    if (line == last_) {
      return;
    }
    last_ = std::move(line);
    output_->Append(last_);
  }

 private:
  EvidenceOutput* output_;
  std::string last_;
};
#endif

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
                lux::desktop_ui::DesktopWindow* desktop_window,
                ThemeEvidence& theme_evidence
#endif
) {
#ifdef LUX_CLI_DESKTOP_UI
  const bool windowed = !options.headless && desktop_window != nullptr;
  const auto pump_window = [desktop_window, &theme_evidence] {
    if (desktop_window != nullptr) {
      if (!desktop_window->PumpEvents()) {
        return false;
      }
      static_cast<void>(desktop_window->RenderFrame());
      theme_evidence.Record(*desktop_window);
    }
    return true;
  };
#else
  constexpr bool windowed = false;
  const auto pump_window = [] { return true; };
#endif
  if (scenario != nullptr) {
    return lux::cli::RunScenarioLoop(player, queue, *scenario, windowed,
                                     pump_window, std::cerr,
                                     lux::cli::Interrupted);
  }
  return lux::cli::RunPlaybackLoop(player, queue, options.start_seconds,
                                   windowed, pump_window, std::cerr,
                                   lux::cli::Interrupted);
}

int Run(const lux::cli::Options& options) {
#ifndef LUX_CLI_DESKTOP_UI
  if (!options.headless) {
    std::cerr << "windowed playback requires the desktop UI build\n";
    return 2;
  }
#endif
  if (options.headless) {
    lux::cli::CatchInterrupts();
  }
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
  ThemeEvidence theme_evidence(evidence);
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
    lux::desktop_ui::DesktopWindowOptions window_options;
    window_options.fullscreen = options.fullscreen;
    desktop_window =
        lux::desktop_ui::DesktopWindow::Create(*player, window_options);
    if (desktop_window == nullptr) {
      std::cerr << "could not create the desktop window\n";
      return 1;
    }
    theme_evidence.Record(*desktop_window);
  }
#endif
  lux::cli::ProgressRecorder progress;
  auto progress_listener =
      player->AddEventListener<umbra::player::TimeUpdateEvent>(
          [&progress](const umbra::player::TimeUpdateEvent& event) {
            progress.Record(event.state.current_time, event.state.duration);
          });
  lux::cli::SeekLatencyRecorder seek_latency;
  const auto microseconds_now = [] {
    return std::chrono::duration_cast<std::chrono::microseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
  };
  auto seeking_listener = player->AddEventListener<umbra::player::SeekingEvent>(
      [&seek_latency, microseconds_now](const umbra::player::SeekingEvent&) {
        seek_latency.Begin(microseconds_now());
      });
  auto seeked_listener = player->AddEventListener<umbra::player::SeekedEvent>(
      [&seek_latency, microseconds_now](const umbra::player::SeekedEvent&) {
        seek_latency.End(microseconds_now());
      });
  scenario.Attach(*player, queue);
  LiveEvidence live_evidence;
  live_evidence.Attach(*player, evidence);
  player->set_src(ResolveSource(options.source));
  player->Load();
#ifdef LUX_CLI_DESKTOP_UI
  const int exit_code = RunPlayback(*player, queue, options, scenario.Runner(),
                                    desktop_window.get(), theme_evidence);
  if (desktop_window != nullptr) {
    evidence.Append(lux::cli::FormatPaletteEvidence(
        lux::desktop_ui::internal::DesktopWindowAccess::Theme(*desktop_window)
            .palette));
  }
#else
  const int exit_code = RunPlayback(*player, queue, options, scenario.Runner());
#endif
  if (options.stats) {
    PrintStatistics(player->Statistics());
    seek_latency.Print(std::cout);
    progress.Print(std::cout);
  }
  seeking_listener.Cancel();
  seeked_listener.Cancel();
  progress_listener.Cancel();
  live_evidence.Detach();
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
    return lux::cli::ExitAfterInterrupt(Run(parsed.options));
  } catch (...) {
    std::cerr << "unexpected command-line failure\n";
    return 1;
  }
}
