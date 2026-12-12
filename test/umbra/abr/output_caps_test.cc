#include "umbra/abr/output_caps.h"

#include <cstddef>
#include <cstdint>
#include <optional>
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

struct Limits {
  bool cap_to_display = true;
  penumbra::OutputConditions output;
};

std::vector<std::int32_t> EligibleHeights(const Limits& limits) {
  FilterPolicy policy;
  ApplyOutputCaps(limits.output, limits.cap_to_display, Ladder(), policy);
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

TEST(ApplyOutputCapsTest, DefaultLimitsLeaveEveryRenditionEligible) {
  EXPECT_EQ(EligibleHeights({}),
            (std::vector<std::int32_t>{360, 720, 1080, 2160}));
}

TEST(ApplyOutputCapsTest, TheDisplayCapsAtTheSmallestSufficientHeight) {
  Limits limits;
  limits.output = Display(1280, 900);
  EXPECT_EQ(EligibleHeights(limits), (std::vector<std::int32_t>{360, 720}));
  limits.output = Display(1300, 900);
  EXPECT_EQ(EligibleHeights(limits),
            (std::vector<std::int32_t>{360, 720, 1080}));
  limits.output = Display(7680, 4320);
  EXPECT_EQ(EligibleHeights(limits),
            (std::vector<std::int32_t>{360, 720, 1080, 2160}));
}

TEST(ApplyOutputCapsTest, APortraitPhoneIsCappedByItsWidth) {
  Limits limits;
  limits.output = Display(1179, 2556);
  EXPECT_EQ(EligibleHeights(limits), (std::vector<std::int32_t>{360, 720}));
}

TEST(ApplyOutputCapsTest, TurningTheDisplayCapOffIgnoresTheDisplay) {
  Limits limits;
  limits.cap_to_display = false;
  limits.output = Display(640, 360);
  FilterPolicy policy;
  ApplyOutputCaps(limits.output, limits.cap_to_display, Ladder(), policy);
  EXPECT_FALSE(policy.cap_to_viewport);
  EXPECT_EQ(policy.viewport_height_pixels, 0);
  EXPECT_EQ(EligibleHeights(limits),
            (std::vector<std::int32_t>{360, 720, 1080, 2160}));
}

TEST(ApplyOutputCapsTest, AnOverloadExcludesItsHeightAndAbove) {
  Limits limits;
  limits.output.overload_height = 1080;
  EXPECT_EQ(EligibleHeights(limits), (std::vector<std::int32_t>{360, 720}));
  limits.output.overload_height = 360;
  EXPECT_EQ(EligibleHeights(limits), (std::vector<std::int32_t>{360}));
}

TEST(ApplyOutputCapsTest, TheOverloadAppliesWithTheDisplayCapOff) {
  Limits limits;
  limits.cap_to_display = false;
  limits.output = Display(640, 360);
  limits.output.overload_height = 2160;
  EXPECT_EQ(EligibleHeights(limits),
            (std::vector<std::int32_t>{360, 720, 1080}));
}

TEST(ApplyOutputCapsTest, TheLowerOfTheTwoCapsWins) {
  Limits limits;
  limits.output = Display(1920, 1080);
  limits.output.overload_height = 1080;
  EXPECT_EQ(EligibleHeights(limits), (std::vector<std::int32_t>{360, 720}));
  limits.output = Display(640, 360);
  limits.output.overload_height = 2160;
  EXPECT_EQ(EligibleHeights(limits), (std::vector<std::int32_t>{360}));
}

TEST(ApplyOutputCapsTest, OtherPolicyFieldsAreLeftAlone) {
  FilterPolicy policy;
  policy.max_height = 1080;
  policy.max_bitrate_bps = 5000000;
  policy.cmsd_max_bitrate_bps = 3000000;
  policy.manual_selection = "720";
  Limits limits;
  limits.output = Display(1280, 720);
  ApplyOutputCaps(limits.output, limits.cap_to_display, Ladder(), policy);
  EXPECT_EQ(policy.max_height, 1080);
  EXPECT_EQ(policy.max_bitrate_bps, 5000000);
  EXPECT_EQ(policy.cmsd_max_bitrate_bps, 3000000);
  EXPECT_EQ(policy.manual_selection, "720");
  EXPECT_EQ(policy.viewport_height_pixels, 720);
  EXPECT_EQ(policy.decode_drop_max_height, 0);
}

TEST(ApplyOutputCapsTest, ApplyingAgainReplacesTheEarlierCaps) {
  FilterPolicy policy;
  Limits limits;
  limits.output = Display(1280, 720);
  limits.output.overload_height = 1080;
  ApplyOutputCaps(limits.output, limits.cap_to_display, Ladder(), policy);
  ApplyOutputCaps({}, true, Ladder(), policy);
  EXPECT_TRUE(policy.cap_to_viewport);
  EXPECT_EQ(policy.viewport_height_pixels, 0);
  EXPECT_EQ(policy.decode_drop_max_height, 0);
}

std::optional<HeightCap> CapOf(const Limits& limits,
                               std::int32_t max_height = 0) {
  FilterPolicy policy;
  policy.max_height = max_height;
  ApplyOutputCaps(limits.output, limits.cap_to_display, Ladder(), policy);
  return LowestHeightCap(policy, Ladder());
}

TEST(LowestHeightCapTest, NoLimitMeansNoCap) {
  EXPECT_FALSE(CapOf({}).has_value());
  Limits limits;
  limits.output = Display(7680, 4320);
  EXPECT_FALSE(CapOf(limits).has_value());
  EXPECT_FALSE(CapOf({}, 2160).has_value());
  EXPECT_FALSE(CapOf({}, 4320).has_value());
}

TEST(LowestHeightCapTest, ASmallDisplayNamesTheSmallestSufficientHeight) {
  Limits limits;
  limits.output = Display(1280, 900);
  const auto cap = CapOf(limits);
  ASSERT_TRUE(cap.has_value());
  EXPECT_EQ(cap->height, 720);
  EXPECT_EQ(cap->reason, FilterReason::kViewport);
}

TEST(LowestHeightCapTest, TurningTheDisplayCapOffRemovesIt) {
  Limits limits;
  limits.cap_to_display = false;
  limits.output = Display(640, 360);
  EXPECT_FALSE(CapOf(limits).has_value());
}

TEST(LowestHeightCapTest, AnOverloadLowersTheCapBelowTheDisplay) {
  Limits limits;
  limits.output = Display(1920, 1080);
  auto cap = CapOf(limits);
  ASSERT_TRUE(cap.has_value());
  EXPECT_EQ(cap->height, 1080);
  EXPECT_EQ(cap->reason, FilterReason::kViewport);
  limits.output.overload_height = 1080;
  cap = CapOf(limits);
  ASSERT_TRUE(cap.has_value());
  EXPECT_EQ(cap->height, 720);
  EXPECT_EQ(cap->reason, FilterReason::kDecodeDropCap);
}

TEST(LowestHeightCapTest, TheSettingNamesTheTallestHeightWithinIt) {
  const auto cap = CapOf({}, 900);
  ASSERT_TRUE(cap.has_value());
  EXPECT_EQ(cap->height, 720);
  EXPECT_EQ(cap->reason, FilterReason::kMaximumHeight);
}

TEST(LowestHeightCapTest, ASettingBelowTheLadderNamesTheLowestRendition) {
  const auto cap = CapOf({}, 100);
  ASSERT_TRUE(cap.has_value());
  EXPECT_EQ(cap->height, 360);
  EXPECT_EQ(cap->reason, FilterReason::kMaximumHeight);
}

TEST(LowestHeightCapTest, TheLowestOfTheThreeWinsAndTiesGoToTheDisplay) {
  Limits limits;
  limits.output = Display(1280, 720);
  auto cap = CapOf(limits, 1080);
  ASSERT_TRUE(cap.has_value());
  EXPECT_EQ(cap->height, 720);
  EXPECT_EQ(cap->reason, FilterReason::kViewport);
  cap = CapOf(limits, 360);
  ASSERT_TRUE(cap.has_value());
  EXPECT_EQ(cap->height, 360);
  EXPECT_EQ(cap->reason, FilterReason::kMaximumHeight);
  limits.output.overload_height = 720;
  cap = CapOf(limits, 1080);
  ASSERT_TRUE(cap.has_value());
  EXPECT_EQ(cap->height, 360);
  EXPECT_EQ(cap->reason, FilterReason::kDecodeDropCap);
}

TEST(LowestHeightCapTest, AnAudioOnlyLadderHasNoCap) {
  FilterPolicy policy;
  policy.max_height = 720;
  policy.decode_drop_max_height = 360;
  EXPECT_FALSE(LowestHeightCap(policy, {}).has_value());
}

}
}
