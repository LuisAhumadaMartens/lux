#include "penumbra/reference_player/media_clock.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>

#include "gtest/gtest.h"
#include "penumbra/interface/media_time.h"

namespace penumbra {
namespace {

TEST(MediaClockTest, AdvancesWithRateAndFreezesWhenPaused) {
  MediaClock clock;
  clock.Reset(MediaTime::FromSeconds(3), 0);
  clock.SetRate(1.5, 0);
  clock.SetPaused(false, 0);
  EXPECT_EQ(clock.Now(2'000'000), MediaTime::FromSeconds(6));
  clock.SetPaused(true, 2'000'000);
  EXPECT_EQ(clock.Now(8'000'000), MediaTime::FromSeconds(6));
  clock.SetPaused(false, 8'000'000);
  EXPECT_EQ(clock.Now(10'000'000), MediaTime::FromSeconds(9));
}

TEST(MediaClockTest, AdvancesAtHalfAndDoublePlaybackRates) {
  for (const double rate : {0.5, 2.0}) {
    MediaClock clock;
    clock.Reset(MediaTime::Zero(), 0);
    clock.SetRate(rate, 0);
    clock.SetPaused(false, 0);
    EXPECT_EQ(clock.Now(4'000'000), MediaTime::FromSeconds(4.0 * rate));
  }
}

TEST(MediaClockTest, SaturatesAtFiniteMaximumWhenPositionAndElapsedOverflow) {
  constexpr int64_t kMax = std::numeric_limits<int64_t>::max() - 1;
  MediaClock clock;
  clock.Reset(MediaTime::FromMicroseconds(kMax - 100), 0);
  clock.SetRate(1.0, 0);
  clock.SetPaused(false, 0);
  EXPECT_EQ(clock.Now(200), MediaTime::FromMicroseconds(kMax));
  EXPECT_EQ(clock.Now(201), MediaTime::FromMicroseconds(kMax));
}

TEST(MediaClockTest, LargeAdvanceFromNegativePositionDoesNotSaturateEarly) {
  constexpr int64_t kQuarterRange = int64_t{1} << 62;
  MediaClock clock;
  clock.Reset(MediaTime::FromMicroseconds(-kQuarterRange), 0);
  clock.SetRate(2.0, 0);
  clock.SetPaused(false, 0);
  EXPECT_EQ(clock.Now(kQuarterRange),
            MediaTime::FromMicroseconds(kQuarterRange));
  EXPECT_EQ(clock.Now(kQuarterRange + (int64_t{1} << 50)),
            MediaTime::FromMicroseconds(kQuarterRange + (int64_t{1} << 51)));
  EXPECT_EQ(
      clock.Now(std::numeric_limits<int64_t>::max() - 1),
      MediaTime::FromMicroseconds(std::numeric_limits<int64_t>::max() - 1));
}

TEST(MediaClockTest, ElapsedTimeAcrossSignedRangePreservesHalfRate) {
  constexpr int64_t kStart = std::numeric_limits<int64_t>::min();
  constexpr int64_t kHalfRange = int64_t{1} << 62;
  MediaClock clock;
  clock.Reset(MediaTime::Zero(), kStart);
  clock.SetRate(0.5, kStart);
  clock.SetPaused(false, kStart);
  EXPECT_EQ(clock.Now(0), MediaTime::FromMicroseconds(kHalfRange));
  EXPECT_EQ(
      clock.Now(std::numeric_limits<int64_t>::max()),
      MediaTime::FromMicroseconds(std::numeric_limits<int64_t>::max() - 1));
}

TEST(MediaClockTest, ReanchoringAudioAcrossSignedRangePreservesElapsedTime) {
  constexpr int64_t kStart = std::numeric_limits<int64_t>::min();
  constexpr int64_t kHalfRange = int64_t{1} << 62;
  MediaClock clock;
  clock.Reset(MediaTime::Zero(), kStart);
  clock.SetRate(0.5, kStart);
  clock.SetPaused(false, kStart);
  clock.UpdateAudio({.media_time = MediaTime::Zero(),
                     .output_latency = TimeDelta::Zero(),
                     .audio_offset = TimeDelta::Zero(),
                     .observed_at_us = kStart},
                    0);
  EXPECT_EQ(clock.Now(0), MediaTime::FromMicroseconds(kHalfRange));
  clock.SetRate(1.0, 0);
  EXPECT_EQ(clock.Now(1024), MediaTime::FromMicroseconds(kHalfRange + 1024));
}

TEST(MediaClockTest, OverflowingRateProductKeepsAnchorAndSaturates) {
  MediaClock clock;
  clock.Reset(MediaTime::FromSeconds(1), 0);
  clock.SetRate(std::numeric_limits<double>::max(), 0);
  clock.SetResampleRatio(2.0, 0);
  clock.SetPaused(false, 0);
  EXPECT_EQ(clock.Now(0), MediaTime::FromSeconds(1));
  EXPECT_EQ(clock.Now(1), MediaTime::FromMicroseconds(
                              std::numeric_limits<int64_t>::max() - 1));
}

TEST(MediaClockTest, ExtremeForwardAudioDifferenceResynchronises) {
  constexpr int64_t kMax = std::numeric_limits<int64_t>::max() - 1;
  constexpr int64_t kMin = std::numeric_limits<int64_t>::min() + 2;
  MediaClock clock;
  clock.Reset(MediaTime::FromMicroseconds(kMin), 0);
  clock.SetRate(1.0, 0);
  clock.SetPaused(false, 0);
  clock.UpdateAudio({.media_time = MediaTime::FromMicroseconds(kMax),
                     .output_latency = TimeDelta::Zero(),
                     .audio_offset = TimeDelta::Zero(),
                     .observed_at_us = 0},
                    0);
  EXPECT_EQ(clock.Now(0), MediaTime::FromMicroseconds(kMax));
}

TEST(MediaClockTest, ExtremeBackwardAudioDifferenceHoldsTheClock) {
  constexpr int64_t kPosition = int64_t{1} << 62;
  constexpr int64_t kMin = std::numeric_limits<int64_t>::min() + 2;
  MediaClock clock;
  clock.Reset(MediaTime::FromMicroseconds(kPosition), 0);
  clock.SetRate(1.0, 0);
  clock.SetPaused(false, 0);
  clock.UpdateAudio({.media_time = MediaTime::FromMicroseconds(kMin),
                     .output_latency = TimeDelta::Zero(),
                     .audio_offset = TimeDelta::Zero(),
                     .observed_at_us = 0},
                    0);
  EXPECT_EQ(clock.Now(1000), MediaTime::FromMicroseconds(kPosition));
}

TEST(MediaClockTest, ExtremeInterpolatedAudioDifferenceDoesNotWrapCorrection) {
  constexpr int64_t kMax = std::numeric_limits<int64_t>::max() - 1;
  constexpr int64_t kMin = std::numeric_limits<int64_t>::min() + 2;
  MediaClock clock;
  clock.Reset(MediaTime::FromMicroseconds(kMax - 1000), 0);
  clock.SetRate(1.0, 0);
  clock.UpdateAudio({.media_time = MediaTime::FromMicroseconds(kMin),
                     .output_latency = TimeDelta::Zero(),
                     .audio_offset = TimeDelta::Zero(),
                     .observed_at_us = 0},
                    0);
  clock.SetPaused(false, 0);
  EXPECT_EQ(clock.Now(1000), MediaTime::FromMicroseconds(kMax - 2));
}

TEST(MediaClockTest, ExtremeRateKeepsAudioCorrectionFinite) {
  constexpr int64_t kMax = std::numeric_limits<int64_t>::max() - 1;
  MediaClock clock;
  clock.Reset(MediaTime::Zero(), 0);
  clock.UpdateAudio({.media_time = MediaTime::Zero(),
                     .output_latency = TimeDelta::Zero(),
                     .audio_offset = TimeDelta::Zero(),
                     .observed_at_us = 0},
                    0);
  clock.SetRate(std::numeric_limits<double>::max(), 0);
  clock.SetPaused(false, 0);
  EXPECT_EQ(clock.Now(0), MediaTime::Zero());
  EXPECT_EQ(clock.Now(1), MediaTime::FromMicroseconds(kMax));
  clock.UpdateAudio({.media_time = MediaTime::FromMicroseconds(kMax),
                     .output_latency = TimeDelta::Zero(),
                     .audio_offset = TimeDelta::Zero(),
                     .observed_at_us = 1},
                    1);
  EXPECT_EQ(clock.Now(1), MediaTime::FromMicroseconds(kMax));
}

TEST(MediaClockTest, ExtremeAudioCompensationDoesNotWrap) {
  constexpr int64_t kMax = std::numeric_limits<int64_t>::max() - 1;
  MediaClock clock;
  clock.Reset(MediaTime::Zero(), 0);
  clock.SetRate(1.0, 0);
  clock.SetPaused(false, 0);
  clock.UpdateAudio({.media_time = MediaTime::FromSeconds(1),
                     .output_latency = TimeDelta::FromMicroseconds(kMax),
                     .audio_offset = TimeDelta::FromMicroseconds(kMax),
                     .observed_at_us = 0},
                    0);
  EXPECT_EQ(clock.Now(0), MediaTime::Zero());
  EXPECT_EQ(clock.Now(1000), MediaTime::Zero());
}

TEST(MediaClockTest, ExtremeNegativeAudioCompensationSaturatesForward) {
  constexpr int64_t kMin = std::numeric_limits<int64_t>::min() + 2;
  constexpr int64_t kMax = std::numeric_limits<int64_t>::max() - 1;
  MediaClock clock;
  clock.Reset(MediaTime::Zero(), 0);
  clock.SetRate(1.0, 0);
  clock.SetPaused(false, 0);
  clock.UpdateAudio({.media_time = MediaTime::FromSeconds(1),
                     .output_latency = TimeDelta::FromMicroseconds(kMin),
                     .audio_offset = TimeDelta::FromMicroseconds(kMin),
                     .observed_at_us = 0},
                    0);
  EXPECT_EQ(clock.Now(0), MediaTime::FromMicroseconds(kMax));
}

TEST(MediaClockTest, ExtremeCompensationPreservesRepresentableAudiblePosition) {
  constexpr int64_t kMax = std::numeric_limits<int64_t>::max() - 1;
  constexpr int64_t kMin = std::numeric_limits<int64_t>::min() + 2;
  for (const int64_t sample : {kMax, kMin}) {
    MediaClock clock;
    clock.Reset(MediaTime::FromMicroseconds(kMin), 0);
    clock.SetRate(1.0, 0);
    clock.SetPaused(false, 0);
    clock.UpdateAudio({.media_time = MediaTime::FromMicroseconds(sample),
                       .output_latency = TimeDelta::FromMicroseconds(sample),
                       .audio_offset = TimeDelta::FromMicroseconds(sample),
                       .observed_at_us = 0},
                      0);
    EXPECT_EQ(clock.Now(0), MediaTime::FromMicroseconds(-sample));
  }
}

TEST(MediaClockTest, SampleAgeCancelsAnOutOfRangeCompensatedPosition) {
  constexpr int64_t kMin = std::numeric_limits<int64_t>::min() + 2;
  MediaClock clock;
  clock.Reset(MediaTime::FromMicroseconds(kMin), 0);
  clock.SetRate(1.0, 0);
  clock.SetPaused(false, 0);
  clock.UpdateAudio({.media_time = MediaTime::FromMicroseconds(kMin),
                     .output_latency = TimeDelta::FromSeconds(1),
                     .audio_offset = TimeDelta::Zero(),
                     .observed_at_us = 0},
                    1'000'000);
  EXPECT_EQ(clock.Now(1'001'000),
            MediaTime::FromMicroseconds(kMin + 1'000'000));
}

TEST(MediaClockTest, ExtremeLatencySlewCrossesZeroWithoutOverflow) {
  constexpr int64_t kCompensation = (int64_t{1} << 62) + 1024;
  MediaClock clock;
  clock.Reset(MediaTime::Zero(), 0);
  clock.SetRate(1.0, 0);
  clock.SetPaused(false, 0);
  clock.UpdateAudio(
      {.media_time = MediaTime::FromMicroseconds(kCompensation),
       .output_latency = TimeDelta::FromMicroseconds(kCompensation),
       .audio_offset = TimeDelta::Zero(),
       .observed_at_us = 0},
      0);
  clock.SlewAudioLatency(TimeDelta::FromMicroseconds(-kCompensation),
                         TimeDelta::Zero(), 0, TimeDelta::FromMicroseconds(4));
  EXPECT_EQ(clock.Now(2), MediaTime::FromMicroseconds(kCompensation + 2));
  EXPECT_EQ(clock.Now(4), MediaTime::FromMicroseconds(
                              std::numeric_limits<int64_t>::max() - 1));
}

TEST(MediaClockTest, RetargetsSlewFromACompensationBelowTheSignedRange) {
  constexpr int64_t kMax = std::numeric_limits<int64_t>::max() - 1;
  constexpr int64_t kMin = std::numeric_limits<int64_t>::min() + 2;
  constexpr int64_t kHalfRange = kMax / 2;
  constexpr int64_t kQuarterRange = kMax / 4;
  MediaClock clock;
  clock.Reset(MediaTime::FromMicroseconds(kMin), 0);
  clock.SetRate(1.0, 0);
  clock.SetPaused(false, 0);
  clock.UpdateAudio({.media_time = MediaTime::FromMicroseconds(kMin),
                     .output_latency = TimeDelta::Zero(),
                     .audio_offset = TimeDelta::Zero(),
                     .observed_at_us = 0},
                    0);
  const auto latency = TimeDelta::FromMicroseconds(kMin);
  const auto duration = TimeDelta::FromMicroseconds(4);
  clock.SlewAudioLatency(latency, latency, 0, duration);
  EXPECT_EQ(clock.Now(3), MediaTime::FromMicroseconds(kHalfRange + 3));
  clock.SlewAudioLatency(latency, latency, 3, duration);
  EXPECT_EQ(clock.Now(3), MediaTime::FromMicroseconds(kHalfRange + 3));
  EXPECT_EQ(clock.Now(5),
            MediaTime::FromMicroseconds(kHalfRange + kQuarterRange + 5));
  EXPECT_EQ(clock.Now(7), MediaTime::FromMicroseconds(kMax));
}

TEST(MediaClockTest, LatencySlewCancelsAnOutOfRangeClockAdvance) {
  constexpr int64_t kMax = std::numeric_limits<int64_t>::max() - 1;
  const auto start = MediaTime::FromMicroseconds(kMax - 100);
  MediaClock clock;
  clock.Reset(start, 0);
  clock.SetRate(2.0, 0);
  clock.SetPaused(false, 0);
  clock.UpdateAudio({.media_time = start,
                     .output_latency = TimeDelta::Zero(),
                     .audio_offset = TimeDelta::Zero(),
                     .observed_at_us = 0},
                    0);
  clock.SlewAudioLatency(TimeDelta::FromMicroseconds(120), TimeDelta::Zero(), 0,
                         TimeDelta::FromMicroseconds(150));
  EXPECT_EQ(clock.Now(75), MediaTime::FromMicroseconds(kMax - 70));
}

TEST(MediaClockTest, AppliesLatencyAndAudioOffsetToTheAudiblePosition) {
  MediaClock clock;
  clock.Reset(MediaTime::FromMicroseconds(1'850'000), 2'000'000);
  clock.SetRate(1.0, 2'000'000);
  clock.SetPaused(false, 2'000'000);
  clock.UpdateAudio({.media_time = MediaTime::FromSeconds(2),
                     .output_latency = TimeDelta::FromMilliseconds(100),
                     .audio_offset = TimeDelta::FromMilliseconds(50),
                     .observed_at_us = 2'000'000},
                    2'000'000);
  EXPECT_EQ(clock.Now(2'000'000), MediaTime::FromMicroseconds(1'850'000));
  EXPECT_EQ(clock.Now(3'000'000), MediaTime::FromMicroseconds(2'850'000));
}

TEST(MediaClockTest, ConvertsAudioDelayToMediaTimeAtHalfAndDoubleSpeed) {
  struct Case {
    double rate;
    int64_t offset_ms;
    int64_t after_update_us;
    int64_t after_interpolation_us;
  };
  constexpr auto kCases =
      std::to_array<Case>({{.rate = 0.5,
                            .offset_ms = 40,
                            .after_update_us = 930'000,
                            .after_interpolation_us = 940'000},
                           {.rate = 2.0,
                            .offset_ms = 40,
                            .after_update_us = 720'000,
                            .after_interpolation_us = 760'000},
                           {.rate = 2.0,
                            .offset_ms = -160,
                            .after_update_us = 1'120'000,
                            .after_interpolation_us = 1'160'000}});
  for (const auto& entry : kCases) {
    SCOPED_TRACE(entry.rate);
    SCOPED_TRACE(entry.offset_ms);
    MediaClock clock;
    clock.Reset(MediaTime::Zero(), 0);
    clock.SetRate(entry.rate, 0);
    clock.SetPaused(false, 0);
    EXPECT_TRUE(clock.UpdateAudio(
        {.media_time = MediaTime::FromSeconds(1),
         .output_latency = TimeDelta::FromMilliseconds(120),
         .audio_offset = TimeDelta::FromMilliseconds(entry.offset_ms),
         .observed_at_us = 0},
        20'000));
    EXPECT_EQ(clock.Now(20'000),
              MediaTime::FromMicroseconds(entry.after_update_us));
    EXPECT_EQ(clock.Now(40'000),
              MediaTime::FromMicroseconds(entry.after_interpolation_us));
  }
}

TEST(MediaClockTest, KeepsQueuedAudioAtItsOwnRateAcrossAPlaybackRateChange) {
  struct Case {
    double queued_rate;
    double new_rate;
  };
  constexpr auto kCases =
      std::to_array<Case>({{.queued_rate = 2.0, .new_rate = 0.5},
                           {.queued_rate = 0.5, .new_rate = 2.0}});
  constexpr int64_t kLatencyUs = 120'000;
  for (const auto& entry : kCases) {
    SCOPED_TRACE(entry.queued_rate);
    const auto media = [&](double position_ms) {
      return MediaTime::FromMicroseconds(
          static_cast<int64_t>(std::llround(position_ms * 1000.0)));
    };
    const auto update = [&](double position_ms, int64_t observed_us) {
      return AudioClockUpdate{
          .media_time = media(position_ms),
          .output_latency = TimeDelta::FromMicroseconds(kLatencyUs),
          .audio_offset = TimeDelta::Zero(),
          .observed_at_us = observed_us};
    };
    MediaClock clock;
    clock.Reset(MediaTime::Zero(), 0);
    clock.SetRate(entry.queued_rate, 0);
    clock.SetPaused(false, 0);
    EXPECT_TRUE(clock.UpdateAudio(update(1000, 0), 0, entry.queued_rate));
    EXPECT_EQ(clock.Now(0), media(1000 - (120 * entry.queued_rate)));

    clock.SetRate(entry.new_rate, 5'000);
    const double queued_at_10 = 1000 + (10 * entry.queued_rate);
    EXPECT_FALSE(clock.UpdateAudio(update(queued_at_10, 10'000), 10'000,
                                   entry.queued_rate));
    EXPECT_EQ(clock.Now(10'000),
              media(queued_at_10 - (120 * entry.queued_rate)));

    const double queued_at_100 = 1000 + (100 * entry.queued_rate);
    EXPECT_FALSE(clock.UpdateAudio(update(queued_at_100, 100'000), 100'000,
                                   entry.new_rate));
    EXPECT_EQ(clock.Now(100'000),
              media(queued_at_100 - (120 * entry.queued_rate)));
    EXPECT_EQ(clock.Now(220'000), media(queued_at_100));
    EXPECT_EQ(clock.Now(320'000),
              media(queued_at_100 + (100 * entry.new_rate)));
  }
}

TEST(MediaClockTest, AudioWithoutAnObservedRateFollowsTheClockRate) {
  MediaClock clock;
  clock.Reset(MediaTime::Zero(), 0);
  clock.SetRate(2.0, 0);
  clock.SetPaused(false, 0);
  EXPECT_TRUE(
      clock.UpdateAudio({.media_time = MediaTime::FromSeconds(1),
                         .output_latency = TimeDelta::FromMilliseconds(120),
                         .audio_offset = TimeDelta::Zero(),
                         .observed_at_us = 0},
                        0));
  clock.SetRate(0.5, 5'000);
  EXPECT_FALSE(
      clock.UpdateAudio({.media_time = MediaTime::FromMilliseconds(830),
                         .output_latency = TimeDelta::FromMilliseconds(120),
                         .audio_offset = TimeDelta::Zero(),
                         .observed_at_us = 5'000},
                        5'000));
  EXPECT_EQ(clock.Now(5'000), MediaTime::FromMilliseconds(770));
}

TEST(MediaClockTest, ForgetsTheObservedRateWhenAudioStopsDrivingTheClock) {
  MediaClock clock;
  clock.Reset(MediaTime::Zero(), 0);
  clock.SetRate(2.0, 0);
  clock.SetPaused(false, 0);
  EXPECT_TRUE(clock.UpdateAudio({.media_time = MediaTime::FromSeconds(1),
                                 .output_latency = TimeDelta::Zero(),
                                 .audio_offset = TimeDelta::Zero(),
                                 .observed_at_us = 0},
                                0, 2.0));
  clock.SetAudioActive(false, 0);
  clock.SetRate(0.5, 0);
  EXPECT_EQ(clock.Now(100'000), MediaTime::FromMilliseconds(1050));
}

TEST(MediaClockTest, ScalesLatencySlewByPlaybackRateAndResampleRatio) {
  MediaClock clock;
  clock.Reset(MediaTime::FromSeconds(1), 0);
  clock.SetRate(2.0, 0);
  clock.SetResampleRatio(0.75, 0);
  clock.SetPaused(false, 0);
  EXPECT_FALSE(
      clock.UpdateAudio({.media_time = MediaTime::FromMilliseconds(1300),
                         .output_latency = TimeDelta::FromMilliseconds(200),
                         .audio_offset = TimeDelta::Zero(),
                         .observed_at_us = 0},
                        0));
  const auto new_latency = TimeDelta::FromMilliseconds(100);
  clock.SlewAudioLatency(new_latency, TimeDelta::Zero(), 0,
                         TimeDelta::FromMilliseconds(300));

  EXPECT_EQ(clock.Now(150'000), MediaTime::FromMilliseconds(1300));
  EXPECT_FALSE(
      clock.UpdateAudio({.media_time = MediaTime::FromMilliseconds(1525),
                         .output_latency = new_latency,
                         .audio_offset = TimeDelta::Zero(),
                         .observed_at_us = 150'000},
                        150'000));
  EXPECT_EQ(clock.Now(300'000), MediaTime::FromMilliseconds(1600));
}

TEST(MediaClockTest, RateAndSeekChangesKeepTimeMonotonicUntilReset) {
  MediaClock clock;
  clock.Reset(MediaTime::Zero(), 0);
  clock.SetRate(1.0, 0);
  clock.SetPaused(false, 0);
  int64_t previous = 0;
  for (int64_t step = 1; step <= 2000; ++step) {
    const int64_t now = step * 5'000;
    if (step == 200) {
      clock.SetRate(2.0, now);
    }
    if (step == 500) {
      clock.SetPaused(true, now);
    }
    if (step == 700) {
      clock.SetPaused(false, now);
    }
    if (step == 1200) {
      clock.SetResampleRatio(1.005, now);
    }
    const int64_t current = clock.Now(now).InMicroseconds();
    EXPECT_GE(current, previous);
    previous = current;
  }
  clock.Reset(MediaTime::FromSeconds(1), 10'000'000);
  EXPECT_EQ(clock.Now(10'000'000), MediaTime::FromSeconds(1));
}

TEST(MediaClockTest, AudioPositionInterpolationDoesNotRewind) {
  MediaClock clock;
  clock.Reset(MediaTime::Zero(), 0);
  clock.SetRate(1.0, 0);
  clock.SetPaused(false, 0);
  int64_t previous = 0;
  for (int64_t step = 1; step <= 1000; ++step) {
    const int64_t now = step * 10'000;
    const int64_t reported = (step / 2) * 20'000;
    clock.UpdateAudio({.media_time = MediaTime::FromMicroseconds(reported),
                       .output_latency = TimeDelta::FromMilliseconds(30),
                       .audio_offset = TimeDelta::Zero(),
                       .observed_at_us = now},
                      now);
    const int64_t current = clock.Now(now).InMicroseconds();
    EXPECT_GE(current, previous);
    previous = current;
  }
}

TEST(MediaClockTest, OlderAudioObservationDoesNotReplaceNewerPosition) {
  MediaClock clock;
  clock.Reset(MediaTime::Zero(), 0);
  clock.SetRate(1.0, 0);
  clock.SetPaused(false, 0);
  clock.UpdateAudio({.media_time = MediaTime::FromMilliseconds(200),
                     .output_latency = TimeDelta::Zero(),
                     .audio_offset = TimeDelta::Zero(),
                     .observed_at_us = 200'000},
                    200'000);
  clock.UpdateAudio({.media_time = MediaTime::FromSeconds(5),
                     .output_latency = TimeDelta::FromMilliseconds(50),
                     .audio_offset = TimeDelta::Zero(),
                     .observed_at_us = 100'000},
                    210'000);
  EXPECT_EQ(clock.Now(210'000), MediaTime::FromMilliseconds(210));
  EXPECT_EQ(clock.Now(300'000), MediaTime::FromMilliseconds(300));
}

TEST(MediaClockTest, ResetRejectsObservationsFromBeforeSeek) {
  MediaClock clock;
  clock.Reset(MediaTime::Zero(), 0);
  clock.SetRate(1.0, 0);
  clock.SetPaused(false, 0);
  clock.UpdateAudio({.media_time = MediaTime::FromSeconds(5),
                     .output_latency = TimeDelta::Zero(),
                     .audio_offset = TimeDelta::Zero(),
                     .observed_at_us = 5'000'000},
                    5'000'000);
  clock.Reset(MediaTime::Zero(), 6'000'000);
  clock.SetPaused(false, 6'000'000);
  clock.UpdateAudio({.media_time = MediaTime::FromMilliseconds(200),
                     .output_latency = TimeDelta::Zero(),
                     .audio_offset = TimeDelta::Zero(),
                     .observed_at_us = 5'900'000},
                    6'000'000);
  EXPECT_EQ(clock.Now(6'000'000), MediaTime::Zero());
  clock.UpdateAudio({.media_time = MediaTime::FromMilliseconds(200),
                     .output_latency = TimeDelta::Zero(),
                     .audio_offset = TimeDelta::Zero(),
                     .observed_at_us = 6'100'000},
                    6'100'000);
  EXPECT_EQ(clock.Now(6'100'000), MediaTime::FromMilliseconds(200));
}

TEST(MediaClockTest, ResyncBoundsAreWallTimeAtTheAudibleRate) {
  for (const double rate : {0.5, 1.0, 2.0}) {
    for (const int lag_ms : {-41, -40, 60, 61}) {
      SCOPED_TRACE(::testing::Message()
                   << "rate " << rate << " lag " << lag_ms);
      MediaClock clock;
      clock.Reset(MediaTime::FromSeconds(1), 0);
      clock.SetRate(1.0, 0);
      clock.SetPaused(false, 0);
      const MediaTime audio = MediaTime::FromMicroseconds(
          1'000'000 - static_cast<int64_t>(lag_ms * 1000 * rate));
      EXPECT_EQ(clock.UpdateAudio({.media_time = audio,
                                   .output_latency = TimeDelta::Zero(),
                                   .audio_offset = TimeDelta::Zero(),
                                   .observed_at_us = 0},
                                  0, rate),
                lag_ms < -40 || lag_ms > 60);
    }
  }
}

TEST(MediaClockTest, ResyncUsesTheQueuedRateAcrossAnAudioRateChange) {
  for (const int latency_ms : {50, 70}) {
    SCOPED_TRACE(latency_ms);
    MediaClock clock;
    clock.Reset(MediaTime::FromSeconds(1), 0);
    clock.SetRate(0.5, 0);
    clock.SetPaused(false, 0);
    EXPECT_FALSE(
        clock.UpdateAudio({.media_time = MediaTime::FromMilliseconds(995),
                           .output_latency = TimeDelta::Zero(),
                           .audio_offset = TimeDelta::Zero(),
                           .observed_at_us = 0},
                          0, 0.5));
    clock.SetRate(2.0, 10'000);
    EXPECT_EQ(clock.UpdateAudio(
                  {.media_time = MediaTime::FromSeconds(1),
                   .output_latency = TimeDelta::FromMilliseconds(latency_ms),
                   .audio_offset = TimeDelta::Zero(),
                   .observed_at_us = 10'000},
                  10'000, 2.0),
              latency_ms == 70);
  }
}

TEST(MediaClockTest, BackwardAudioResyncHoldsUntilAudioCatchesUp) {
  MediaClock clock;
  clock.Reset(MediaTime::Zero(), 0);
  clock.SetRate(1.0, 0);
  clock.SetPaused(false, 0);
  clock.UpdateAudio({.media_time = MediaTime::FromMilliseconds(100),
                     .output_latency = TimeDelta::Zero(),
                     .audio_offset = TimeDelta::Zero(),
                     .observed_at_us = 100'000},
                    100'000);
  clock.UpdateAudio({.media_time = MediaTime::FromMilliseconds(100),
                     .output_latency = TimeDelta::Zero(),
                     .audio_offset = TimeDelta::Zero(),
                     .observed_at_us = 200'000},
                    200'000);
  EXPECT_EQ(clock.Now(250'000), MediaTime::FromMilliseconds(200));
  clock.UpdateAudio({.media_time = MediaTime::FromMilliseconds(150),
                     .output_latency = TimeDelta::Zero(),
                     .audio_offset = TimeDelta::Zero(),
                     .observed_at_us = 250'000},
                    250'000);
  EXPECT_EQ(clock.Now(300'000), MediaTime::FromMilliseconds(200));
  EXPECT_EQ(clock.Now(350'000), MediaTime::FromMilliseconds(250));
  clock.UpdateAudio({.media_time = MediaTime::FromMilliseconds(250),
                     .output_latency = TimeDelta::Zero(),
                     .audio_offset = TimeDelta::Zero(),
                     .observed_at_us = 350'000},
                    350'000);
  EXPECT_EQ(clock.Now(400'000), MediaTime::FromMilliseconds(300));
}

TEST(MediaClockTest, DisablingAudioReleasesBackwardResyncHold) {
  MediaClock clock;
  clock.Reset(MediaTime::Zero(), 0);
  clock.SetRate(1.0, 0);
  clock.SetPaused(false, 0);
  clock.UpdateAudio({.media_time = MediaTime::Zero(),
                     .output_latency = TimeDelta::Zero(),
                     .audio_offset = TimeDelta::Zero(),
                     .observed_at_us = 200'000},
                    200'000);
  EXPECT_EQ(clock.Now(250'000), MediaTime::FromMilliseconds(200));
  clock.SetAudioActive(false, 250'000);
  EXPECT_EQ(clock.Now(300'000), MediaTime::FromMilliseconds(250));
}

TEST(MediaClockTest, BackwardResyncHoldExcludesPausedTime) {
  MediaClock clock;
  clock.Reset(MediaTime::Zero(), 0);
  clock.SetRate(1.0, 0);
  clock.SetPaused(false, 0);
  clock.UpdateAudio({.media_time = MediaTime::Zero(),
                     .output_latency = TimeDelta::Zero(),
                     .audio_offset = TimeDelta::Zero(),
                     .observed_at_us = 200'000},
                    200'000);
  clock.SetPaused(true, 250'000);
  clock.SetPaused(false, 2'250'000);
  EXPECT_EQ(clock.Now(2'350'000), MediaTime::FromMilliseconds(200));
  EXPECT_EQ(clock.Now(2'450'000), MediaTime::FromMilliseconds(250));
}

TEST(MediaClockTest, BackwardResyncHoldUsesUpdatedPlaybackRate) {
  MediaClock clock;
  clock.Reset(MediaTime::Zero(), 0);
  clock.SetRate(1.0, 0);
  clock.SetPaused(false, 0);
  clock.UpdateAudio({.media_time = MediaTime::Zero(),
                     .output_latency = TimeDelta::Zero(),
                     .audio_offset = TimeDelta::Zero(),
                     .observed_at_us = 200'000},
                    200'000);
  clock.SetRate(0.0, 250'000);
  clock.SetRate(2.0, 1'250'000);
  EXPECT_EQ(clock.Now(1'300'000), MediaTime::FromMilliseconds(200));
  EXPECT_EQ(clock.Now(1'350'000), MediaTime::FromMilliseconds(250));
}

TEST(MediaClockTest, SeekClearsBackwardResyncHold) {
  MediaClock clock;
  clock.Reset(MediaTime::Zero(), 0);
  clock.SetRate(1.0, 0);
  clock.SetPaused(false, 0);
  clock.UpdateAudio({.media_time = MediaTime::Zero(),
                     .output_latency = TimeDelta::Zero(),
                     .audio_offset = TimeDelta::Zero(),
                     .observed_at_us = 200'000},
                    200'000);
  clock.Reset(MediaTime::FromSeconds(1), 250'000);
  clock.SetPaused(false, 250'000);
  EXPECT_EQ(clock.Now(300'000), MediaTime::FromMilliseconds(1050));
}

TEST(MediaClockTest, FutureAudioObservationDoesNotReleaseResyncHold) {
  MediaClock clock;
  clock.Reset(MediaTime::Zero(), 0);
  clock.SetRate(1.0, 0);
  clock.SetPaused(false, 0);
  clock.UpdateAudio({.media_time = MediaTime::Zero(),
                     .output_latency = TimeDelta::Zero(),
                     .audio_offset = TimeDelta::Zero(),
                     .observed_at_us = 300'000},
                    200'000);
  EXPECT_EQ(clock.Now(250'000), MediaTime::FromMilliseconds(200));
}

TEST(MediaClockTest, FrequentAudioUpdatesPreserveElapsedMediaTime) {
  for (const double drift : {0.9999, 1.0, 1.0001}) {
    MediaClock clock;
    clock.Reset(MediaTime::Zero(), 0);
    clock.SetRate(1.0, 0);
    clock.SetPaused(false, 0);
    int64_t previous = 0;
    for (int64_t now = 10'000; now <= 600'000'000; now += 10'000) {
      const auto audible = static_cast<int64_t>(
          static_cast<long double>(now) * static_cast<long double>(drift));
      clock.UpdateAudio({.media_time = MediaTime::FromMicroseconds(audible),
                         .output_latency = TimeDelta::Zero(),
                         .audio_offset = TimeDelta::Zero(),
                         .observed_at_us = now},
                        now);
      const int64_t actual = clock.Now(now).InMicroseconds();
      EXPECT_GE(actual, previous);
      EXPECT_NEAR(actual, audible, 1'000);
      previous = actual;
    }
  }
}

TEST(MediaClockTest, TracksOneHundredPartsPerMillionAudioDrift) {
  MediaClock clock;
  clock.Reset(MediaTime::Zero(), 20'000);
  clock.SetRate(1.0, 20'000);
  clock.SetPaused(false, 20'000);
  for (int64_t now = 20'000; now <= 600'020'000; now += 10'000) {
    const auto media_us = static_cast<int64_t>(
        (static_cast<long double>(now - 20'000) * 1.0001L) + 20'000);
    clock.UpdateAudio({.media_time = MediaTime::FromMicroseconds(media_us),
                       .output_latency = TimeDelta::FromMilliseconds(20),
                       .audio_offset = TimeDelta::Zero(),
                       .observed_at_us = now},
                      now);
  }
  EXPECT_NEAR(clock.Now(600'020'000).InMicroseconds(), 600'060'000, 1'000);
}

TEST(MediaClockTest, RouteLatencyChangeSlewsWithoutRewinding) {
  MediaClock clock;
  clock.Reset(MediaTime::Zero(), 20'000);
  clock.SetRate(1.0, 20'000);
  clock.SetPaused(false, 20'000);
  clock.UpdateAudio({.media_time = MediaTime::FromMilliseconds(20),
                     .output_latency = TimeDelta::FromMilliseconds(20),
                     .audio_offset = TimeDelta::Zero(),
                     .observed_at_us = 20'000},
                    20'000);
  const int64_t before = clock.Now(120'000).InMicroseconds();
  clock.SlewAudioLatency(TimeDelta::FromMilliseconds(120), TimeDelta::Zero(),
                         120'000, TimeDelta::FromMilliseconds(300));
  int64_t previous = clock.Now(120'000).InMicroseconds();
  EXPECT_GE(previous, before);
  for (int64_t now = 130'000; now <= 420'000; now += 10'000) {
    const int64_t current = clock.Now(now).InMicroseconds();
    EXPECT_GE(current, previous);
    previous = current;
  }
}

TEST(MediaClockTest, LatencySlewExtendsPastLastRepresentableTimestamp) {
  constexpr int64_t kStart = std::numeric_limits<int64_t>::max() - 1;
  MediaClock clock;
  clock.Reset(MediaTime::FromSeconds(1), kStart);
  clock.SetRate(1.0, kStart);
  clock.SetPaused(false, kStart);
  clock.UpdateAudio({.media_time = MediaTime::FromMicroseconds(1'000'004),
                     .output_latency = TimeDelta::FromMicroseconds(4),
                     .audio_offset = TimeDelta::Zero(),
                     .observed_at_us = kStart},
                    kStart);
  clock.SlewAudioLatency(TimeDelta::Zero(), TimeDelta::Zero(), kStart,
                         TimeDelta::FromMicroseconds(4));
  EXPECT_EQ(clock.Now(kStart), MediaTime::FromSeconds(1));
  EXPECT_EQ(clock.Now(std::numeric_limits<int64_t>::max()),
            MediaTime::FromMicroseconds(1'000'002));
}

TEST(MediaClockTest, CompletedLatencySlewAcrossSignedTimestampRange) {
  constexpr int64_t kStart = std::numeric_limits<int64_t>::min();
  MediaClock clock;
  clock.Reset(MediaTime::FromSeconds(1), kStart);
  clock.SetRate(1e-18, kStart);
  clock.SetPaused(false, kStart);
  clock.UpdateAudio({.media_time = MediaTime::FromSeconds(1),
                     .output_latency = TimeDelta::FromMicroseconds(4),
                     .audio_offset = TimeDelta::Zero(),
                     .observed_at_us = kStart},
                    kStart);
  clock.SlewAudioLatency(TimeDelta::Zero(), TimeDelta::Zero(), kStart,
                         TimeDelta::FromMicroseconds(100));
  EXPECT_EQ(clock.Now(std::numeric_limits<int64_t>::max()),
            MediaTime::FromMicroseconds(1'000'018));
}

TEST(MediaClockTest, RouteLatencySlewTracksUpdatesAndReachesTarget) {
  for (const int64_t target_latency : {100'000, 300'000}) {
    MediaClock clock;
    clock.Reset(MediaTime::FromSeconds(1), 0);
    clock.SetRate(1.0, 0);
    clock.SetPaused(false, 0);
    clock.UpdateAudio({.media_time = MediaTime::FromMilliseconds(1200),
                       .output_latency = TimeDelta::FromMilliseconds(200),
                       .audio_offset = TimeDelta::Zero(),
                       .observed_at_us = 0},
                      0);
    clock.SlewAudioLatency(TimeDelta::FromMicroseconds(target_latency),
                           TimeDelta::Zero(), 100'000,
                           TimeDelta::FromMilliseconds(200));
    for (int64_t now = 110'000; now <= 400'000; now += 10'000) {
      clock.UpdateAudio(
          {.media_time = MediaTime::FromMicroseconds(1'200'000 + now),
           .output_latency = TimeDelta::FromMicroseconds(target_latency),
           .audio_offset = TimeDelta::Zero(),
           .observed_at_us = now},
          now);
      const int64_t progress = std::min(now - 100'000, int64_t{200'000});
      const int64_t expected =
          1'000'000 + now - ((target_latency - 200'000) * progress / 200'000);
      EXPECT_NEAR(clock.Now(now).InMicroseconds(), expected, 10) << now;
    }
  }
}

TEST(MediaClockTest, RetargetingLatencySlewStartsAtCurrentCompensation) {
  MediaClock clock;
  clock.Reset(MediaTime::FromSeconds(1), 0);
  clock.SetRate(1.0, 0);
  clock.SetPaused(false, 0);
  clock.UpdateAudio({.media_time = MediaTime::FromMilliseconds(1200),
                     .output_latency = TimeDelta::FromMilliseconds(200),
                     .audio_offset = TimeDelta::Zero(),
                     .observed_at_us = 0},
                    0);
  clock.SlewAudioLatency(TimeDelta::FromMilliseconds(300), TimeDelta::Zero(), 0,
                         TimeDelta::FromMilliseconds(200));
  EXPECT_EQ(clock.Now(100'000), MediaTime::FromMilliseconds(1050));
  clock.SlewAudioLatency(TimeDelta::FromMilliseconds(100), TimeDelta::Zero(),
                         100'000, TimeDelta::FromMilliseconds(200));
  EXPECT_EQ(clock.Now(100'000), MediaTime::FromMilliseconds(1050));
  EXPECT_EQ(clock.Now(200'000), MediaTime::FromMilliseconds(1225));
  EXPECT_EQ(clock.Now(300'000), MediaTime::FromMilliseconds(1400));
}

TEST(MediaClockTest, CompletedLatencySlewUsesSubsequentAudioLatency) {
  MediaClock clock;
  clock.Reset(MediaTime::FromSeconds(1), 0);
  clock.SetRate(1.0, 0);
  clock.SetPaused(false, 0);
  clock.UpdateAudio({.media_time = MediaTime::FromMilliseconds(1200),
                     .output_latency = TimeDelta::FromMilliseconds(200),
                     .audio_offset = TimeDelta::Zero(),
                     .observed_at_us = 0},
                    0);
  clock.SlewAudioLatency(TimeDelta::FromMilliseconds(100), TimeDelta::Zero(), 0,
                         TimeDelta::FromMilliseconds(200));
  clock.UpdateAudio({.media_time = MediaTime::FromMilliseconds(1400),
                     .output_latency = TimeDelta::FromMilliseconds(100),
                     .audio_offset = TimeDelta::Zero(),
                     .observed_at_us = 200'000},
                    200'000);
  clock.UpdateAudio({.media_time = MediaTime::FromMilliseconds(1500),
                     .output_latency = TimeDelta::FromMilliseconds(200),
                     .audio_offset = TimeDelta::Zero(),
                     .observed_at_us = 300'000},
                    300'000);
  EXPECT_EQ(clock.Now(350'000), MediaTime::FromMilliseconds(1400));
  EXPECT_EQ(clock.Now(450'000), MediaTime::FromMilliseconds(1450));
}

TEST(MediaClockTest, LatencySlewDoesNotAdvanceAStoppedClock) {
  MediaClock clock;
  clock.Reset(MediaTime::FromSeconds(1), 0);
  clock.SetRate(1.0, 0);
  clock.SetPaused(false, 0);
  clock.UpdateAudio({.media_time = MediaTime::FromMilliseconds(1200),
                     .output_latency = TimeDelta::FromMilliseconds(200),
                     .audio_offset = TimeDelta::Zero(),
                     .observed_at_us = 0},
                    0);
  clock.SetRate(0.0, 0);
  clock.SlewAudioLatency(TimeDelta::FromMilliseconds(100), TimeDelta::Zero(), 0,
                         TimeDelta::FromMilliseconds(200));
  EXPECT_EQ(clock.Now(100'000), MediaTime::FromSeconds(1));
  clock.UpdateAudio({.media_time = MediaTime::FromMilliseconds(1200),
                     .output_latency = TimeDelta::FromMilliseconds(100),
                     .audio_offset = TimeDelta::Zero(),
                     .observed_at_us = 200'000},
                    200'000);
  EXPECT_EQ(clock.Now(300'000), MediaTime::FromSeconds(1));
}

TEST(MediaClockTest, StaleAudioObservationDoesNotCancelCompletedSlew) {
  MediaClock clock;
  clock.Reset(MediaTime::FromSeconds(1), 0);
  clock.SetRate(1.0, 0);
  clock.SetPaused(false, 0);
  clock.UpdateAudio({.media_time = MediaTime::FromMilliseconds(1200),
                     .output_latency = TimeDelta::FromMilliseconds(200),
                     .audio_offset = TimeDelta::Zero(),
                     .observed_at_us = 0},
                    0);
  clock.SlewAudioLatency(TimeDelta::FromMilliseconds(100), TimeDelta::Zero(), 0,
                         TimeDelta::FromMilliseconds(200));
  const AudioClockUpdate stale = {
      .media_time = MediaTime::FromMilliseconds(1300),
      .output_latency = TimeDelta::FromMilliseconds(200),
      .audio_offset = TimeDelta::Zero(),
      .observed_at_us = 100'000};
  clock.UpdateAudio(stale, 100'000);
  clock.UpdateAudio(stale, 200'000);
  EXPECT_EQ(clock.Now(250'000), MediaTime::FromMilliseconds(1350));
  clock.UpdateAudio({.media_time = MediaTime::FromMilliseconds(1500),
                     .output_latency = TimeDelta::FromMilliseconds(100),
                     .audio_offset = TimeDelta::Zero(),
                     .observed_at_us = 300'000},
                    300'000);
  EXPECT_EQ(clock.Now(300'000), MediaTime::FromMilliseconds(1400));
}

TEST(MediaClockTest, RetargetingSlewPreservesMonotonicHold) {
  MediaClock clock;
  clock.Reset(MediaTime::FromSeconds(1), 0);
  clock.SetRate(1.0, 0);
  clock.SetPaused(false, 0);
  clock.UpdateAudio({.media_time = MediaTime::FromMilliseconds(1200),
                     .output_latency = TimeDelta::FromMilliseconds(200),
                     .audio_offset = TimeDelta::Zero(),
                     .observed_at_us = 0},
                    0);
  clock.SlewAudioLatency(TimeDelta::FromMilliseconds(600), TimeDelta::Zero(), 0,
                         TimeDelta::FromMilliseconds(200));
  EXPECT_EQ(clock.Now(100'000), MediaTime::FromSeconds(1));
  clock.SlewAudioLatency(TimeDelta::FromMilliseconds(200), TimeDelta::Zero(),
                         100'000, TimeDelta::FromMilliseconds(200));
  EXPECT_EQ(clock.Now(200'000), MediaTime::FromMilliseconds(1100));
  EXPECT_EQ(clock.Now(300'000), MediaTime::FromMilliseconds(1300));
}

TEST(MediaClockTest, PausedAudioUpdatesDoNotAdvanceMediaTime) {
  MediaClock clock;
  clock.Reset(MediaTime::FromSeconds(1), 0);
  clock.SetRate(1.0, 0);
  clock.UpdateAudio({.media_time = MediaTime::FromMilliseconds(1200),
                     .output_latency = TimeDelta::FromMilliseconds(100),
                     .audio_offset = TimeDelta::Zero(),
                     .observed_at_us = 0},
                    200'000);
  EXPECT_EQ(clock.Now(200'000), MediaTime::FromSeconds(1));
}

}
}
