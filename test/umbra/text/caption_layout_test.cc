#include "umbra/text/caption_layout.h"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <limits>
#include <span>
#include <vector>

namespace umbra::text {
namespace {

TEST(CaptionLayoutTest, SnapsBottomAnchoredCueToSafeAreaLine) {
  CaptionCueLayout cue;
  cue.width = 120;
  cue.height = 20;
  cue.line_height = 20;
  cue.snap_line = -1;
  const std::array cues = {cue};
  CaptionLayoutInput input;
  input.viewport_width = 640;
  input.viewport_height = 360;
  input.safe_area = {.top = 18, .right = 24, .bottom = 30, .left = 24};
  input.cues = cues;
  const std::vector<PositionedCaption> result = LayoutCaptions(input);

  ASSERT_EQ(result.size(), 1U);
  EXPECT_FLOAT_EQ(result[0].rect.x, 260.0F);
  EXPECT_FLOAT_EQ(result[0].rect.y, 310.0F);
}

TEST(CaptionLayoutTest, MovesOverlappingBottomCuesTowardTheTop) {
  CaptionCueLayout first;
  first.width = 200;
  first.height = 24;
  first.line_height = 24;
  const CaptionCueLayout second = first;
  const std::array cues = {first, second};
  CaptionLayoutInput input;
  input.viewport_width = 640;
  input.viewport_height = 360;
  input.cues = cues;
  const std::vector<PositionedCaption> result = LayoutCaptions(input);

  ASSERT_EQ(result.size(), 2U);
  EXPECT_FLOAT_EQ(result[0].rect.y, 336.0F);
  EXPECT_FLOAT_EQ(result[1].rect.y, 312.0F);
}

TEST(CaptionLayoutTest, MovesDownWhenBottomAnchoredCuesOverlapAtTopEdge) {
  CaptionCueLayout cue;
  cue.width = 100;
  cue.height = 20;
  cue.line_height = 20;
  cue.line_percent = 0;
  cue.bottom_anchored = true;
  const std::array cues = {cue, cue};
  CaptionLayoutInput input;
  input.viewport_width = 200;
  input.viewport_height = 100;
  input.safe_area.top = 10;
  input.safe_area.bottom = 10;
  input.cues = cues;
  const auto result = LayoutCaptions(input);

  ASSERT_EQ(result.size(), 2U);
  EXPECT_FLOAT_EQ(result[0].rect.y, 10.0F);
  EXPECT_FLOAT_EQ(result[1].rect.y, 30.0F);
}

TEST(CaptionLayoutTest, MovesUpWhenTopAnchoredCuesOverlapAtBottomEdge) {
  CaptionCueLayout cue;
  cue.width = 100;
  cue.height = 20;
  cue.line_height = 20;
  cue.snap_line = 100;
  const std::array cues = {cue, cue};
  CaptionLayoutInput input;
  input.viewport_width = 200;
  input.viewport_height = 100;
  input.safe_area.top = 10;
  input.safe_area.bottom = 10;
  input.cues = cues;
  const auto result = LayoutCaptions(input);

  ASSERT_EQ(result.size(), 2U);
  EXPECT_FLOAT_EQ(result[0].rect.y, 70.0F);
  EXPECT_FLOAT_EQ(result[1].rect.y, 50.0F);
}

TEST(CaptionLayoutTest, KeepsSnappedCuesOnTheirGridWhenReversing) {
  CaptionCueLayout bottom;
  bottom.width = 100;
  bottom.height = 20;
  bottom.line_height = 20;
  bottom.snap_line = -2;
  CaptionCueLayout top = bottom;
  top.snap_line = 3;
  const std::array cues = {bottom, top};
  CaptionLayoutInput input;
  input.viewport_width = 200;
  input.viewport_height = 102;
  input.safe_area.top = 7;
  input.cues = cues;
  const auto result = LayoutCaptions(input);

  ASSERT_EQ(result.size(), 2U);
  EXPECT_FLOAT_EQ(result[0].rect.y, 62.0F);
  EXPECT_FLOAT_EQ(result[1].rect.y, 27.0F);
}

TEST(CaptionLayoutTest, KeepsAnOutOfRangeNegativeCueOnTheBottomGrid) {
  CaptionCueLayout cue;
  cue.width = 100;
  cue.height = 20;
  cue.line_height = 20;
  cue.snap_line = -100;
  const std::array cues = {cue};
  CaptionLayoutInput input;
  input.viewport_width = 200;
  input.viewport_height = 95;
  input.cues = cues;
  const auto result = LayoutCaptions(input);

  ASSERT_EQ(result.size(), 1U);
  EXPECT_FLOAT_EQ(result[0].rect.y, 15.0F);
}

TEST(CaptionLayoutTest, RequiresAWholeCueToFitOnItsSnapGrid) {
  CaptionCueLayout top;
  top.width = 80;
  top.height = 45;
  top.line_height = 20;
  top.snap_line = 0;
  top.position_percent = 25;
  CaptionCueLayout bottom = top;
  bottom.snap_line = -1;
  bottom.position_percent = 75;
  const std::array cues = {top, bottom};
  CaptionLayoutInput input;
  input.viewport_width = 200;
  input.safe_area = {.top = 5, .bottom = 5};
  input.cues = cues;

  input.viewport_height = 50;
  EXPECT_TRUE(LayoutCaptions(input).empty());

  input.viewport_height = 55;
  const auto top_only = LayoutCaptions(input);
  ASSERT_EQ(top_only.size(), 1U);
  EXPECT_EQ(top_only.front().cue_index, 0U);
  EXPECT_FLOAT_EQ(top_only.front().rect.y, 5.0F);
  EXPECT_FLOAT_EQ(top_only.front().rect.height, 45.0F);

  input.viewport_height = 70;
  const auto both = LayoutCaptions(input);
  ASSERT_EQ(both.size(), 2U);
  EXPECT_EQ(both.back().cue_index, 1U);
  EXPECT_FLOAT_EQ(both.back().rect.y, 5.0F);
  EXPECT_FLOAT_EQ(both.back().rect.height, 45.0F);
}

TEST(CaptionLayoutTest, OmitsOnlySnappedCuesWithoutAnAvailableRow) {
  CaptionCueLayout centre;
  centre.width = 80;
  centre.height = 20;
  centre.line_height = 20;
  centre.snap_line = -1;
  CaptionCueLayout side = centre;
  side.position_percent = 10;
  side.alignment = CaptionAlignment::kStart;
  side.width = 20;
  CaptionCueLayout unsnapped = centre;
  unsnapped.snap_line.reset();
  unsnapped.line_percent = 50;
  const std::array cues = {centre, centre, centre, side, unsnapped};
  CaptionLayoutInput input;
  input.viewport_width = 200;
  input.viewport_height = 40;
  input.cues = cues;
  const auto result = LayoutCaptions(input);

  ASSERT_EQ(result.size(), 4U);
  EXPECT_EQ(result[0].cue_index, 0U);
  EXPECT_FLOAT_EQ(result[0].rect.y, 20.0F);
  EXPECT_EQ(result[1].cue_index, 1U);
  EXPECT_FLOAT_EQ(result[1].rect.y, 0.0F);
  EXPECT_EQ(result[2].cue_index, 3U);
  EXPECT_FLOAT_EQ(result[2].rect.y, 20.0F);
  EXPECT_EQ(result[3].cue_index, 4U);
  EXPECT_FLOAT_EQ(result[3].rect.y, 20.0F);
}

TEST(CaptionLayoutTest, RetainsSnappedCueWhenItsSearchCannotReachTheEdge) {
  CaptionCueLayout blocker;
  blocker.width = 100;
  blocker.height = 2600;
  blocker.line_percent = 0;
  blocker.fixed_position = true;
  CaptionCueLayout cue;
  cue.width = 100;
  cue.height = 20;
  cue.line_height = 20;
  cue.snap_line = 0;
  const std::array cues = {blocker, cue};
  CaptionLayoutInput input;
  input.viewport_width = 200;
  input.viewport_height = 2640;
  input.cues = cues;
  const auto result = LayoutCaptions(input);

  ASSERT_EQ(result.size(), 2U);
  EXPECT_EQ(result[1].cue_index, 1U);
  EXPECT_FLOAT_EQ(result[1].rect.y, 0.0F);
}

TEST(CaptionLayoutTest, PrefersOriginalDirectionWhenBothHaveRoom) {
  CaptionCueLayout cue;
  cue.width = 100;
  cue.height = 20;
  cue.line_height = 20;
  cue.line_percent = 50;
  cue.bottom_anchored = true;
  const std::array cues = {cue, cue};
  CaptionLayoutInput input;
  input.viewport_width = 200;
  input.viewport_height = 100;
  input.cues = cues;
  const auto result = LayoutCaptions(input);

  ASSERT_EQ(result.size(), 2U);
  EXPECT_FLOAT_EQ(result[0].rect.y, 30.0F);
  EXPECT_FLOAT_EQ(result[1].rect.y, 10.0F);
}

TEST(CaptionLayoutTest, TriesOtherDirectionWhenSearchHitsStepLimit) {
  CaptionCueLayout first;
  first.width = 100;
  first.height = 200;
  first.line_height = 1;
  first.line_percent = 50;
  first.bottom_anchored = true;
  CaptionCueLayout second = first;
  second.line_percent = 65;
  const std::array cues = {first, second};
  CaptionLayoutInput input;
  input.viewport_width = 200;
  input.viewport_height = 1000;
  input.cues = cues;
  const auto result = LayoutCaptions(input);

  ASSERT_EQ(result.size(), 2U);
  EXPECT_FLOAT_EQ(result[0].rect.y, 300.0F);
  EXPECT_FLOAT_EQ(result[1].rect.y, 500.0F);
}

TEST(CaptionLayoutTest, KeepsOriginalPositionWhenNeitherDirectionHasRoom) {
  CaptionCueLayout cue;
  cue.width = 100;
  cue.height = 60;
  cue.line_height = 10;
  cue.line_percent = 20;
  const std::array cues = {cue, cue};
  CaptionLayoutInput input;
  input.viewport_width = 200;
  input.viewport_height = 100;
  input.cues = cues;
  const auto result = LayoutCaptions(input);

  ASSERT_EQ(result.size(), 2U);
  EXPECT_FLOAT_EQ(result[0].rect.y, 20.0F);
  EXPECT_FLOAT_EQ(result[1].rect.y, 20.0F);
}

TEST(CaptionLayoutTest, TriesOtherDirectionForVerticalCuesAtBoundary) {
  CaptionCueLayout cue;
  cue.width = 20;
  cue.height = 50;
  cue.line_height = 20;
  cue.line_percent = 0;
  cue.writing_mode = CaptionWritingMode::kVerticalRl;
  const std::array cues = {cue, cue};
  CaptionLayoutInput input;
  input.viewport_width = 100;
  input.viewport_height = 100;
  input.cues = cues;
  const auto result = LayoutCaptions(input);

  ASSERT_EQ(result.size(), 2U);
  EXPECT_FLOAT_EQ(result[0].rect.x, 0.0F);
  EXPECT_FLOAT_EQ(result[1].rect.x, 20.0F);
}

TEST(CaptionLayoutTest, ScrollsRegionCuesUpAndKeepsSeparateRegionsIndependent) {
  CaptionCueLayout first;
  first.width = 200;
  first.height = 24;
  first.line_height = 24;
  first.region_id = 1;
  first.region_scroll_up = true;
  const CaptionCueLayout second = first;
  CaptionCueLayout separate = first;
  separate.region_id = 2;
  const std::array cues = {first, second, separate};
  CaptionLayoutInput input;
  input.viewport_width = 640;
  input.viewport_height = 360;
  input.cues = cues;
  const std::vector<PositionedCaption> result = LayoutCaptions(input);

  ASSERT_EQ(result.size(), 3U);
  EXPECT_FLOAT_EQ(result[0].rect.y, 336.0F);
  EXPECT_FLOAT_EQ(result[1].rect.y, 312.0F);
  EXPECT_FLOAT_EQ(result[2].rect.y, 336.0F);
}

TEST(CaptionLayoutTest, AppliesPercentagePositionAndSize) {
  CaptionCueLayout cue;
  cue.width = 400;
  cue.height = 30;
  cue.position_percent = 75;
  cue.size_percent = 50;
  cue.line_percent = 60;
  cue.alignment = CaptionAlignment::kCentre;
  const std::array cues = {cue};
  CaptionLayoutInput input;
  input.viewport_width = 800;
  input.viewport_height = 500;
  input.cues = cues;
  const std::vector<PositionedCaption> result = LayoutCaptions(input);

  ASSERT_EQ(result.size(), 1U);
  EXPECT_FLOAT_EQ(result[0].rect.width, 400.0F);
  EXPECT_FLOAT_EQ(result[0].rect.x, 400.0F);
  EXPECT_FLOAT_EQ(result[0].rect.y, 300.0F);
}

TEST(CaptionLayoutTest, CentersLineAnchorAndPreservesFixedOverlaps) {
  CaptionCueLayout cue;
  cue.width = 100;
  cue.height = 40;
  cue.position_percent = 25;
  cue.line_percent = 50;
  cue.line_alignment = CaptionAlignment::kCentre;
  cue.fixed_position = true;
  const std::array cues = {cue, cue};
  CaptionLayoutInput input;
  input.viewport_width = 400;
  input.viewport_height = 200;
  input.cues = cues;
  const auto result = LayoutCaptions(input);
  ASSERT_EQ(result.size(), 2U);
  EXPECT_FLOAT_EQ(result[0].rect.x, 50.0F);
  EXPECT_FLOAT_EQ(result[0].rect.y, 80.0F);
  EXPECT_EQ(result[0].rect, result[1].rect);
}

TEST(CaptionLayoutTest, PlacesVerticalCuesAgainstTheSelectedBlockEdge) {
  CaptionCueLayout right_to_left;
  right_to_left.width = 40;
  right_to_left.height = 120;
  right_to_left.line_height = 40;
  right_to_left.snap_line = -1;
  right_to_left.writing_mode = CaptionWritingMode::kVerticalRl;
  CaptionCueLayout left_to_right;
  left_to_right.width = 40;
  left_to_right.height = 120;
  left_to_right.line_height = 40;
  left_to_right.writing_mode = CaptionWritingMode::kVerticalLr;
  const std::array cues = {right_to_left, left_to_right};
  CaptionLayoutInput input;
  input.viewport_width = 400;
  input.viewport_height = 300;
  input.cues = cues;
  const std::vector<PositionedCaption> result = LayoutCaptions(input);

  ASSERT_EQ(result.size(), 2U);
  EXPECT_FLOAT_EQ(result[0].rect.x, 360.0F);
  EXPECT_FLOAT_EQ(result[1].rect.x, 0.0F);
}

TEST(CaptionLayoutTest, MapsGridCueIntoSafeAreaCells) {
  CaptionCueLayout cue;
  cue.width = 30;
  cue.height = 20;
  cue.grid_positioned = true;
  cue.grid_column = 8;
  cue.grid_row = 10;
  const std::array cues = {cue};
  CaptionLayoutInput input;
  input.viewport_width = 640;
  input.viewport_height = 360;
  input.safe_area = {.top = 18, .right = 32, .bottom = 18, .left = 32};
  input.cues = cues;
  const std::vector<PositionedCaption> result = LayoutCaptions(input);

  ASSERT_EQ(result.size(), 1U);
  EXPECT_FLOAT_EQ(result[0].rect.x, 176.0F);
  EXPECT_FLOAT_EQ(result[0].rect.y, 234.0F);
}

CaptionCueLayout FlowCue() {
  CaptionCueLayout cue;
  cue.width = 200;
  cue.height = 24;
  cue.line_height = 24;
  return cue;
}

CaptionLayoutInput ControlsInput(std::span<const CaptionCueLayout> cues) {
  CaptionLayoutInput input;
  input.viewport_width = 640;
  input.viewport_height = 360;
  input.controls_top = 300;
  input.cues = cues;
  return input;
}

TEST(CaptionLayoutControlsTest, MovesBottomCuesAboveTheControls) {
  const std::array cues = {FlowCue()};
  const auto result = LayoutCaptions(ControlsInput(cues));

  ASSERT_EQ(result.size(), 1U);
  EXPECT_FLOAT_EQ(result[0].rect.y, 276.0F);
  EXPECT_FLOAT_EQ(result[0].rect.x, 220.0F);
}

TEST(CaptionLayoutControlsTest, StackedCuesStayApartAboveTheControls) {
  const std::array cues = {FlowCue(), FlowCue(), FlowCue()};
  const auto result = LayoutCaptions(ControlsInput(cues));

  ASSERT_EQ(result.size(), 3U);
  EXPECT_FLOAT_EQ(result[0].rect.y, 276.0F);
  EXPECT_FLOAT_EQ(result[1].rect.y, 252.0F);
  EXPECT_FLOAT_EQ(result[2].rect.y, 228.0F);
}

TEST(CaptionLayoutControlsTest, CuesAlreadyAboveTheControlsDoNotMove) {
  CaptionCueLayout cue = FlowCue();
  cue.line_percent = 20;
  const std::array cues = {cue};
  CaptionLayoutInput without = ControlsInput(cues);
  without.controls_top.reset();

  EXPECT_EQ(LayoutCaptions(ControlsInput(cues))[0].rect,
            LayoutCaptions(without)[0].rect);
}

TEST(CaptionLayoutControlsTest, AvoidanceNeverMovesTheLimitBelowTheViewport) {
  const std::array cues = {FlowCue()};
  CaptionLayoutInput below = ControlsInput(cues);
  below.controls_top = 500;
  CaptionLayoutInput without = below;
  without.controls_top.reset();

  EXPECT_EQ(LayoutCaptions(below)[0].rect, LayoutCaptions(without)[0].rect);
}

TEST(CaptionLayoutControlsTest, NonFiniteLimitIsIgnored) {
  const std::array cues = {FlowCue()};
  CaptionLayoutInput without = ControlsInput(cues);
  without.controls_top.reset();
  for (const float limit : {std::numeric_limits<float>::quiet_NaN(),
                            std::numeric_limits<float>::infinity()}) {
    CaptionLayoutInput input = ControlsInput(cues);
    input.controls_top = limit;
    EXPECT_EQ(LayoutCaptions(input)[0].rect, LayoutCaptions(without)[0].rect);
  }
}

TEST(CaptionLayoutControlsTest, CueTallerThanTheRoomAboveStopsAtTheSafeTop) {
  CaptionCueLayout cue = FlowCue();
  cue.height = 100;
  const std::array cues = {cue};
  CaptionLayoutInput input = ControlsInput(cues);
  input.controls_top = 60;
  input.safe_area.top = 10;
  const auto result = LayoutCaptions(input);

  ASSERT_EQ(result.size(), 1U);
  EXPECT_FLOAT_EQ(result[0].rect.y, 10.0F);
}

TEST(CaptionLayoutControlsTest, GridCuesMoveTogetherKeepingTheirRows) {
  CaptionCueLayout lower;
  lower.width = 100;
  lower.height = 20;
  lower.grid_positioned = true;
  lower.grid_row = 14;
  CaptionCueLayout upper = lower;
  upper.grid_row = 12;
  CaptionCueLayout top = lower;
  top.grid_row = 5;
  const std::array cues = {lower, upper, top};
  CaptionLayoutInput without = ControlsInput(cues);
  without.controls_top.reset();
  const auto baseline = LayoutCaptions(without);
  const auto moved = LayoutCaptions(ControlsInput(cues));

  ASSERT_EQ(moved.size(), 3U);
  const float shift = baseline[0].rect.y + baseline[0].rect.height - 300;
  ASSERT_GT(shift, 0.0F);
  for (std::size_t index = 0; index < moved.size(); ++index) {
    EXPECT_FLOAT_EQ(moved[index].rect.y, baseline[index].rect.y - shift);
    EXPECT_FLOAT_EQ(moved[index].rect.x, baseline[index].rect.x);
  }
}

TEST(CaptionLayoutControlsTest, GridShiftStopsAtTheSafeTop) {
  CaptionCueLayout upper;
  upper.width = 100;
  upper.height = 20;
  upper.grid_positioned = true;
  upper.grid_row = 0;
  CaptionCueLayout lower = upper;
  lower.grid_row = 14;
  const std::array cues = {upper, lower};
  const auto result = LayoutCaptions(ControlsInput(cues));

  ASSERT_EQ(result.size(), 2U);
  EXPECT_FLOAT_EQ(result[0].rect.y, 0.0F);
}

TEST(CaptionLayoutControlsTest, FixedCuesMoveIndependently) {
  CaptionCueLayout fixed = FlowCue();
  fixed.fixed_position = true;
  fixed.line_percent = 100;
  fixed.bottom_anchored = true;
  CaptionCueLayout sign = fixed;
  sign.line_percent = 40;
  const std::array cues = {fixed, sign};
  CaptionLayoutInput without = ControlsInput(cues);
  without.controls_top.reset();
  const auto baseline = LayoutCaptions(without);
  const auto moved = LayoutCaptions(ControlsInput(cues));

  ASSERT_EQ(moved.size(), 2U);
  EXPECT_FLOAT_EQ(moved[0].rect.y, 276.0F);
  EXPECT_EQ(moved[1].rect, baseline[1].rect);
}
}
}
