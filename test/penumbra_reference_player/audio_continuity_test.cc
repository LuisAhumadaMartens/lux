#include "penumbra/reference_player/audio_continuity.h"

#include <cstddef>
#include <cstdint>

#include "gtest/gtest.h"
#include "penumbra/interface/media_time.h"

namespace penumbra {
namespace {

constexpr int64_t kBufferUs = 20'000;
constexpr size_t kFrames = 960;
constexpr double kUsPerFrame = 1'000'000.0 / 48'000.0;
constexpr size_t kMaxSilence = 288'000;

AudioContinuityPlan PlanAt(AudioContinuity& continuity, int64_t start_ms) {
  return continuity.Plan(MediaTime::FromMilliseconds(start_ms), kBufferUs,
                         kFrames, kUsPerFrame, kMaxSilence);
}

TEST(AudioContinuityTest, ContiguousBuffersNeedNoCorrection) {
  AudioContinuity continuity;
  for (int64_t start = 0; start < 200; start += 20) {
    const AudioContinuityPlan plan = PlanAt(continuity, start);
    EXPECT_EQ(plan.silence_frames, 0U);
    EXPECT_EQ(plan.skip_frames, 0U);
  }
  EXPECT_EQ(continuity.ExpectedStart(), MediaTime::FromMilliseconds(200));
  EXPECT_EQ(continuity.SilenceFrames(), 0U);
  EXPECT_EQ(continuity.SkippedFrames(), 0U);
}

TEST(AudioContinuityTest, TheFirstBufferWithoutAnExpectedStartPassesThrough) {
  AudioContinuity continuity;
  const AudioContinuityPlan plan = PlanAt(continuity, 5'000);
  EXPECT_EQ(plan.silence_frames, 0U);
  EXPECT_EQ(plan.skip_frames, 0U);
  EXPECT_EQ(continuity.ExpectedStart(), MediaTime::FromMilliseconds(5'020));
}

TEST(AudioContinuityTest, JitterWithinTheToleranceIsIgnored) {
  AudioContinuity continuity;
  ASSERT_EQ(PlanAt(continuity, 0).silence_frames, 0U);
  const AudioContinuityPlan late =
      continuity.Plan(MediaTime::FromMicroseconds(20'000 + 9'000), kBufferUs,
                      kFrames, kUsPerFrame, kMaxSilence);
  EXPECT_EQ(late.silence_frames, 0U);
  const AudioContinuityPlan early =
      continuity.Plan(MediaTime::FromMicroseconds(49'000 - 9'000), kBufferUs,
                      kFrames, kUsPerFrame, kMaxSilence);
  EXPECT_EQ(early.skip_frames, 0U);
}

TEST(AudioContinuityTest, AGapIsFilledWithSilenceOfTheSameDuration) {
  AudioContinuity continuity;
  ASSERT_EQ(PlanAt(continuity, 0).silence_frames, 0U);
  const AudioContinuityPlan plan = PlanAt(continuity, 120);
  EXPECT_EQ(plan.silence_frames, 4'800U);
  EXPECT_EQ(plan.skip_frames, 0U);
  EXPECT_EQ(continuity.SilenceFrames(), 4'800U);
  EXPECT_EQ(continuity.ExpectedStart(), MediaTime::FromMilliseconds(140));
}

TEST(AudioContinuityTest, SilenceNeverExceedsTheRequestedLimit) {
  AudioContinuity continuity;
  ASSERT_EQ(PlanAt(continuity, 0).silence_frames, 0U);
  const AudioContinuityPlan plan = continuity.Plan(
      MediaTime::FromMilliseconds(1'500), kBufferUs, kFrames, kUsPerFrame, 100);
  EXPECT_EQ(plan.silence_frames, 100U);
}

TEST(AudioContinuityTest, AnOverlapTrimsTheLeadingFrames) {
  AudioContinuity continuity;
  ASSERT_EQ(PlanAt(continuity, 0).skip_frames, 0U);
  const AudioContinuityPlan trimmed =
      continuity.Plan(MediaTime::FromMilliseconds(5), kBufferUs, kFrames,
                      kUsPerFrame, kMaxSilence);
  EXPECT_EQ(trimmed.skip_frames, 720U);
  EXPECT_EQ(trimmed.silence_frames, 0U);
  EXPECT_EQ(continuity.SkippedFrames(), 720U);
  EXPECT_EQ(continuity.ExpectedStart(), MediaTime::FromMilliseconds(25));
}

TEST(AudioContinuityTest, ABufferEntirelyBeforeTheExpectedStartIsSkipped) {
  AudioContinuity continuity;
  continuity.Reset(MediaTime::FromMilliseconds(1'000));
  const AudioContinuityPlan plan = PlanAt(continuity, 900);
  EXPECT_EQ(plan.skip_frames, kFrames);
  EXPECT_EQ(continuity.ExpectedStart(), MediaTime::FromMilliseconds(1'000));
}

TEST(AudioContinuityTest, EveryBufferFarBeforeAResetStartIsSkipped) {
  AudioContinuity continuity;
  continuity.Reset(MediaTime::FromMilliseconds(8'000));
  for (int64_t start = 0; start < 7'960; start += 20) {
    const AudioContinuityPlan plan = PlanAt(continuity, start);
    EXPECT_EQ(plan.skip_frames, kFrames);
    EXPECT_EQ(plan.silence_frames, 0U);
  }
  EXPECT_EQ(continuity.ExpectedStart(), MediaTime::FromMilliseconds(8'000));
  EXPECT_EQ(continuity.Discontinuities(), 0U);
  EXPECT_EQ(continuity.SkippedFrames(), 398 * kFrames);
  const AudioContinuityPlan straddling =
      continuity.Plan(MediaTime::FromMicroseconds(7'995'000), kBufferUs,
                      kFrames, kUsPerFrame, kMaxSilence);
  EXPECT_EQ(straddling.skip_frames, 240U);
  EXPECT_EQ(continuity.ExpectedStart(), MediaTime::FromMicroseconds(8'015'000));
  const AudioContinuityPlan next =
      continuity.Plan(MediaTime::FromMicroseconds(8'015'000), kBufferUs,
                      kFrames, kUsPerFrame, kMaxSilence);
  EXPECT_EQ(next.skip_frames, 0U);
  EXPECT_EQ(next.silence_frames, 0U);
}

TEST(AudioContinuityTest, ABufferThatEndsAtTheResetStartIsSkippedWhole) {
  AudioContinuity continuity;
  continuity.Reset(MediaTime::FromMilliseconds(8'000));
  EXPECT_EQ(PlanAt(continuity, 7'980).skip_frames, kFrames);
  EXPECT_EQ(PlanAt(continuity, 8'000).skip_frames, 0U);
}

TEST(AudioContinuityTest, AnEmptyConversionKeepsTheResetStart) {
  AudioContinuity continuity;
  const MediaTime target = MediaTime::FromSeconds(8);
  continuity.Reset(target);
  EXPECT_EQ(continuity
                .Plan(MediaTime::FromMilliseconds(7'990), kBufferUs, 0,
                      kUsPerFrame, kMaxSilence)
                .skip_frames,
            0U);
  EXPECT_EQ(continuity.ExpectedStart(), target);
  EXPECT_EQ(PlanAt(continuity, 100).skip_frames, kFrames);
  EXPECT_EQ(PlanAt(continuity, 7'990).skip_frames, 480U);
}

TEST(AudioContinuityTest, ALongBufferCrossingTheResetStartIsTrimmed) {
  AudioContinuity continuity;
  continuity.Reset(MediaTime::FromSeconds(3));
  const AudioContinuityPlan plan = continuity.Plan(
      MediaTime::FromSeconds(0), 4'000'000, 192'000, kUsPerFrame, kMaxSilence);
  EXPECT_EQ(plan.skip_frames, 144'000U);
  EXPECT_EQ(continuity.ExpectedStart(), MediaTime::FromSeconds(4));
  EXPECT_EQ(continuity.Discontinuities(), 0U);
}

TEST(AudioContinuityTest, RoundingAwayTheLastFrameKeepsTheResetStart) {
  AudioContinuity continuity;
  const MediaTime target = MediaTime::FromMicroseconds(19'999);
  continuity.Reset(target);
  EXPECT_EQ(PlanAt(continuity, 0).skip_frames, kFrames);
  EXPECT_EQ(continuity.ExpectedStart(), target);
  EXPECT_EQ(PlanAt(continuity, 19).skip_frames, 48U);
}

TEST(AudioContinuityTest, AResetStartPadsTheFirstBufferWithSilence) {
  AudioContinuity continuity;
  continuity.Reset(MediaTime::FromMilliseconds(30'000));
  const AudioContinuityPlan plan = PlanAt(continuity, 30'250);
  EXPECT_EQ(plan.silence_frames, 12'000U);
  EXPECT_EQ(continuity.ExpectedStart(), MediaTime::FromMilliseconds(30'270));
}

TEST(AudioContinuityTest, AResetStartTrimsAFrameStraddlingItToTheStart) {
  AudioContinuity continuity;
  continuity.Reset(MediaTime::FromMicroseconds(7'000'000));
  const AudioContinuityPlan plan =
      continuity.Plan(MediaTime::FromMicroseconds(6'997'333), kBufferUs,
                      kFrames, kUsPerFrame, kMaxSilence);
  EXPECT_EQ(plan.skip_frames, 128U);
  EXPECT_EQ(plan.silence_frames, 0U);
  EXPECT_EQ(continuity.ExpectedStart(), MediaTime::FromMicroseconds(7'017'333));
}

TEST(AudioContinuityTest, AResetStartPadsAFrameStartingAfterItBySamples) {
  AudioContinuity continuity;
  continuity.Reset(MediaTime::FromMicroseconds(7'000'000));
  const AudioContinuityPlan plan =
      continuity.Plan(MediaTime::FromMicroseconds(7'003'000), kBufferUs,
                      kFrames, kUsPerFrame, kMaxSilence);
  EXPECT_EQ(plan.silence_frames, 144U);
  EXPECT_EQ(plan.skip_frames, 0U);
}

TEST(AudioContinuityTest, AResetStartIsExactOnlyForTheFirstBuffer) {
  AudioContinuity continuity;
  continuity.Reset(MediaTime::FromMilliseconds(1'000));
  ASSERT_EQ(PlanAt(continuity, 1'000).skip_frames, 0U);
  const AudioContinuityPlan early =
      continuity.Plan(MediaTime::FromMicroseconds(1'020'000 - 3'000), kBufferUs,
                      kFrames, kUsPerFrame, kMaxSilence);
  EXPECT_EQ(early.skip_frames, 0U);
}

TEST(AudioContinuityTest, ALargeJumpIsADiscontinuityNotASilenceGap) {
  AudioContinuity continuity;
  ASSERT_EQ(PlanAt(continuity, 0).silence_frames, 0U);
  const AudioContinuityPlan forward = PlanAt(continuity, 60'000);
  EXPECT_EQ(forward.silence_frames, 0U);
  EXPECT_EQ(forward.skip_frames, 0U);
  EXPECT_EQ(continuity.Discontinuities(), 1U);
  const AudioContinuityPlan backward = PlanAt(continuity, 1'000);
  EXPECT_EQ(backward.skip_frames, 0U);
  EXPECT_EQ(continuity.Discontinuities(), 2U);
  EXPECT_EQ(continuity.ExpectedStart(), MediaTime::FromMilliseconds(1'020));
}

TEST(AudioContinuityTest, UnknownInputsAreIgnored) {
  AudioContinuity continuity;
  continuity.Reset(MediaTime::FromMilliseconds(100));
  EXPECT_EQ(continuity
                .Plan(MediaTime::Unknown(), kBufferUs, kFrames, kUsPerFrame,
                      kMaxSilence)
                .silence_frames,
            0U);
  EXPECT_EQ(continuity
                .Plan(MediaTime::FromMilliseconds(500), 0, kFrames, kUsPerFrame,
                      kMaxSilence)
                .silence_frames,
            0U);
  EXPECT_EQ(continuity.ExpectedStart(), MediaTime::FromMilliseconds(100));
  continuity.Reset(MediaTime::Unknown());
  EXPECT_FALSE(continuity.ExpectedStart().is_finite());
}

TEST(AudioContinuityTest, AnEmptyConversionStillAdvancesTheExpectedStart) {
  AudioContinuity continuity;
  ASSERT_EQ(PlanAt(continuity, 0).silence_frames, 0U);
  const AudioContinuityPlan empty = continuity.Plan(
      MediaTime::FromMilliseconds(20), kBufferUs, 0, 0.0, kMaxSilence);
  EXPECT_EQ(empty.silence_frames, 0U);
  EXPECT_EQ(PlanAt(continuity, 40).silence_frames, 0U);
}

TEST(AudioContinuityTest, ExtremeTimestampsDoNotOverflow) {
  AudioContinuity continuity;
  continuity.Reset(MediaTime::FromSeconds(-4'000'000'000'000));
  const AudioContinuityPlan plan =
      continuity.Plan(MediaTime::FromSeconds(4'000'000'000'000), kBufferUs,
                      kFrames, kUsPerFrame, kMaxSilence);
  EXPECT_EQ(plan.silence_frames, 0U);
  EXPECT_EQ(continuity.Discontinuities(), 1U);
}

}
}
