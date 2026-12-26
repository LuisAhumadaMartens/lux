#include "penumbra/desktop/video/ambient_fill.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "penumbra/desktop/video/overlay_frame.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"

namespace penumbra::desktop {
namespace {

constexpr int64_t kMs = 1'000'000;
constexpr PixelSize kBox{.width = 1920, .height = 1080};

TEST(AmbientWorkingSizeTest, FollowsTheLongEdgeFormula) {
  EXPECT_EQ(AmbientWorkingSize(kBox), (PixelSize{.width = 256, .height = 144}));
  EXPECT_EQ(AmbientWorkingSize({.width = 1080, .height = 1920}),
            (PixelSize{.width = 144, .height = 256}));
  EXPECT_EQ(AmbientWorkingSize({.width = 1, .height = 8192}),
            (PixelSize{.width = 1, .height = 256}));
  EXPECT_EQ(AmbientWorkingSize({.width = 100, .height = 50}),
            (PixelSize{.width = 100, .height = 50}));
}

TEST(AmbientWorkingSizeTest, SkipsAnEmptyBox) {
  EXPECT_EQ(AmbientWorkingSize({.width = 0, .height = 1080}), PixelSize{});
  EXPECT_EQ(AmbientWorkingSize({.width = 1920, .height = 0}), PixelSize{});
  EXPECT_EQ(AmbientWorkingSize({.width = -1, .height = 4}), PixelSize{});
}

TEST(AmbientWorkingSizeTest, DoesNotOverflowAHugeBox) {
  EXPECT_EQ(
      AmbientWorkingSize({.width = 2'147'483'647, .height = 2'147'483'647}),
      (PixelSize{.width = 256, .height = 256}));
}

TEST(AmbientGeometryTest, SeesWhetherThePictureLeavesTheFillExposed) {
  const PixelRect box{.x = 10, .y = 10, .width = 100, .height = 50};
  EXPECT_FALSE(LeavesFillExposed(box, box));
  EXPECT_FALSE(
      LeavesFillExposed({.x = 0, .y = 0, .width = 200, .height = 100}, box));
  EXPECT_TRUE(
      LeavesFillExposed({.x = 11, .y = 10, .width = 99, .height = 50}, box));
  EXPECT_TRUE(
      LeavesFillExposed({.x = 10, .y = 10, .width = 100, .height = 49}, box));
}

TEST(AmbientGeometryTest, CoversTheWorkingImageWithThePicture) {
  const VideoPlacement placement = PlaceAmbientSample(
      {.width = 320, .height = 120}, Rational::Of(1, 1),
      {.width = 320, .height = 180}, {.width = 256, .height = 144});
  EXPECT_EQ(placement.picture,
            (PixelRect{.x = -64, .y = 0, .width = 384, .height = 144}));
  EXPECT_EQ(placement.visible,
            (PixelRect{.x = 0, .y = 0, .width = 256, .height = 144}));
}

TEST(AmbientGeometryTest, KeepsAOnePixelWideWorkingImageDrawable) {
  const VideoPlacement placement = PlaceAmbientSample(
      {.width = 16, .height = 16}, Rational::Of(1, 1),
      {.width = 1, .height = 8192}, {.width = 1, .height = 256});
  EXPECT_GE(placement.visible.width, 1);
  EXPECT_EQ(placement.visible.height, 256);
}

TEST(AmbientGeometryTest, ExposesOnlyALetterboxedBox) {
  const AmbientBox letterboxed = FindAmbientBox(
      {.width = 320, .height = 120}, Rational::Of(1, 1),
      {.width = 320, .height = 180}, std::nullopt, VideoFit::kContain);
  EXPECT_EQ(letterboxed.exposed, (PixelSize{.width = 320, .height = 180}));
  const AmbientBox covered = FindAmbientBox(
      {.width = 320, .height = 120}, Rational::Of(1, 1),
      {.width = 320, .height = 180}, std::nullopt, VideoFit::kCover);
  EXPECT_EQ(covered.exposed, PixelSize{});
  const AmbientBox bounded =
      FindAmbientBox({.width = 320, .height = 120}, Rational::Of(1, 1),
                     {.width = 640, .height = 360},
                     PixelRect{.x = 8, .y = 8, .width = 100, .height = 100},
                     VideoFit::kContain);
  EXPECT_EQ(bounded.box,
            (PixelRect{.x = 8, .y = 8, .width = 100, .height = 100}));
  EXPECT_EQ(bounded.exposed, (PixelSize{.width = 100, .height = 100}));
}

TEST(AmbientGeometryTest, BuildsAUnitQuadOfOpaqueImageVertices) {
  for (const OverlayVertex& vertex : AmbientQuad()) {
    EXPECT_EQ(vertex.x, vertex.u);
    EXPECT_EQ(vertex.y, vertex.v);
    EXPECT_EQ(vertex.alpha, 1.0F);
    EXPECT_EQ(vertex.kind, 3.0F);
  }
}

class AmbientFillTest : public ::testing::Test {
 protected:
  AmbientFill MakeFill() {
    return AmbientFill(
        AmbientFillOptions{.conditions = [this] { return conditions_; },
                           .clock_ns = [this] { return now_ns_; }});
  }

