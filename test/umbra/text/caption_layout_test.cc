#include "umbra/text/caption_layout.h"

#include <gtest/gtest.h>

#include <array>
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

}
}
