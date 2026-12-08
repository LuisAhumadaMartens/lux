#include "umbra/abr/adaptation_limits.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "gtest/gtest.h"
#include "penumbra/interface/port_types.h"
#include "umbra/abr/rendition_filter.h"

namespace umbra::abr {
namespace {

const std::vector<RenditionShape>& Ladder() {
  static const std::vector<RenditionShape> ladder = {
      {.width = 640, .height = 360},
      {.width = 1280, .height = 720},
      {.width = 1920, .height = 1080},
      {.width = 3840, .height = 2160}};
  return ladder;
}

penumbra::OutputConditions Display(std::int32_t width, std::int32_t height) {
  return penumbra::OutputConditions{
      .display_width = width, .display_height = height, .overload_height = 0};
}

std::vector<std::int32_t> EligibleHeights(const AdaptationLimits& limits) {
  FilterPolicy policy;
  ApplyAdaptationLimits(limits, Ladder(), policy);
  std::vector<RenditionDescriptor> descriptors;
  std::vector<RenditionCapability> capabilities;
  for (const RenditionShape& shape : Ladder()) {
    const std::string id = std::to_string(shape.height);
    descriptors.push_back(RenditionDescriptor{
        .id = id,
        .height = shape.height,
        .bitrate_bps = static_cast<std::int64_t>(shape.height) * 1000});
    capabilities.push_back(
        RenditionCapability{.id = id, .supported = true, .smooth = true});
  }
  const absl::StatusOr<FilterResult> result =
      FilterRenditions(descriptors, capabilities, policy);
  std::vector<std::int32_t> heights;
  if (!result.ok()) {
    return heights;
  }
  for (const std::size_t index : result->eligible_indices) {
    heights.push_back(descriptors[index].height);
  }
  return heights;
}

TEST(FittedHeightTest, AnUnknownDisplayHasNoHeight) {
  EXPECT_EQ(FittedHeight(Display(0, 0), {.width = 1920, .height = 1080}), 0);
  EXPECT_EQ(FittedHeight(Display(1280, 0), {.width = 1920, .height = 1080}), 0);
  EXPECT_EQ(FittedHeight(Display(0, 720), {.width = 1920, .height = 1080}), 0);
  EXPECT_EQ(FittedHeight(Display(-1, 720), {.width = 1920, .height = 1080}), 0);
}

TEST(FittedHeightTest, AWideBoxIsLimitedByItsHeight) {
  EXPECT_EQ(FittedHeight(Display(2560, 720), {.width = 1920, .height = 1080}),
            720);
}

TEST(FittedHeightTest, ATallBoxIsLimitedByItsWidth) {
  EXPECT_EQ(FittedHeight(Display(1179, 2556), {.width = 1920, .height = 1080}),
            664);
  EXPECT_EQ(FittedHeight(Display(1280, 900), {.width = 1920, .height = 1080}),
            720);
}

TEST(FittedHeightTest, ContentWithoutAShapeUsesTheBoxHeight) {
  EXPECT_EQ(FittedHeight(Display(1280, 900), {}), 900);
  EXPECT_EQ(FittedHeight(Display(1280, 900), {.width = 0, .height = 1080}),
            900);
}

TEST(FittedHeightTest, ANarrowBoxNeverRoundsToZero) {
  EXPECT_EQ(FittedHeight(Display(1, 900), {.width = 3840, .height = 2}), 1);
}

TEST(FittedHeightTest, LargeDimensionsDoNotOverflow) {
  EXPECT_EQ(FittedHeight(Display(2147483647, 2147483647),
                         {.width = 1, .height = 2147483647}),
            2147483647);
}

TEST(OverloadCapTest, NoOverloadMeansNoCap) {
  EXPECT_EQ(OverloadCap(0, Ladder()), 0);
  EXPECT_EQ(OverloadCap(-5, Ladder()), 0);
}

TEST(OverloadCapTest, TheCapIsTheTallestRenditionBelowTheOverload) {
  EXPECT_EQ(OverloadCap(2160, Ladder()), 1080);
  EXPECT_EQ(OverloadCap(1080, Ladder()), 720);
  EXPECT_EQ(OverloadCap(1000, Ladder()), 720);
  EXPECT_EQ(OverloadCap(5000, Ladder()), 2160);
}

TEST(OverloadCapTest, TheLowestRenditionAlwaysStaysEligible) {
  EXPECT_EQ(OverloadCap(360, Ladder()), 360);
  EXPECT_EQ(OverloadCap(100, Ladder()), 360);
}

TEST(OverloadCapTest, RenditionsWithoutAHeightAreIgnored) {
  const std::vector<RenditionShape> audio_only = {{}, {}};
  EXPECT_EQ(OverloadCap(1080, audio_only), 0);
  const std::vector<RenditionShape> mixed = {{},
                                             {.width = 1280, .height = 720}};
  EXPECT_EQ(OverloadCap(720, mixed), 720);
}

TEST(ApplyAdaptationLimitsTest, DefaultLimitsLeaveEveryRenditionEligible) {
  EXPECT_EQ(EligibleHeights({}),
            (std::vector<std::int32_t>{360, 720, 1080, 2160}));
}

TEST(ApplyAdaptationLimitsTest, TheDisplayCapsAtTheSmallestSufficientHeight) {
  AdaptationLimits limits;
  limits.output = Display(1280, 900);
  EXPECT_EQ(EligibleHeights(limits), (std::vector<std::int32_t>{360, 720}));
  limits.output = Display(1300, 900);
  EXPECT_EQ(EligibleHeights(limits),
            (std::vector<std::int32_t>{360, 720, 1080}));
  limits.output = Display(7680, 4320);
  EXPECT_EQ(EligibleHeights(limits),
            (std::vector<std::int32_t>{360, 720, 1080, 2160}));
}

TEST(ApplyAdaptationLimitsTest, APortraitPhoneIsCappedByItsWidth) {
  AdaptationLimits limits;
  limits.output = Display(1179, 2556);
  EXPECT_EQ(EligibleHeights(limits), (std::vector<std::int32_t>{360, 720}));
}

TEST(ApplyAdaptationLimitsTest, TurningTheDisplayCapOffIgnoresTheDisplay) {
  AdaptationLimits limits;
  limits.cap_to_display = false;
  limits.output = Display(640, 360);
  FilterPolicy policy;
  ApplyAdaptationLimits(limits, Ladder(), policy);
  EXPECT_FALSE(policy.cap_to_viewport);
  EXPECT_EQ(policy.viewport_height_pixels, 0);
  EXPECT_EQ(EligibleHeights(limits),
            (std::vector<std::int32_t>{360, 720, 1080, 2160}));
}

TEST(ApplyAdaptationLimitsTest, AnOverloadExcludesItsHeightAndAbove) {
  AdaptationLimits limits;
  limits.output.overload_height = 1080;
  EXPECT_EQ(EligibleHeights(limits), (std::vector<std::int32_t>{360, 720}));
  limits.output.overload_height = 360;
  EXPECT_EQ(EligibleHeights(limits), (std::vector<std::int32_t>{360}));
}

TEST(ApplyAdaptationLimitsTest, TheOverloadAppliesWithTheDisplayCapOff) {
  AdaptationLimits limits;
  limits.cap_to_display = false;
  limits.output = Display(640, 360);
  limits.output.overload_height = 2160;
  EXPECT_EQ(EligibleHeights(limits),
            (std::vector<std::int32_t>{360, 720, 1080}));
}

TEST(ApplyAdaptationLimitsTest, TheLowerOfTheTwoCapsWins) {
  AdaptationLimits limits;
  limits.output = Display(1920, 1080);
  limits.output.overload_height = 1080;
  EXPECT_EQ(EligibleHeights(limits), (std::vector<std::int32_t>{360, 720}));
  limits.output = Display(640, 360);
  limits.output.overload_height = 2160;
  EXPECT_EQ(EligibleHeights(limits), (std::vector<std::int32_t>{360}));
}

TEST(ApplyAdaptationLimitsTest, OtherPolicyFieldsAreLeftAlone) {
  FilterPolicy policy;
  policy.max_height = 1080;
  policy.max_bitrate_bps = 5000000;
  policy.cmsd_max_bitrate_bps = 3000000;
  policy.manual_selection = "720";
  AdaptationLimits limits;
  limits.output = Display(1280, 720);
  ApplyAdaptationLimits(limits, Ladder(), policy);
  EXPECT_EQ(policy.max_height, 1080);
  EXPECT_EQ(policy.max_bitrate_bps, 5000000);
  EXPECT_EQ(policy.cmsd_max_bitrate_bps, 3000000);
  EXPECT_EQ(policy.manual_selection, "720");
  EXPECT_EQ(policy.viewport_height_pixels, 720);
  EXPECT_EQ(policy.decode_drop_max_height, 0);
}

TEST(ApplyAdaptationLimitsTest, ApplyingAgainReplacesTheEarlierCaps) {
  FilterPolicy policy;
  AdaptationLimits limits;
  limits.output = Display(1280, 720);
  limits.output.overload_height = 1080;
  ApplyAdaptationLimits(limits, Ladder(), policy);
  ApplyAdaptationLimits({}, Ladder(), policy);
  EXPECT_TRUE(policy.cap_to_viewport);
  EXPECT_EQ(policy.viewport_height_pixels, 0);
  EXPECT_EQ(policy.decode_drop_max_height, 0);
}

}
}
