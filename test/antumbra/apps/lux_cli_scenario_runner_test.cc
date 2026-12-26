#include <array>
#include <chrono>
#include <functional>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "gtest/gtest.h"
#include "lux/cli/scenario.h"
#include "scenario_runner.h"
#include "umbra/base/error_detail.h"
#include "umbra/player/time_ranges.h"
#include "umbra/player/tracks.h"

namespace lux::cli {
namespace {

using std::chrono::microseconds;
using std::chrono::milliseconds;

struct FakeError {
  [[nodiscard]] static std::string message() { return "failed"; }
  [[nodiscard]] static int code() { return 3; }
  [[nodiscard]] umbra::base::ErrorDetail detail() const { return failure; }

  umbra::base::ErrorDetail failure;
};

struct FakeSettings {
  std::vector<std::string>* calls;
  const bool* accept;

  [[nodiscard]] std::optional<int> Set(std::string_view key,
                                       const std::string& value) const {
    calls->push_back(std::string(key) + " " + value);
    return *accept ? std::nullopt : std::optional<int>(1);
  }
};

struct FakePlayer {
  std::vector<std::string> calls;
  bool is_ended = false;
  bool accept = true;
  std::optional<FakeError> playback_error;
  std::vector<umbra::player::AudioTrack> audio;
  std::vector<umbra::player::VideoTrack> video;
  std::function<void()> on_dispatch;
  std::vector<umbra::player::TimeRange> seekable_ranges;

  [[nodiscard]] FakeSettings settings() {
    return FakeSettings{.calls = &calls, .accept = &accept};
  }

  [[nodiscard]] bool ended() const { return is_ended; }
  [[nodiscard]] std::optional<FakeError> error() const {
    return playback_error;
  }
  void DispatchEvents() const {
    if (on_dispatch) {
      on_dispatch();
    }
  }
  template <typename Callback>
  void Play(Callback callback) {
    static_cast<void>(callback);
    calls.emplace_back("play");
  }
  void Pause() { calls.emplace_back("pause"); }
  bool set_current_time(double seconds) {
    calls.push_back("seek " + std::to_string(seconds));
    return accept;
  }
  bool FastSeek(double seconds) {
    calls.push_back("fast " + std::to_string(seconds));
    return accept;
  }
  [[nodiscard]] umbra::player::TimeRanges seekable() const {
    return umbra::player::TimeRanges(seekable_ranges);
  }
  bool SeekToLive() {
    calls.emplace_back("live");
    return accept;
  }
  bool set_playback_rate(double rate) {
    calls.push_back("rate " + std::to_string(rate));
    return accept;
  }
  [[nodiscard]] std::vector<umbra::player::AudioTrack> audio_tracks() const {
    return audio;
  }
  [[nodiscard]] std::vector<umbra::player::VideoTrack> video_tracks() const {
    return video;
  }
  bool SelectAudioTrack(std::string_view id) {
    calls.push_back("audio " + std::string(id));
    return accept;
  }
  bool SelectVideoTrack(std::string_view id) {
    calls.push_back("video " + std::string(id));
    return accept;
  }
  bool ClearVideoTrackSelection() {
    calls.emplace_back("auto");
    return accept;
  }
};

struct FakeQueue {
  std::function<void()> on_wait;
  int waits = 0;
  void RunReady() const {}
  void Wait() {
    ++waits;
    if (on_wait) {
      on_wait();
    }
  }
};

struct Harness {
  explicit Harness(const std::string& steps)
      : parsed(ParseScenario(R"({"schema":1,"steps":[)" + steps + "]}")),
        runner(
            parsed.scenario, [this] { return now; },
            [this](microseconds delay) { wakes.push_back(delay); }, errors) {
    EXPECT_TRUE(parsed.error.empty()) << parsed.error;
  }

