#include "umbra/pipeline/output_conditions_tracker.h"

#include <cstdint>

#include "gtest/gtest.h"
#include "penumbra/interface/port_types.h"

namespace umbra::pipeline {
namespace {

penumbra::OutputConditions Conditions(std::int32_t width, std::int32_t height,
                                      std::int32_t overload) {
  return penumbra::OutputConditions{.display_width = width,
                                    .display_height = height,
                                    .overload_height = overload};
}

TEST(OutputConditionsTrackerTest, StartsUnknown) {
  const OutputConditionsTracker tracker;
  EXPECT_EQ(tracker.Current(), penumbra::OutputConditions{});
}

TEST(OutputConditionsTrackerTest, AKnownDisplayReplacesTheEarlierOne) {
  OutputConditionsTracker tracker;
  EXPECT_TRUE(tracker.Observe(Conditions(1280, 720, 0)));
  EXPECT_EQ(tracker.Current(), Conditions(1280, 720, 0));
  EXPECT_FALSE(tracker.Observe(Conditions(1280, 720, 0)));
  EXPECT_TRUE(tracker.Observe(Conditions(3840, 2160, 0)));
  EXPECT_EQ(tracker.Current(), Conditions(3840, 2160, 0));
  EXPECT_TRUE(tracker.Observe(Conditions(320, 180, 0)));
  EXPECT_EQ(tracker.Current(), Conditions(320, 180, 0));
}

TEST(OutputConditionsTrackerTest, AnUnknownDisplayKeepsTheLastKnownOne) {
  OutputConditionsTracker tracker;
  ASSERT_TRUE(tracker.Observe(Conditions(1280, 720, 0)));
  EXPECT_FALSE(tracker.Observe(Conditions(0, 0, 0)));
  EXPECT_EQ(tracker.Current(), Conditions(1280, 720, 0));
}

TEST(OutputConditionsTrackerTest, AMalformedDisplayIsIgnored) {
  OutputConditionsTracker tracker;
  ASSERT_TRUE(tracker.Observe(Conditions(1280, 720, 0)));
  EXPECT_FALSE(tracker.Observe(Conditions(1920, 0, 0)));
  EXPECT_FALSE(tracker.Observe(Conditions(0, 1080, 0)));
  EXPECT_FALSE(tracker.Observe(Conditions(-1920, 1080, 0)));
  EXPECT_FALSE(tracker.Observe(Conditions(1920, -1080, 0)));
  EXPECT_EQ(tracker.Current(), Conditions(1280, 720, 0));
}

TEST(OutputConditionsTrackerTest, TheOverloadOnlyEverLowers) {
  OutputConditionsTracker tracker;
  EXPECT_TRUE(tracker.Observe(Conditions(0, 0, 1080)));
  EXPECT_EQ(tracker.Current().overload_height, 1080);
  EXPECT_FALSE(tracker.Observe(Conditions(0, 0, 2160)));
  EXPECT_EQ(tracker.Current().overload_height, 1080);
  EXPECT_FALSE(tracker.Observe(Conditions(0, 0, 1080)));
  EXPECT_TRUE(tracker.Observe(Conditions(0, 0, 720)));
  EXPECT_EQ(tracker.Current().overload_height, 720);
}

TEST(OutputConditionsTrackerTest, AReportWithoutOverloadKeepsTheOverload) {
  OutputConditionsTracker tracker;
  ASSERT_TRUE(tracker.Observe(Conditions(1280, 720, 1080)));
  EXPECT_FALSE(tracker.Observe(Conditions(1280, 720, 0)));
  EXPECT_FALSE(tracker.Observe(Conditions(1280, 720, -1)));
  EXPECT_EQ(tracker.Current(), Conditions(1280, 720, 1080));
}

TEST(OutputConditionsTrackerTest, DisplayAndOverloadAreIndependent) {
  OutputConditionsTracker tracker;
  ASSERT_TRUE(tracker.Observe(Conditions(1280, 720, 1080)));
  EXPECT_TRUE(tracker.Observe(Conditions(3840, 2160, 0)));
  EXPECT_EQ(tracker.Current(), Conditions(3840, 2160, 1080));
  EXPECT_TRUE(tracker.Observe(Conditions(0, 0, 720)));
  EXPECT_EQ(tracker.Current(), Conditions(3840, 2160, 720));
}

TEST(OutputConditionsTrackerTest, ResetForgetsEverything) {
  OutputConditionsTracker tracker;
  ASSERT_TRUE(tracker.Observe(Conditions(1280, 720, 1080)));
  tracker.Reset();
  EXPECT_EQ(tracker.Current(), penumbra::OutputConditions{});
  EXPECT_TRUE(tracker.Observe(Conditions(0, 0, 2160)));
  EXPECT_EQ(tracker.Current().overload_height, 2160);
}

TEST(OutputConditionsTrackerTest, FlagsOnlyALoweredOverload) {
  OutputConditionsTracker tracker;
  EXPECT_FALSE(tracker.OverloadLowered());
  ASSERT_TRUE(tracker.Observe(Conditions(1280, 720, 0)));
  EXPECT_FALSE(tracker.OverloadLowered());
  ASSERT_TRUE(tracker.Observe(Conditions(0, 0, 1080)));
  EXPECT_TRUE(tracker.OverloadLowered());
  tracker.AcknowledgeOverload();
  EXPECT_FALSE(tracker.OverloadLowered());
  EXPECT_FALSE(tracker.Observe(Conditions(0, 0, 1080)));
  EXPECT_FALSE(tracker.Observe(Conditions(0, 0, 2160)));
  EXPECT_TRUE(tracker.Observe(Conditions(3840, 2160, 0)));
  EXPECT_FALSE(tracker.OverloadLowered());
  EXPECT_TRUE(tracker.Observe(Conditions(0, 0, 720)));
  EXPECT_TRUE(tracker.OverloadLowered());
}

TEST(OutputConditionsTrackerTest,
     TheLoweredFlagSurvivesFurtherReportsAndReset) {
  OutputConditionsTracker tracker;
  ASSERT_TRUE(tracker.Observe(Conditions(0, 0, 1080)));
  EXPECT_FALSE(tracker.Observe(Conditions(0, 0, 1080)));
  EXPECT_TRUE(tracker.OverloadLowered());
  tracker.Reset();
  EXPECT_FALSE(tracker.OverloadLowered());
}

}
}
