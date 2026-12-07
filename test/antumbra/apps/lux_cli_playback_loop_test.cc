#include <functional>
#include <memory>
#include <optional>
#include <sstream>
#include <string>

#include "gtest/gtest.h"
#include "playback_loop.h"
#include "umbra/base/error_detail.h"
#include "umbra/player/media_state.h"

namespace lux::cli {
namespace {

struct FakeError {
  [[nodiscard]] static std::string message() { return "failed"; }
  [[nodiscard]] static int code() { return 2; }
  [[nodiscard]] umbra::base::ErrorDetail detail() const { return failure; }

  umbra::base::ErrorDetail failure;
};

struct FakePlayer {
  bool is_ended = false;
  bool played = false;
  umbra::player::ReadyState state = umbra::player::ReadyState::kHaveMetadata;
  std::optional<double> current_time;
  std::optional<FakeError> playback_error;
  std::function<void()> on_dispatch;
  std::function<void()> on_play;

  [[nodiscard]] bool ended() const { return is_ended; }
  [[nodiscard]] umbra::player::ReadyState ready_state() const { return state; }
  [[nodiscard]] std::optional<FakeError> error() const {
    return playback_error;
  }
  void DispatchEvents() const {
    if (on_dispatch) {
      on_dispatch();
    }
  }
  void set_current_time(double value) { current_time = value; }
  template <typename Callback>
  void Play(Callback callback) {
    static_cast<void>(callback);
    played = true;
    if (on_play) {
      on_play();
    }
  }
};

struct FakeQueue {
  std::function<void()> on_ready;
  std::function<void()> on_wait;
  int waits = 0;
  void RunReady() const {
    if (on_ready) {
      on_ready();
    }
  }
  void Wait() {
    ++waits;
    if (on_wait) {
      on_wait();
    }
  }
};

TEST(PlaybackLoopTest, DoesNotWaitOrRestartWhenReadyTaskEndsPlayback) {
  FakePlayer player;
  FakeQueue queue;
  queue.on_ready = [&player] { player.is_ended = true; };
  queue.on_wait = [&player] { player.is_ended = true; };
  std::ostringstream errors;
  EXPECT_EQ(
      RunPlaybackLoop(
          player, queue, std::nullopt, false, [] { return true; }, errors),
      0);
  EXPECT_EQ(queue.waits, 0);
  EXPECT_FALSE(player.played);
}

TEST(PlaybackLoopTest, DoesNotWaitWhenDispatchOrPlayEndsPlayback) {
  for (const bool end_on_play : {false, true}) {
    FakePlayer player;
    FakeQueue queue;
    queue.on_wait = [&player] { player.is_ended = true; };
    auto end = [&player] { player.is_ended = true; };
    if (end_on_play) {
      player.on_play = end;
    } else {
      player.on_dispatch = end;
    }
    std::ostringstream errors;
    EXPECT_EQ(
        RunPlaybackLoop(
            player, queue, std::nullopt, false, [] { return true; }, errors),
        0);
    EXPECT_EQ(queue.waits, 0);
    EXPECT_EQ(player.played, end_on_play);
  }
}

TEST(PlaybackLoopTest, WaitsForWorkDuringPlaybackAndReportsErrors) {
  FakePlayer player;
  FakeQueue queue;
  queue.on_wait = [&player] { player.playback_error.emplace(); };
  std::ostringstream errors;
  EXPECT_EQ(
      RunPlaybackLoop(
          player, queue, std::nullopt, false, [] { return true; }, errors),
      12);
  EXPECT_EQ(queue.waits, 1);
  EXPECT_TRUE(player.played);
  EXPECT_EQ(errors.str(), "failed\n");
}

TEST(PlaybackLoopTest, ReportsTheStatusMessageOfTheFailureAndItsCauses) {
  FakePlayer player;
  FakeQueue queue;
  umbra::base::ErrorDetail cause;
  cause.context["status_message"] = "segment 8 overlaps the segment before it";
  umbra::base::ErrorDetail failure;
  failure.context["status_message"] = "period hls/d/0 needs a duration";
  failure.cause = std::make_shared<const umbra::base::ErrorDetail>(cause);
  queue.on_wait = [&player, &failure] {
    player.playback_error = FakeError{.failure = failure};
  };
  std::ostringstream errors;
  EXPECT_EQ(
      RunPlaybackLoop(
          player, queue, std::nullopt, false, [] { return true; }, errors),
      12);
  EXPECT_EQ(errors.str(),
            "failed\n"
            "  detail: period hls/d/0 needs a duration\n"
            "  detail: segment 8 overlaps the segment before it\n");
}

TEST(PlaybackLoopTest, OmitsADetailThatRepeatsTheMessage) {
  FakePlayer player;
  FakeQueue queue;
  umbra::base::ErrorDetail failure;
  failure.context["status_message"] = "failed";
  queue.on_wait = [&player, &failure] {
    player.playback_error = FakeError{.failure = failure};
  };
  std::ostringstream errors;
  EXPECT_EQ(
      RunPlaybackLoop(
          player, queue, std::nullopt, false, [] { return true; }, errors),
      12);
  EXPECT_EQ(errors.str(), "failed\n");
}

TEST(PlaybackLoopTest, WaitsForMetadataBeforeStartingAtRequestedTime) {
  FakePlayer player;
  player.state = umbra::player::ReadyState::kHaveNothing;
  FakeQueue queue;
  queue.on_wait = [&player] {
    EXPECT_FALSE(player.played);
    EXPECT_FALSE(player.current_time.has_value());
    player.state = umbra::player::ReadyState::kHaveMetadata;
  };
  player.on_play = [&player] { player.is_ended = true; };
  std::ostringstream errors;
  EXPECT_EQ(RunPlaybackLoop(
                player, queue, 2.5, false, [] { return true; }, errors),
            0);
  EXPECT_EQ(queue.waits, 1);
  EXPECT_TRUE(player.played);
  ASSERT_TRUE(player.current_time.has_value());
  EXPECT_DOUBLE_EQ(*player.current_time, 2.5);
}

TEST(PlaybackLoopTest, WindowedLoopPumpsWithoutWaitingUntilWindowCloses) {
  FakePlayer player;
  FakeQueue queue;
  int pumps = 0;
  std::ostringstream errors;
  EXPECT_EQ(RunPlaybackLoop(
                player, queue, std::nullopt, true,
                [&pumps] { return ++pumps < 3; }, errors),
            0);
  EXPECT_EQ(pumps, 3);
  EXPECT_EQ(queue.waits, 0);
  EXPECT_TRUE(player.played);
}

TEST(PlaybackLoopTest, ReportsErrorWhenPlaybackEndsInSameTurn) {
  FakePlayer player;
  FakeQueue queue;
  queue.on_ready = [&player] {
    player.is_ended = true;
    player.playback_error.emplace();
  };
  std::ostringstream errors;
  EXPECT_EQ(
      RunPlaybackLoop(
          player, queue, std::nullopt, false, [] { return true; }, errors),
      12);
  EXPECT_EQ(queue.waits, 0);
  EXPECT_EQ(errors.str(), "failed\n");
}

TEST(PlaybackLoopTest, ReportsErrorWhenPlaybackIsAlreadyEnded) {
  FakePlayer player;
  player.is_ended = true;
  player.playback_error.emplace();
  FakeQueue queue;
  std::ostringstream errors;
  EXPECT_EQ(
      RunPlaybackLoop(
          player, queue, std::nullopt, false, [] { return true; }, errors),
      12);
  EXPECT_EQ(queue.waits, 0);
  EXPECT_FALSE(player.played);
  EXPECT_EQ(errors.str(), "failed\n");
}

TEST(PlaybackLoopTest, ReportsErrorBeforeStartingOrPumpingWindow) {
  FakePlayer player;
  FakeQueue queue;
  queue.on_ready = [&player] { player.playback_error.emplace(); };
  int pumps = 0;
  std::ostringstream errors;
  EXPECT_EQ(RunPlaybackLoop(
                player, queue, std::nullopt, true,
                [&pumps] {
                  ++pumps;
                  return false;
                },
                errors),
            12);
  EXPECT_EQ(pumps, 0);
  EXPECT_FALSE(player.played);
  EXPECT_EQ(errors.str(), "failed\n");
}

TEST(PlaybackLoopTest, ReportsErrorWhenWindowClosesInSameTurn) {
  FakePlayer player;
  FakeQueue queue;
  std::ostringstream errors;
  EXPECT_EQ(RunPlaybackLoop(
                player, queue, std::nullopt, true,
                [&player] {
                  player.playback_error.emplace();
                  return false;
                },
                errors),
            12);
  EXPECT_FALSE(player.played);
  EXPECT_EQ(errors.str(), "failed\n");
}

}
}