  ScenarioParseResult parsed;
  microseconds now{0};
  std::vector<microseconds> wakes;
  std::ostringstream errors;
  FakePlayer player;
  ScenarioRunner<FakePlayer> runner;
};

TEST(ScenarioRunnerTest, RunsStepsWithoutAConditionAtOnceAndInOrder) {
  Harness harness(R"({"do":"play"},{"do":"pause"},{"do":"play"})");
  harness.runner.Advance(harness.player);
  EXPECT_EQ(harness.player.calls,
            (std::vector<std::string>{"play", "pause", "play"}));
  EXPECT_TRUE(harness.runner.Finished());
  EXPECT_FALSE(harness.runner.Quit());
  EXPECT_EQ(harness.runner.StepsRun(), 3U);
}

TEST(ScenarioRunnerTest, AnEventConditionWaitsForTheNextOccurrence) {
  Harness harness(
      R"({"do":"play"},{"after":{"event":"playing"},"do":"pause"})");
  harness.runner.Advance(harness.player);
  EXPECT_EQ(harness.player.calls, (std::vector<std::string>{"play"}));
  harness.runner.Notify("waiting", 0.0);
  harness.runner.Advance(harness.player);
  EXPECT_EQ(harness.player.calls.size(), 1U);
  harness.runner.Notify("playing", 0.0);
  harness.runner.Advance(harness.player);
  EXPECT_EQ(harness.player.calls, (std::vector<std::string>{"play", "pause"}));
  EXPECT_TRUE(harness.runner.Finished());
}

TEST(ScenarioRunnerTest, AnEventBeforeThePreviousStepRanDoesNotCount) {
  Harness harness(R"({"do":"seek","target_us":1000000},)"
                  R"({"after":{"event":"seeked"},"do":"pause"})");
  harness.runner.Notify("seeked", 0.0);
  harness.runner.Advance(harness.player);
  EXPECT_EQ(harness.player.calls.size(), 1U);
  EXPECT_FALSE(harness.runner.Finished());
  harness.runner.Notify("seeked", 1.0);
  harness.runner.Advance(harness.player);
  EXPECT_EQ(harness.player.calls.size(), 2U);
  EXPECT_TRUE(harness.runner.Finished());
}

TEST(ScenarioRunnerTest, EventsThatCameBeforeAConditionsStepDoNotSatisfyIt) {
  Harness harness(R"({"after":{"event":"playing"},"do":"pause"},)"
                  R"({"after":{"event":"seeked"},"do":"play"})");
  harness.runner.Notify("playing", 0.0);
  harness.runner.Notify("seeked", 0.0);
  harness.runner.Advance(harness.player);
  EXPECT_EQ(harness.player.calls, (std::vector<std::string>{"pause"}));
  harness.runner.Advance(harness.player);
  EXPECT_EQ(harness.player.calls.size(), 1U);
  harness.runner.Notify("seeked", 0.0);
  harness.runner.Advance(harness.player);
  EXPECT_EQ(harness.player.calls, (std::vector<std::string>{"pause", "play"}));
}

TEST(ScenarioRunnerTest, APositionConditionNeedsATimeUpdateAtOrBeyondIt) {
  Harness harness(R"({"after":{"position_us":5000000},"do":"pause"})");
  harness.runner.Notify("timeupdate", 4.9);
  harness.runner.Notify("seeked", 6.0);
  harness.runner.Notify("playing", 6.0);
  harness.runner.Advance(harness.player);
  EXPECT_TRUE(harness.player.calls.empty());
  harness.runner.Notify("timeupdate", 5.0);
  harness.runner.Advance(harness.player);
  EXPECT_EQ(harness.player.calls, (std::vector<std::string>{"pause"}));
}

TEST(ScenarioRunnerTest, APositionConditionRoundsToTheNearestMicrosecond) {
  Harness harness(R"({"after":{"position_us":5000000},"do":"pause"})");
  harness.runner.Notify("timeupdate", 4.9999996);
  harness.runner.Advance(harness.player);
  EXPECT_EQ(harness.player.calls.size(), 1U);
}

TEST(ScenarioRunnerTest, ADelayCountsFromThePreviousStepOnTheClock) {
  Harness harness(
      R"({"after":{"ms":100},"do":"play"},{"after":{"ms":200},"do":"pause"})");
  harness.runner.Advance(harness.player);
  ASSERT_EQ(harness.wakes.size(), 1U);
  EXPECT_EQ(harness.wakes.back(), milliseconds(100));
  harness.now = milliseconds(99);
  harness.runner.Advance(harness.player);
  EXPECT_EQ(harness.wakes.size(), 1U);
  EXPECT_TRUE(harness.player.calls.empty());
  harness.now = milliseconds(130);
  harness.runner.Advance(harness.player);
  EXPECT_EQ(harness.player.calls, (std::vector<std::string>{"play"}));
  EXPECT_EQ(harness.wakes.back(), milliseconds(200));
  harness.now = milliseconds(329);
  harness.runner.Advance(harness.player);
  EXPECT_EQ(harness.player.calls.size(), 1U);
  EXPECT_EQ(harness.wakes.size(), 2U);
  harness.now = milliseconds(330);
  harness.runner.Advance(harness.player);
  EXPECT_EQ(harness.player.calls, (std::vector<std::string>{"play", "pause"}));
}

TEST(ScenarioRunnerTest, ADelayCountsFromTheStartOfTheRunnerForTheFirstStep) {
  Harness harness(R"({"after":{"ms":50},"do":"play"})");
  harness.now = milliseconds(40);
  harness.runner.Advance(harness.player);
  EXPECT_TRUE(harness.player.calls.empty());
  harness.now = milliseconds(50);
  harness.runner.Advance(harness.player);
  EXPECT_EQ(harness.player.calls.size(), 1U);
}

TEST(ScenarioRunnerTest, SeeksAccuratelyOrFast) {
  Harness harness(R"({"do":"seek","target_us":5000000,"mode":"accurate"},)"
                  R"({"do":"seek","target_us":1500000,"mode":"fast"},)"
                  R"({"do":"seek","target_us":250000})");
  harness.runner.Advance(harness.player);
  EXPECT_EQ(harness.player.calls,
            (std::vector<std::string>{"seek 5.000000", "fast 1.500000",
                                      "seek 0.250000"}));
}

TEST(ScenarioRunnerTest, SeeksFromTheStartOfTheSeekableRange) {
  Harness harness(
      R"({"do":"seek","target_us":2000000,"from":"seekable_start"},)"
      R"({"do":"seek","target_us":1000000,"from":"zero"})");
  harness.player.seekable_ranges = {{.start = 100.0, .end = 130.0}};
  harness.runner.Advance(harness.player);
  EXPECT_EQ(harness.player.calls,
            (std::vector<std::string>{"seek " + std::to_string(102.0),
                                      "seek " + std::to_string(1.0)}));
}

TEST(ScenarioRunnerTest, ASeekFromTheSeekableStartNeedsASeekableRange) {
  Harness harness(
      R"({"do":"seek","target_us":0,"from":"seekable_start"},{"do":"play"})");
  harness.runner.Advance(harness.player);
  EXPECT_TRUE(harness.runner.Failed());
  EXPECT_EQ(harness.errors.str(),
            "scenario step 1 (seek): there is no seekable range\n");
}

TEST(ScenarioRunnerTest, SeeksToLive) {
  Harness harness(R"({"do":"pause"},{"after":{"ms":500},"do":"seek_to_live"})");
  harness.runner.Advance(harness.player);
  harness.now = microseconds(milliseconds(500));
  harness.runner.Advance(harness.player);
  EXPECT_EQ(harness.player.calls, (std::vector<std::string>{"pause", "live"}));
  EXPECT_TRUE(harness.runner.Finished());
}

TEST(ScenarioRunnerTest, ASeekToLiveOnAPresentationThatIsNotLiveFails) {
  Harness harness(R"({"do":"seek_to_live"},{"do":"play"})");
  harness.player.accept = false;
  harness.runner.Advance(harness.player);
  EXPECT_TRUE(harness.runner.Failed());
  EXPECT_EQ(harness.errors.str(),
            "scenario step 1 (seek_to_live): the presentation is not live\n");
}

TEST(ScenarioRunnerTest, ChangesTheRate) {
  Harness harness(R"({"do":"rate","rate":2.0},{"do":"rate","rate":0.5})");
  harness.runner.Advance(harness.player);
  EXPECT_EQ(harness.player.calls,
            (std::vector<std::string>{"rate 2.000000", "rate 0.500000"}));
}

TEST(ScenarioRunnerTest, SelectsAudioAndQualityByPositionInTheLists) {
  Harness harness(
      R"({"do":"select_audio","index":1},{"do":"select_quality","index":2},)"
      R"({"do":"select_quality","index":"auto"})");
  harness.player.audio.resize(2);
  harness.player.audio[0].id = "a0";
  harness.player.audio[1].id = "a1";
  harness.player.video.resize(3);
  harness.player.video[0].id = "v0";
  harness.player.video[1].id = "v1";
  harness.player.video[2].id = "v2";
  harness.runner.Advance(harness.player);
  EXPECT_EQ(harness.player.calls,
            (std::vector<std::string>{"audio a1", "video v2", "auto"}));
  EXPECT_TRUE(harness.runner.Finished());
}

TEST(ScenarioRunnerTest, AThemeStepWritesTheThemeSetting) {
  Harness harness(R"({"do":"theme","id":"cat.lux.theme.edge"})");
  harness.runner.Advance(harness.player);
  EXPECT_FALSE(harness.runner.Failed());
  EXPECT_EQ(harness.player.calls,
            (std::vector<std::string>{"ui.theme.id cat.lux.theme.edge"}));
}

TEST(ScenarioRunnerTest, ARefusedThemeFailsTheScenarioAtThatStep) {
  Harness harness(R"({"do":"theme","id":"x"})");
  harness.player.accept = false;
  harness.runner.Advance(harness.player);
  EXPECT_TRUE(harness.runner.Failed());
  EXPECT_EQ(harness.errors.str(),
            "scenario step 1 (theme): the player refused the theme\n");
}

TEST(ScenarioRunnerTest, ATrackThatDoesNotExistFailsTheScenario) {
  Harness audio(R"({"do":"select_audio","index":2},{"do":"pause"})");
  audio.player.audio.resize(2);
  audio.runner.Advance(audio.player);
  EXPECT_TRUE(audio.runner.Failed());
  EXPECT_TRUE(audio.player.calls.empty());
  EXPECT_EQ(audio.errors.str(),
            "scenario step 1 (select_audio): there is no audio track 2, only "
            "2\n");
  Harness quality(R"({"do":"pause"},{"do":"select_quality","index":0})");
  quality.runner.Advance(quality.player);
  EXPECT_TRUE(quality.runner.Failed());
  EXPECT_EQ(quality.player.calls, (std::vector<std::string>{"pause"}));
  EXPECT_EQ(quality.errors.str(),
            "scenario step 2 (select_quality): there is no quality 0, only "
            "0\n");
}

TEST(ScenarioRunnerTest, ARefusalByThePlayerFailsTheScenarioAtThatStep) {
  struct Case {
    const char* step;
    const char* message;
  };
  const std::array<Case, 6> cases = {{
      {.step = R"({"do":"seek","target_us":1})",
       .message = "scenario step 1 (seek): the player refused the seek\n"},
      {.step = R"({"do":"seek","target_us":1,"mode":"fast"})",
       .message = "scenario step 1 (seek): the player refused the seek\n"},
      {.step = R"({"do":"rate","rate":2})",
       .message = "scenario step 1 (rate): the player refused the rate\n"},
      {.step = R"({"do":"select_audio","index":0})",
       .message = "scenario step 1 (select_audio): the player refused the "
                  "audio track\n"},
      {.step = R"({"do":"select_quality","index":0})",
       .message = "scenario step 1 (select_quality): the player refused the "
                  "quality\n"},
      {.step = R"({"do":"select_quality","index":"auto"})",
       .message =
           "scenario step 1 (select_quality): the player refused automatic "
           "quality\n"},
  }};
  for (const auto& test : cases) {
    Harness harness(std::string(test.step) + R"(,{"do":"pause"})");
    harness.player.accept = false;
    harness.player.audio.resize(1);
    harness.player.video.resize(1);
    harness.runner.Advance(harness.player);
    EXPECT_TRUE(harness.runner.Failed()) << test.step;
    EXPECT_EQ(harness.errors.str(), test.message);
    EXPECT_EQ(harness.runner.StepsRun(), 0U);
    harness.runner.Advance(harness.player);
    EXPECT_EQ(harness.player.calls.back().find("pause"), std::string::npos);
  }
}

TEST(ScenarioRunnerTest, QuitStopsTheRunner) {
  Harness harness(R"({"do":"play"},{"do":"quit"})");
  harness.runner.Advance(harness.player);
  EXPECT_TRUE(harness.runner.Quit());
  EXPECT_TRUE(harness.runner.Finished());
}

TEST(ScenarioLoopTest, AScenarioThatNeverReachesItsLastStepFails) {
  Harness harness(R"({"do":"play"},{"after":{"event":"seeked"},"do":"pause"})");
  FakeQueue queue;
  queue.on_wait = [&harness] { harness.player.is_ended = true; };
  std::ostringstream errors;
  EXPECT_EQ(RunScenarioLoop(
                harness.player, queue, harness.runner, false,
                [] { return true; }, errors),
            kScenarioFailureExitCode);
  EXPECT_EQ(harness.errors.str(),
            "playback ended before scenario step 2 of 2 ran\n");
  EXPECT_TRUE(errors.str().empty());
  EXPECT_EQ(harness.player.calls, (std::vector<std::string>{"play"}));
}

TEST(ScenarioLoopTest, EndingAfterTheLastStepExitsZero) {
  Harness harness(R"({"do":"play"},{"after":{"event":"seeked"},"do":"pause"})");
  FakeQueue queue;
  harness.player.on_dispatch = [&harness, &queue] {
    if (queue.waits == 1) {
      harness.runner.Notify("seeked", 0.0);
    }
  };
  queue.on_wait = [&harness, &queue] {
    if (queue.waits == 2) {
      harness.player.is_ended = true;
    }
  };
  std::ostringstream errors;
  EXPECT_EQ(RunScenarioLoop(
                harness.player, queue, harness.runner, false,
                [] { return true; }, errors),
            0);
  EXPECT_EQ(harness.player.calls, (std::vector<std::string>{"play", "pause"}));
  EXPECT_TRUE(errors.str().empty());
}

TEST(ScenarioLoopTest, TheEndedEventCanBeTheLastCondition) {
  Harness harness(R"({"do":"play"},{"after":{"event":"ended"},"do":"quit"})");
  FakeQueue queue;
  harness.player.on_dispatch = [&harness, &queue] {
    if (queue.waits == 1) {
      harness.player.is_ended = true;
      harness.runner.Notify("ended", 2.0);
    }
  };
  std::ostringstream errors;
  EXPECT_EQ(RunScenarioLoop(
                harness.player, queue, harness.runner, false,
                [] { return true; }, errors),
            0);
  EXPECT_TRUE(harness.runner.Quit());
}

TEST(ScenarioLoopTest, QuitEndsPlaybackBeforeItEnds) {
  Harness harness(
      R"({"do":"play"},{"after":{"position_us":500000},"do":"quit"})");
  FakeQueue queue;
  queue.on_wait = [&harness, &queue] {
    harness.runner.Notify("timeupdate", 0.1 * queue.waits);
  };
  std::ostringstream errors;
  EXPECT_EQ(RunScenarioLoop(
                harness.player, queue, harness.runner, false,
                [] { return true; }, errors),
            0);
  EXPECT_EQ(queue.waits, 5);
  EXPECT_FALSE(harness.player.is_ended);
}

TEST(ScenarioLoopTest, APlaybackErrorFailsWithItsCode) {
  Harness harness(R"({"do":"play"},{"after":{"event":"seeked"},"do":"quit"})");
  FakeQueue queue;
  queue.on_wait = [&harness] { harness.player.playback_error.emplace(); };
  std::ostringstream errors;
  EXPECT_EQ(RunScenarioLoop(
                harness.player, queue, harness.runner, false,
                [] { return true; }, errors),
            13);
  EXPECT_EQ(errors.str(), "failed\n");
}

TEST(ScenarioLoopTest, ARefusedStepFailsTheRun) {
  Harness harness(R"({"do":"rate","rate":2})");
  harness.player.accept = false;
  FakeQueue queue;
  std::ostringstream errors;
  EXPECT_EQ(RunScenarioLoop(
                harness.player, queue, harness.runner, false,
                [] { return true; }, errors),
            kScenarioFailureExitCode);
  EXPECT_EQ(queue.waits, 0);
  EXPECT_NE(harness.errors.str().find("refused the rate"), std::string::npos);
}

TEST(ScenarioLoopTest, WindowedRunsPumpTheWindowAndNeverWait) {
  Harness harness(R"({"do":"play"},{"after":{"event":"seeked"},"do":"quit"})");
  FakeQueue queue;
  int pumps = 0;
  std::ostringstream errors;
  EXPECT_EQ(RunScenarioLoop(
                harness.player, queue, harness.runner, true,
                [&] {
                  ++pumps;
                  return pumps < 3;
                },
                errors),
            0);
  EXPECT_EQ(pumps, 3);
  EXPECT_EQ(queue.waits, 0);
}

TEST(ScenarioLoopTest, ADelayAsksTheQueueToWake) {
  Harness harness(R"({"do":"play"},{"after":{"ms":250},"do":"quit"})");
  FakeQueue queue;
  queue.on_wait = [&harness] { harness.now += milliseconds(250); };
  std::ostringstream errors;
  EXPECT_EQ(RunScenarioLoop(
                harness.player, queue, harness.runner, false,
                [] { return true; }, errors),
            0);
  EXPECT_EQ(harness.wakes, (std::vector<microseconds>{milliseconds(250)}));
}

TEST(ScenarioLoopTest, AppliesTwoHundredSeeksInOrder) {
  std::string steps = R"({"do":"play"})";
  for (int index = 1; index <= 200; ++index) {
    steps += R"(,{"after":{"event":"seeked"},"do":"seek","target_us":)" +
             std::to_string(index * 1000) + "}";
  }
  Harness harness(steps);
  FakeQueue queue;
  harness.player.on_dispatch = [&harness] {
    harness.runner.Notify("seeked", 0.0);
  };
  queue.on_wait = [&harness, &queue] {
    if (queue.waits == 205) {
      harness.player.is_ended = true;
    }
  };
  std::ostringstream errors;
  EXPECT_EQ(RunScenarioLoop(
                harness.player, queue, harness.runner, false,
                [] { return true; }, errors),
            0);
  ASSERT_EQ(harness.player.calls.size(), 201U);
  EXPECT_EQ(harness.player.calls[1], "seek 0.001000");
  EXPECT_EQ(harness.player.calls[200], "seek 0.200000");
}

TEST(ScenarioLoopTest, AnInterruptEndsAnUnfinishedScenarioQuietly) {
  Harness harness(R"({"do":"play"},{"after":{"event":"seeked"},"do":"quit"})");
  FakeQueue queue;
  bool interrupted = false;
  queue.on_wait = [&interrupted] { interrupted = true; };
  std::ostringstream errors;
  EXPECT_EQ(
      RunScenarioLoop(
          harness.player, queue, harness.runner, false, [] { return true; },
          errors, [&interrupted] { return interrupted; }),
      0);
  EXPECT_EQ(queue.waits, 1);
  EXPECT_TRUE(harness.errors.str().empty());
  EXPECT_TRUE(errors.str().empty());
}

}
}
