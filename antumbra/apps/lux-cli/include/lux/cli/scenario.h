#ifndef LUX_CLI_SCENARIO_H_
#define LUX_CLI_SCENARIO_H_

#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace lux::cli {

inline constexpr std::array<std::string_view, 23> kScenarioEvents = {
    "loadstart",      "progress",   "suspend",        "abort",
    "error",          "emptied",    "stalled",        "loadedmetadata",
    "loadeddata",     "canplay",    "canplaythrough", "playing",
    "waiting",        "seeking",    "seeked",         "ended",
    "durationchange", "timeupdate", "play",           "pause",
    "ratechange",     "resize",     "volumechange"};

[[nodiscard]] constexpr bool IsScenarioEvent(std::string_view name) {
  return std::ranges::find(kScenarioEvents, name) != kScenarioEvents.end();
}

enum class ScenarioWait : std::uint8_t { kNone, kEvent, kDelay, kPosition };

enum class ScenarioAction : std::uint8_t {
  kPlay,
  kPause,
  kSeek,
  kSeekToLive,
  kRate,
  kSelectAudio,
  kSelectQuality,
  kTheme,
  kQuit,
};

struct ScenarioStep {
  ScenarioWait wait = ScenarioWait::kNone;
  std::string event;
  std::int64_t wait_value = 0;
  ScenarioAction action = ScenarioAction::kPlay;
  std::int64_t target_us = 0;
  bool fast = false;
  bool from_seekable_start = false;
  double rate = 1.0;
  std::int64_t index = 0;
  bool automatic = false;
  std::string theme;
};

struct Scenario {
  std::vector<ScenarioStep> steps;
};

struct ScenarioParseResult {
  Scenario scenario;
  std::string error;
};

inline constexpr std::int64_t kMaxScenarioBytes = 16'777'216;
inline constexpr std::size_t kMaxScenarioSteps = 100000;

[[nodiscard]] ScenarioParseResult ParseScenario(std::string_view text);
[[nodiscard]] ScenarioParseResult ReadScenarioFile(const std::string& path);
[[nodiscard]] std::string_view ScenarioActionName(ScenarioAction action);

}

#endif