  static AmbientPresentation Picture(uint64_t source, int64_t frame) {
    return AmbientPresentation{
        .requested = true,
        .source = source,
        .new_frame = true,
        .media_time = MediaTime::FromMilliseconds(frame * 40),
        .content_frame_rate = Rational::Of(25, 1),
        .box = kBox};
  }

  static AmbientPresentation Repeat(uint64_t source) {
    return AmbientPresentation{.requested = true,
                               .source = source,
                               .new_frame = false,
                               .media_time = MediaTime::Unknown(),
                               .content_frame_rate = Rational::Of(25, 1),
                               .box = kBox};
  }

  void Settle(AmbientFill& fill, uint64_t source) {
    static_cast<void>(fill.Advance(Picture(source, 0)));
    now_ns_ += kAmbientFadeInNs;
    ASSERT_EQ(fill.Advance(Repeat(source)).over_opacity, 1.0F);
  }

  AmbientConditions conditions_;
  int64_t now_ns_ = 1'000 * kMs;
};

TEST_F(AmbientFillTest, StaysSolidWithoutAPictureToSample) {
  AmbientFill fill = MakeFill();
  AmbientPresentation empty = Repeat(1);
  empty.box = PixelSize{};
  const AmbientPlan plan = fill.Advance(empty);
  EXPECT_FALSE(plan.over.has_value());
  EXPECT_FALSE(plan.sample.has_value());
}

TEST_F(AmbientFillTest, FadesTheFirstSampleInFromSolid) {
  AmbientFill fill = MakeFill();
  const AmbientPlan first = fill.Advance(Picture(1, 0));
  ASSERT_TRUE(first.sample.has_value());
  EXPECT_EQ(first.working, (PixelSize{.width = 256, .height = 144}));
  EXPECT_EQ(first.over, first.sample);
  EXPECT_FALSE(first.under.has_value());
  EXPECT_EQ(first.over_opacity, 0.0F);
  EXPECT_FALSE(first.Draws());
  EXPECT_TRUE(first.pending);
  now_ns_ += kAmbientFadeInNs / 2;
  const AmbientPlan half = fill.Advance(Repeat(1));
  EXPECT_FLOAT_EQ(half.over_opacity, 0.5F);
  EXPECT_FALSE(half.sample.has_value());
  now_ns_ += kAmbientFadeInNs;
  const AmbientPlan done = fill.Advance(Repeat(1));
  EXPECT_EQ(done.over_opacity, 1.0F);
  EXPECT_FALSE(done.pending);
}

TEST_F(AmbientFillTest, SamplesLessOftenThanThePictureAndCrossFades) {
  AmbientFill fill = MakeFill();
  Settle(fill, 1);
  const AmbientPlan sampled = fill.Advance(Picture(1, 1));
  ASSERT_TRUE(sampled.sample.has_value());
  EXPECT_NE(sampled.under, sampled.over);
  EXPECT_EQ(sampled.over_opacity, 0.0F);
  now_ns_ += kAmbientCrossFadeNs / 2;
  const AmbientPlan fading = fill.Advance(Picture(1, 2));
  EXPECT_FALSE(fading.sample.has_value());
  EXPECT_TRUE(fading.under.has_value());
  EXPECT_FLOAT_EQ(fading.over_opacity, 0.5F);
  now_ns_ += kAmbientCrossFadeNs / 2;
  const AmbientPlan next = fill.Advance(Picture(1, 3));
  ASSERT_TRUE(next.sample.has_value());
  EXPECT_EQ(next.sample, sampled.under);
  EXPECT_EQ(next.under, sampled.over);
}

TEST_F(AmbientFillTest, DoesNotResampleAnUnchangedPicture) {
  AmbientFill fill = MakeFill();
  Settle(fill, 1);
  for (int refresh = 0; refresh < 8; ++refresh) {
    now_ns_ += kAmbientSampleIntervalNs;
    const AmbientPlan plan = fill.Advance(Repeat(1));
    EXPECT_FALSE(plan.sample.has_value());
    EXPECT_FALSE(plan.under.has_value());
    EXPECT_EQ(plan.over_opacity, 1.0F);
  }
}

TEST_F(AmbientFillTest, ARestyleSamplesAPausedPictureAgain) {
  AmbientFill fill = MakeFill();
  fill.Restyle();
  Settle(fill, 1);
  now_ns_ += kAmbientSampleIntervalNs;
  EXPECT_FALSE(fill.Advance(Repeat(1)).sample.has_value());
  fill.Restyle();
  const AmbientPlan restyled = fill.Advance(Repeat(1));
  ASSERT_TRUE(restyled.sample.has_value());
  EXPECT_TRUE(restyled.under.has_value());
  now_ns_ += kAmbientSampleIntervalNs;
  EXPECT_FALSE(fill.Advance(Repeat(1)).sample.has_value());
}

TEST_F(AmbientFillTest, SamplesTheLastPictureOfAPause) {
  AmbientFill fill = MakeFill();
  Settle(fill, 1);
  ASSERT_TRUE(fill.Advance(Picture(1, 1)).sample.has_value());
  now_ns_ += kAmbientCrossFadeNs / 2;
  EXPECT_FALSE(fill.Advance(Picture(1, 2)).sample.has_value());
  now_ns_ += kAmbientSampleIntervalNs;
  const AmbientPlan last = fill.Advance(Repeat(1));
  EXPECT_TRUE(last.sample.has_value());
}

TEST_F(AmbientFillTest, EveryConditionTurnsSolidOnTheNextPresentation) {
  const std::array<bool AmbientConditions::*, 6> flags = {
      &AmbientConditions::reduced_motion,
      &AmbientConditions::reduced_transparency,
      &AmbientConditions::high_contrast,
      &AmbientConditions::low_memory,
      &AmbientConditions::power_saving,
      &AmbientConditions::thermal_pressure};
  for (size_t index = 0; index < flags.size(); ++index) {
    AmbientFill fill = MakeFill();
    conditions_ = AmbientConditions{};
    Settle(fill, 1);
    conditions_.*flags.at(index) = true;
    const AmbientPlan solid = fill.Advance(Picture(1, 1));
    EXPECT_FALSE(solid.over.has_value()) << index;
    EXPECT_FALSE(solid.under.has_value()) << index;
    EXPECT_FALSE(solid.sample.has_value()) << index;
    conditions_ = AmbientConditions{};
    const AmbientPlan again = fill.Advance(Repeat(1));
    EXPECT_TRUE(again.sample.has_value()) << index;
    EXPECT_EQ(again.over_opacity, 0.0F) << index;
    EXPECT_FALSE(again.under.has_value()) << index;
  }
}

TEST_F(AmbientFillTest, AProtectedLoadBetweenClearOnesShowsNoStaleFrame) {
  AmbientFill fill = MakeFill();
  Settle(fill, 1);
  AmbientPresentation protected_load = Picture(2, 1);
  protected_load.requested = false;
  const AmbientPlan protected_plan = fill.Advance(protected_load);
  EXPECT_FALSE(protected_plan.over.has_value());
  EXPECT_FALSE(protected_plan.sample.has_value());
  const AmbientPlan fresh = fill.Advance(Picture(3, 0));
  EXPECT_TRUE(fresh.sample.has_value());
  EXPECT_EQ(fresh.over_opacity, 0.0F);
  EXPECT_FALSE(fresh.under.has_value());
}

TEST_F(AmbientFillTest, AProtectedPictureIsNeverSampled) {
  AmbientFill fill = MakeFill();
  Settle(fill, 1);
  EXPECT_FALSE(fill.SourceProtected());
  AmbientPresentation marked = Picture(1, 1);
  marked.protected_content = true;
  const AmbientPlan plan = fill.Advance(marked);
  EXPECT_TRUE(fill.SourceProtected());
  EXPECT_FALSE(plan.sample.has_value());
  EXPECT_FALSE(plan.over.has_value());
  EXPECT_FALSE(plan.under.has_value());
  EXPECT_FALSE(plan.Draws());
}

TEST_F(AmbientFillTest, AProtectedSourceStaysSolidWithoutTheMark) {
  AmbientFill fill = MakeFill();
  AmbientPresentation first = Picture(1, 0);
  first.protected_content = true;
  EXPECT_FALSE(fill.Advance(first).sample.has_value());
  for (int64_t frame = 1; frame < 4; ++frame) {
    now_ns_ += kAmbientSampleIntervalNs;
    const AmbientPlan plan = fill.Advance(Picture(1, frame));
    EXPECT_TRUE(fill.SourceProtected()) << frame;
    EXPECT_FALSE(plan.sample.has_value()) << frame;
    EXPECT_FALSE(plan.over.has_value()) << frame;
  }
  const AmbientPlan repeated = fill.Advance(Repeat(1));
  EXPECT_FALSE(repeated.sample.has_value());
  EXPECT_FALSE(repeated.over.has_value());
}

TEST_F(AmbientFillTest, TheSourceAfterAProtectedOneStartsFromAFreshSample) {
  AmbientFill fill = MakeFill();
  Settle(fill, 1);
  AmbientPresentation marked = Picture(2, 0);
  marked.protected_content = true;
  EXPECT_FALSE(fill.Advance(marked).over.has_value());
  const AmbientPlan fresh = fill.Advance(Picture(3, 0));
  EXPECT_FALSE(fill.SourceProtected());
  EXPECT_TRUE(fresh.sample.has_value());
  EXPECT_EQ(fresh.over_opacity, 0.0F);
  EXPECT_FALSE(fresh.under.has_value());
}

TEST_F(AmbientFillTest, AMissedFrameKeepsTheLoadSolid) {
  AmbientFill fill = MakeFill();
  Settle(fill, 1);
  EXPECT_FALSE(fill.Advance(Picture(1, 2)).over.has_value());
  now_ns_ += kAmbientSampleIntervalNs;
  EXPECT_FALSE(fill.Advance(Picture(1, 3)).over.has_value());
  EXPECT_TRUE(fill.Advance(Picture(2, 0)).sample.has_value());
}

TEST_F(AmbientFillTest, ASeekIsNotAMissedFrame) {
  AmbientFill fill = MakeFill();
  Settle(fill, 1);
  EXPECT_TRUE(fill.Advance(Picture(1, 500)).over.has_value());
  now_ns_ += kAmbientSampleIntervalNs;
  EXPECT_TRUE(fill.Advance(Picture(1, 10)).over.has_value());
}

TEST_F(AmbientFillTest, DisablingLastsUntilTheNextLoad) {
  AmbientFill fill = MakeFill();
  Settle(fill, 1);
  fill.Disable();
  EXPECT_FALSE(fill.Advance(Picture(1, 1)).over.has_value());
  EXPECT_TRUE(fill.Advance(Picture(2, 0)).over.has_value());
}

TEST_F(AmbientFillTest, ADifferentWorkingSizeStartsAgainFromSolid) {
  AmbientFill fill = MakeFill();
  Settle(fill, 1);
  AmbientPresentation resized = Repeat(1);
  resized.box = PixelSize{.width = 1000, .height = 1000};
  const AmbientPlan plan = fill.Advance(resized);
  EXPECT_EQ(plan.working, (PixelSize{.width = 256, .height = 256}));
  EXPECT_TRUE(plan.sample.has_value());
  EXPECT_EQ(plan.over_opacity, 0.0F);
  resized.box = PixelSize{};
  EXPECT_FALSE(fill.Advance(resized).over.has_value());
}

}
}
