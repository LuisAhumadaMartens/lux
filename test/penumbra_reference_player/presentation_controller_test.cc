#include "penumbra/reference_player/presentation_controller.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <random>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "gtest/gtest.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"

namespace penumbra {
namespace {

constexpr uint32_t kVideo = 1;
constexpr uint32_t kAudio = 2;

using Phase = PresentationPhase;

struct Seen {
  PlayerState state = PlayerState::kReady;
  std::optional<uint32_t> track;

  friend bool operator==(const Seen&, const Seen&) = default;
};

std::vector<Seen> Events(const PresentationDecision& decision) {
  std::vector<Seen> seen;
  seen.reserve(decision.events.size());
  for (const StateChanged& event : decision.events) {
    seen.push_back({.state = event.state, .track = event.track_id});
  }
  return seen;
}

Seen Whole(PlayerState state) { return {.state = state, .track = {}}; }

Seen TrackEnd(uint32_t track) {
  return {.state = PlayerState::kEndOfStream, .track = track};
}

StreamFlowConfig Stream(uint32_t track, StreamType type) {
  return {.track_id = track,
          .type = type,
          .limits = PresentationController::DefaultLimits(type)};
}

PresentationController Make(std::vector<StreamFlowConfig> streams,
                            bool allow_preroll = true) {
  auto created =
      PresentationController::Create(std::move(streams), allow_preroll);
  EXPECT_TRUE(created.ok());
  return *std::move(created);
}

PresentationController MakeAv() {
  return Make(
      {Stream(kVideo, StreamType::kVideo), Stream(kAudio, StreamType::kAudio)});
}

StreamOutputLevel Level(int64_t buffered_ms, size_t units) {
  return {.buffered = TimeDelta::FromMilliseconds(buffered_ms),
          .units = units,
          .input_ended = false,
          .drained = false,
          .underrun = false};
}

StreamOutputLevel Drained(int64_t buffered_ms, size_t units) {
  StreamOutputLevel level = Level(buffered_ms, units);
  level.input_ended = true;
  level.drained = true;
  return level;
}

std::vector<StreamOutputLevel> Levels(const StreamOutputLevel& first) {
  return {first};
}

std::vector<StreamOutputLevel> Levels(const StreamOutputLevel& first,
                                      const StreamOutputLevel& second) {
  return {first, second};
}

std::vector<StreamOutputLevel> Empty() { return {Level(0, 0), Level(0, 0)}; }

std::vector<StreamOutputLevel> Prerolled() {
  return {Level(40, 1), Level(200, 0)};
}

PresentationController Presenting() {
  PresentationController controller = MakeAv();
  static_cast<void>(controller.Update(Prerolled()));
  EXPECT_TRUE(controller.SetRate(1.0).ok());
  static_cast<void>(controller.Update(Prerolled()));
  EXPECT_EQ(controller.Phase(), Phase::kPresenting);
  return controller;
}

TEST(PresentationControllerTest, RejectsInvalidConfigurations) {
  EXPECT_EQ(PresentationController::Create({}, true).status().code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(PresentationController::Create({Stream(kVideo, StreamType::kVideo),
                                            Stream(kVideo, StreamType::kAudio)},
                                           true)
                .status()
                .code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(
      PresentationController::Create({Stream(kVideo, StreamType::kText)}, true)
          .status()
          .code(),
      absl::StatusCode::kInvalidArgument);
  StreamFlowConfig no_preroll = Stream(kAudio, StreamType::kAudio);
  no_preroll.limits.preroll = TimeDelta::Zero();
  EXPECT_FALSE(PresentationController::Create({no_preroll}, true).ok());
  StreamFlowConfig negative = Stream(kAudio, StreamType::kAudio);
  negative.limits.preroll = TimeDelta::FromMilliseconds(-1);
  EXPECT_FALSE(PresentationController::Create({negative}, true).ok());
  StreamFlowConfig unknown = Stream(kAudio, StreamType::kAudio);
  unknown.limits.preroll = TimeDelta::Unknown();
  EXPECT_FALSE(PresentationController::Create({unknown}, true).ok());
  StreamFlowConfig no_watermark = Stream(kAudio, StreamType::kAudio);
  no_watermark.limits.high_watermark = TimeDelta::Zero();
  EXPECT_FALSE(PresentationController::Create({no_watermark}, true).ok());
  StreamFlowConfig endless = Stream(kAudio, StreamType::kAudio);
  endless.limits.high_watermark = TimeDelta::Infinite();
  EXPECT_FALSE(PresentationController::Create({endless}, true).ok());
}

TEST(PresentationControllerTest, RejectsInvalidRates) {
  PresentationController controller = MakeAv();
  EXPECT_EQ(controller.SetRate(-1.0).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(controller.SetRate(std::numeric_limits<double>::infinity()).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(controller.SetRate(std::numeric_limits<double>::quiet_NaN()).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_DOUBLE_EQ(controller.Rate(), 0.0);
  EXPECT_TRUE(controller.SetRate(2.0).ok());
  EXPECT_DOUBLE_EQ(controller.Rate(), 2.0);
}

TEST(PresentationControllerTest, StartsPrerollingWithTheClockHeld) {
  PresentationController controller = MakeAv();
  EXPECT_EQ(controller.Phase(), Phase::kPrerolling);
  EXPECT_FALSE(controller.ClockRunning());
  const PresentationDecision decision = controller.Update(Empty());
  EXPECT_TRUE(decision.events.empty());
  EXPECT_FALSE(decision.clock_running);
  EXPECT_EQ(decision.grantable, (std::vector<uint32_t>{kVideo, kAudio}));
}

TEST(PresentationControllerTest, ReadyNeedsEveryStreamPrerolled) {
  PresentationController controller = MakeAv();
  EXPECT_TRUE(
      controller.Update(Levels(Level(40, 1), Level(199, 0))).events.empty());
  EXPECT_TRUE(
      controller.Update(Levels(Level(0, 0), Level(500, 0))).events.empty());
  EXPECT_EQ(controller.Phase(), Phase::kPrerolling);
  const PresentationDecision ready = controller.Update(Prerolled());
  EXPECT_EQ(Events(ready), (std::vector<Seen>{Whole(PlayerState::kReady)}));
  EXPECT_FALSE(ready.clock_running);
  EXPECT_EQ(controller.Phase(), Phase::kReady);
  EXPECT_TRUE(controller.Update(Prerolled()).events.empty());
}

TEST(PresentationControllerTest, ARateSetWhilePrerollingAppliesOnceReady) {
  PresentationController controller = MakeAv();
  ASSERT_TRUE(controller.SetRate(1.0).ok());
  const PresentationDecision waiting = controller.Update(Empty());
  EXPECT_TRUE(waiting.events.empty());
  EXPECT_FALSE(waiting.clock_running);
  const PresentationDecision started = controller.Update(Prerolled());
  EXPECT_EQ(Events(started),
            (std::vector<Seen>{Whole(PlayerState::kReady),
                               Whole(PlayerState::kPresenting)}));
  EXPECT_TRUE(started.clock_running);
}

TEST(PresentationControllerTest, RateMovesBetweenReadyAndPresenting) {
  PresentationController controller = MakeAv();
  static_cast<void>(controller.Update(Prerolled()));
  ASSERT_TRUE(controller.SetRate(1.5).ok());
  const PresentationDecision started = controller.Update(Prerolled());
  EXPECT_EQ(Events(started),
            (std::vector<Seen>{Whole(PlayerState::kPresenting)}));
  EXPECT_TRUE(started.clock_running);
  ASSERT_TRUE(controller.SetRate(0.5).ok());
  EXPECT_TRUE(controller.Update(Prerolled()).events.empty());
  ASSERT_TRUE(controller.SetRate(0.0).ok());
  const PresentationDecision held = controller.Update(Prerolled());
  EXPECT_EQ(Events(held), (std::vector<Seen>{Whole(PlayerState::kReady)}));
  EXPECT_FALSE(held.clock_running);
}

TEST(PresentationControllerTest, AudioIsTheMasterWhilePresent) {
  const PresentationController controller = MakeAv();
  EXPECT_EQ(controller.MasterTrack(), kAudio);
  const PresentationController video_only =
      Make({Stream(kVideo, StreamType::kVideo)});
  EXPECT_EQ(video_only.MasterTrack(), kVideo);
}

TEST(PresentationControllerTest, AnExhaustedMasterStarvesAndHoldsTheClock) {
  PresentationController controller = Presenting();
  const PresentationDecision starved =
      controller.Update(Levels(Level(80, 2), Level(0, 0)));
  EXPECT_EQ(Events(starved), (std::vector<Seen>{Whole(PlayerState::kStarved)}));
  EXPECT_FALSE(starved.clock_running);
  EXPECT_EQ(controller.Phase(), Phase::kPrerolling);
  EXPECT_TRUE(
      controller.Update(Levels(Level(80, 2), Level(100, 0))).events.empty());
  const PresentationDecision resumed = controller.Update(Prerolled());
  EXPECT_EQ(Events(resumed),
            (std::vector<Seen>{Whole(PlayerState::kReady),
                               Whole(PlayerState::kPresenting)}));
  EXPECT_TRUE(resumed.clock_running);
}

TEST(PresentationControllerTest, ASinkUnderrunStarvesTheMaster) {
  PresentationController controller = Presenting();
  StreamOutputLevel audio = Level(30, 0);
  audio.underrun = true;
  EXPECT_EQ(Events(controller.Update(Levels(Level(80, 2), audio))),
            (std::vector<Seen>{Whole(PlayerState::kStarved)}));
}

TEST(PresentationControllerTest, StarvedPlaybackWaitsAtRateZeroForReady) {
  PresentationController controller = Presenting();
  static_cast<void>(controller.Update(Empty()));
  ASSERT_TRUE(controller.SetRate(0.0).ok());
  EXPECT_TRUE(controller.Update(Empty()).events.empty());
  const PresentationDecision ready = controller.Update(Prerolled());
  EXPECT_EQ(Events(ready), (std::vector<Seen>{Whole(PlayerState::kReady)}));
  EXPECT_FALSE(ready.clock_running);
}

TEST(PresentationControllerTest, LateVideoNeverStarvesWhileAudioIsTheMaster) {
  PresentationController controller = Presenting();
  StreamOutputLevel video = Level(0, 0);
  video.underrun = true;
  for (int update = 0; update < 100; ++update) {
    const PresentationDecision decision =
        controller.Update(Levels(video, Level(400, 0)));
    EXPECT_TRUE(decision.events.empty());
    EXPECT_TRUE(decision.clock_running);
  }
}

TEST(PresentationControllerTest, VideoOnlyPlaybackStarvesOnAnEmptyQueue) {
  PresentationController controller =
      Make({Stream(kVideo, StreamType::kVideo)});
  ASSERT_TRUE(controller.SetRate(1.0).ok());
  static_cast<void>(controller.Update(Levels(Level(40, 1))));
  ASSERT_EQ(controller.Phase(), Phase::kPresenting);
  EXPECT_TRUE(controller.Update(Levels(Level(10, 0))).events.empty());
  EXPECT_EQ(Events(controller.Update(Levels(Level(0, 0)))),
            (std::vector<Seen>{Whole(PlayerState::kStarved)}));
}

TEST(PresentationControllerTest, TheTailAfterInputEndIsNotStarvation) {
  PresentationController controller = Presenting();
  StreamOutputLevel audio = Level(0, 0);
  audio.input_ended = true;
  audio.underrun = true;
  const PresentationDecision decision =
      controller.Update(Levels(Level(80, 2), audio));
  EXPECT_TRUE(decision.events.empty());
  EXPECT_TRUE(decision.clock_running);
}

TEST(PresentationControllerTest, StarvationWinsOverASimultaneousPause) {
  PresentationController controller = Presenting();
  ASSERT_TRUE(controller.SetRate(0.0).ok());
  EXPECT_EQ(Events(controller.Update(Empty())),
            (std::vector<Seen>{Whole(PlayerState::kStarved)}));
  EXPECT_EQ(Events(controller.Update(Prerolled())),
            (std::vector<Seen>{Whole(PlayerState::kReady)}));
}

TEST(PresentationControllerTest, GrantsStopAtTheWatermarkAndTheUnitCap) {
  PresentationController controller = MakeAv();
  EXPECT_EQ(controller.Update(Levels(Level(280, 7), Level(999, 0))).grantable,
            (std::vector<uint32_t>{kVideo, kAudio}));
  EXPECT_EQ(controller.Update(Levels(Level(320, 8), Level(999, 0))).grantable,
            (std::vector<uint32_t>{kAudio}));
  EXPECT_EQ(controller.Update(Levels(Level(1000, 1), Level(1000, 0))).grantable,
            (std::vector<uint32_t>{}));
  EXPECT_EQ(controller.Update(Levels(Level(280, 7), Level(1000, 0))).grantable,
            (std::vector<uint32_t>{kVideo}));
}

TEST(PresentationControllerTest, InputEndClosesGrantsForThatStream) {
  PresentationController controller = MakeAv();
  StreamOutputLevel video = Level(0, 0);
  video.input_ended = true;
  EXPECT_EQ(controller.Update(Levels(video, Level(0, 0))).grantable,
            (std::vector<uint32_t>{kAudio}));
}

TEST(PresentationControllerTest, WithoutPrerollGrantsWaitForARate) {
  PresentationController controller = Make(
      {Stream(kVideo, StreamType::kVideo), Stream(kAudio, StreamType::kAudio)},
      false);
  EXPECT_TRUE(controller.Update(Empty()).grantable.empty());
  ASSERT_TRUE(controller.SetRate(1.0).ok());
  const PresentationDecision decision = controller.Update(Empty());
  EXPECT_EQ(decision.grantable, (std::vector<uint32_t>{kVideo, kAudio}));
  EXPECT_FALSE(decision.clock_running);
}

TEST(PresentationControllerTest, AFullStreamCountsAsPrerolled) {
  StreamFlowConfig video = Stream(kVideo, StreamType::kVideo);
  video.limits.preroll = TimeDelta::FromMilliseconds(500);
  video.limits.max_units = 4;
  PresentationController controller = Make({video});
  EXPECT_TRUE(controller.Update(Levels(Level(100, 3))).events.empty());
  const PresentationDecision full = controller.Update(Levels(Level(133, 4)));
  EXPECT_EQ(Events(full), (std::vector<Seen>{Whole(PlayerState::kReady)}));
  EXPECT_TRUE(full.grantable.empty());
}

TEST(PresentationControllerTest, EndOfStreamFollowsTheLastOutput) {
  PresentationController controller = Presenting();
  EXPECT_TRUE(controller.Update(Levels(Drained(80, 2), Drained(120, 0)))
                  .events.empty());
  const PresentationDecision video_done =
      controller.Update(Levels(Drained(0, 0), Drained(40, 0)));
  EXPECT_EQ(Events(video_done), (std::vector<Seen>{TrackEnd(kVideo)}));
  EXPECT_TRUE(video_done.clock_running);
  const PresentationDecision done =
      controller.Update(Levels(Drained(0, 0), Drained(0, 0)));
  EXPECT_EQ(Events(done), (std::vector<Seen>{
                              TrackEnd(kAudio),
                              Whole(PlayerState::kEndOfStream),
                          }));
  EXPECT_FALSE(done.clock_running);
  EXPECT_TRUE(done.grantable.empty());
  EXPECT_EQ(controller.Phase(), Phase::kEnded);
  EXPECT_EQ(controller.MasterTrack(), std::nullopt);
  const PresentationDecision after = controller.Update(Empty());
  EXPECT_TRUE(after.events.empty());
  EXPECT_TRUE(after.grantable.empty());
  EXPECT_FALSE(after.clock_running);
}

TEST(PresentationControllerTest, HeldOutputDoesNotEndWhileTheClockIsHeld) {
  PresentationController controller = MakeAv();
  const PresentationDecision ready =
      controller.Update(Levels(Drained(80, 2), Drained(300, 0)));
  EXPECT_EQ(Events(ready), (std::vector<Seen>{Whole(PlayerState::kReady)}));
  EXPECT_TRUE(controller.Update(Levels(Drained(80, 2), Drained(300, 0)))
                  .events.empty());
  EXPECT_EQ(controller.Phase(), Phase::kReady);
}

TEST(PresentationControllerTest, VideoBecomesTheMasterWhenAudioEndsFirst) {
  PresentationController controller = Presenting();
  const PresentationDecision audio_done =
      controller.Update(Levels(Level(80, 2), Drained(0, 0)));
  EXPECT_EQ(Events(audio_done), (std::vector<Seen>{TrackEnd(kAudio)}));
  EXPECT_TRUE(audio_done.clock_running);
  EXPECT_EQ(controller.MasterTrack(), kVideo);
  EXPECT_EQ(Events(controller.Update(Levels(Level(0, 0), Drained(0, 0)))),
            (std::vector<Seen>{Whole(PlayerState::kStarved)}));
}

TEST(PresentationControllerTest, ASeekToTheEndEndsWithoutBecomingReady) {
  PresentationController controller = MakeAv();
  const PresentationDecision decision =
      controller.Update(Levels(Drained(0, 0), Drained(0, 0)));
  EXPECT_EQ(Events(decision), (std::vector<Seen>{
                                  TrackEnd(kVideo),
                                  TrackEnd(kAudio),
                                  Whole(PlayerState::kEndOfStream),
                              }));
  EXPECT_EQ(controller.Phase(), Phase::kEnded);
}

TEST(PresentationControllerTest, ResetStartsANewGenerationAndKeepsTheRate) {
  PresentationController controller = Presenting();
  static_cast<void>(controller.Update(Levels(Drained(0, 0), Drained(0, 0))));
  ASSERT_EQ(controller.Phase(), Phase::kEnded);
  controller.Reset();
  EXPECT_EQ(controller.Phase(), Phase::kPrerolling);
  EXPECT_FALSE(controller.ClockRunning());
  EXPECT_EQ(controller.MasterTrack(), kAudio);
  EXPECT_DOUBLE_EQ(controller.Rate(), 1.0);
  const PresentationDecision waiting = controller.Update(Empty());
  EXPECT_TRUE(waiting.events.empty());
  EXPECT_EQ(waiting.grantable, (std::vector<uint32_t>{kVideo, kAudio}));
  EXPECT_EQ(Events(controller.Update(Prerolled())),
            (std::vector<Seen>{Whole(PlayerState::kReady),
                               Whole(PlayerState::kPresenting)}));
}

class EventGrammar {
 public:
  void Reset() {
    phase_ = Phase::kPrerolling;
    track_ended_.assign(2, false);
  }

  void Observe(const PresentationController& controller,
               const PresentationDecision& decision,
               const std::vector<StreamOutputLevel>& levels) {
    for (const StateChanged& event : decision.events) {
      EXPECT_NE(phase_, Phase::kEnded);
      if (event.track_id.has_value()) {
        ObserveTrackEnd(event, levels);
      } else {
        ObservePlayerState(event.state);
      }
    }
    EXPECT_EQ(controller.Phase(), phase_);
    EXPECT_EQ(decision.clock_running, phase_ == Phase::kPresenting);
    for (size_t index = 0; index < levels.size(); ++index) {
      ObserveGrant(decision, levels[index], index);
    }
  }

 private:
  static uint32_t TrackAt(size_t index) { return index == 0 ? kVideo : kAudio; }

  void ObserveTrackEnd(const StateChanged& event,
                       const std::vector<StreamOutputLevel>& levels) {
    EXPECT_EQ(event.state, PlayerState::kEndOfStream);
    const size_t index = *event.track_id == kVideo ? 0U : 1U;
    EXPECT_FALSE(track_ended_[index]);
    EXPECT_TRUE(levels[index].drained);
    track_ended_[index] = true;
  }

  void ObservePlayerState(PlayerState state) {
    switch (state) {
      case PlayerState::kReady:
        EXPECT_TRUE(phase_ == Phase::kPrerolling ||
                    phase_ == Phase::kPresenting);
        phase_ = Phase::kReady;
        return;
      case PlayerState::kPresenting:
        EXPECT_EQ(phase_, Phase::kReady);
        phase_ = Phase::kPresenting;
        return;
      case PlayerState::kStarved:
        EXPECT_EQ(phase_, Phase::kPresenting);
        phase_ = Phase::kPrerolling;
        return;
      case PlayerState::kEndOfStream:
        EXPECT_TRUE(track_ended_[0] && track_ended_[1]);
        phase_ = Phase::kEnded;
        return;
    }
  }

  void ObserveGrant(const PresentationDecision& decision,
                    const StreamOutputLevel& level, size_t index) const {
    const bool grantable =
        std::ranges::find(decision.grantable, TrackAt(index)) !=
        decision.grantable.end();
    if (grantable) {
      EXPECT_NE(phase_, Phase::kEnded);
      EXPECT_FALSE(level.input_ended);
      EXPECT_FALSE(track_ended_[index]);
      return;
    }
    if (phase_ != Phase::kPrerolling || level.input_ended ||
        track_ended_[index]) {
      return;
    }
    const StreamFlowLimits limits = PresentationController::DefaultLimits(
        index == 0 ? StreamType::kVideo : StreamType::kAudio);
    EXPECT_TRUE(level.buffered >= limits.high_watermark ||
                (limits.max_units != 0 && level.units >= limits.max_units));
  }

  Phase phase_ = Phase::kPrerolling;
  std::vector<bool> track_ended_ = std::vector<bool>(2, false);
};

class PresentationGrammarTest : public testing::TestWithParam<uint32_t> {
 protected:
  int Percent() { return percent_(random_); }

  StreamOutputLevel RandomLevel() {
    StreamOutputLevel level =
        Level(Percent() < 20 ? 0 : buffered_(random_),
              Percent() < 20 ? 0U : static_cast<size_t>(units_(random_)));
    level.input_ended = Percent() < 10;
    level.drained = level.input_ended && Percent() < 50;
    level.underrun = Percent() < 5;
    return level;
  }

  std::mt19937 random_{GetParam()};
  std::uniform_int_distribution<int> buffered_{0, 1200};
  std::uniform_int_distribution<int> units_{0, 9};
  std::uniform_int_distribution<int> percent_{0, 99};
};

TEST_P(PresentationGrammarTest, RandomInputsKeepTheEventGrammar) {
  PresentationController controller = MakeAv();
  EventGrammar grammar;
  for (int step = 0; step < 400 && !HasFailure(); ++step) {
    if (Percent() < 15) {
      ASSERT_TRUE(controller.SetRate(Percent() < 50 ? 0.0 : 1.0).ok());
    }
    if (Percent() < 2) {
      controller.Reset();
      grammar.Reset();
    }
    const std::vector<StreamOutputLevel> levels = {RandomLevel(),
                                                   RandomLevel()};
    grammar.Observe(controller, controller.Update(levels), levels);
  }
}

INSTANTIATE_TEST_SUITE_P(Seeds, PresentationGrammarTest,
                         testing::Range<uint32_t>(1, 65));

}
}
