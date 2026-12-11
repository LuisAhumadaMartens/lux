#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "fake_port.h"
#include "gtest/gtest.h"
#include "ladder_player_fixture.h"
#include "penumbra/interface/port_types.h"
#include "player_fixture.h"
#include "umbra/pipeline/sample_source.h"
#include "umbra/player/player.h"

namespace umbra::player::test {
namespace {

constexpr std::size_t kUncappedRequests = 3;

class AdaptationLimitsPlayerTest : public LadderPlayerTest {};

TEST_F(AdaptationLimitsPlayerTest, TheFirstRequestsAreNotCappedByTheDisplay) {
  Start();
  SetOutput(1280, 720, 0);
  Steps(1);
  EXPECT_EQ(Renditions().front(), "p2160");
}

TEST_F(AdaptationLimitsPlayerTest,
       RequestsAfterTheFirstSegmentStayWithinTheDisplayCap) {
  Start();
  SetOutput(1280, 720, 0);
  Steps(6);
  ExpectOnly(Settled(kUncappedRequests), "p720");
  const std::vector<std::string> renditions = Renditions();
  EXPECT_EQ(std::ranges::count(renditions, "p1080"), 0);
}

TEST_F(AdaptationLimitsPlayerTest, LoweringTheOverloadMovesTheNextRequestDown) {
  Start();
  SetOutput(1280, 720, 0);
  Steps(4);
  ASSERT_EQ(Renditions().back(), "p720");
  const std::size_t before = Renditions().size();
  SetOutput(1280, 720, 720);
  Steps(3);
  const std::vector<std::string> after = Settled(before + 1);
  ExpectOnly(after, "p360");
}

TEST_F(AdaptationLimitsPlayerTest, AnOverloadIsNotLiftedByALaterHigherReport) {
  Start();
  SetOutput(0, 0, 1080);
  Steps(3);
  SetOutput(0, 0, 2160);
  Steps(3);
  ExpectOnly(Settled(kUncappedRequests), "p720");
}

TEST_F(AdaptationLimitsPlayerTest, TheMaxHeightSettingCapsALoad) {
  Do([this] {
    ASSERT_FALSE(player_->settings().Set("abr.max_height", std::int64_t{1080}));
  });
  Start();
  Steps(6);
  ExpectOnly(Settled(kUncappedRequests), "p1080");
}

TEST_F(AdaptationLimitsPlayerTest, TheMaxHeightSettingAppliesFromTheNextLoad) {
  Start();
  Do([this] {
    ASSERT_FALSE(player_->settings().Set("abr.max_height", std::int64_t{1080}));
  });
  Steps(6);
  ExpectOnly(Settled(kUncappedRequests), "p2160");
}

TEST_F(AdaptationLimitsPlayerTest, TheDisplayCapCanBeSwitchedOffBeforeTheLoad) {
  Do([this] {
    ASSERT_FALSE(player_->settings().Set("abr.cap_to_viewport", false));
  });
  Start();
  SetOutput(1280, 720, 0);
  Steps(6);
  ExpectOnly(Settled(0), "p2160");
}

TEST_F(AdaptationLimitsPlayerTest,
       TurningAdaptationOffKeepsTheSelectedRendition) {
  Do([this] { ASSERT_FALSE(player_->settings().Set("abr.enabled", false)); });
  Start();
  SetOutput(1280, 720, 0);
  Steps(6);
  ExpectOnly(Settled(0), "p2160");
}

TEST_F(AdaptationLimitsPlayerTest,
       TurningAdaptationOffDuringPlaybackKeepsTheCurrentRendition) {
  Start();
  SetOutput(1280, 720, 0);
  Steps(4);
  ASSERT_EQ(Renditions().back(), "p720");
  Do([this] { ASSERT_FALSE(player_->settings().Set("abr.enabled", false)); });
  SetOutput(1280, 720, 720);
  const std::size_t before = Renditions().size();
  Steps(4);
  ExpectOnly(Settled(before), "p720");
}

class AdaptationLimitsHookTest : public PlayerFixture {
 protected:
  void SetUp() override {
    Create();
    SetSrc("https://example.test/a.mpd");
    Open();
  }

  std::optional<pipeline::AdaptationLimits> Limits() {
    std::optional<pipeline::AdaptationLimits> limits;
    Do([&] { limits = source_->sink->AdaptationLimitsFor(Fake()->Ticket()); });
    return limits;
  }

  void SetBoolean(std::string_view key, bool value) {
    Do([&] { ASSERT_FALSE(player_->settings().Set(key, value)); });
  }
};

TEST_F(AdaptationLimitsHookTest,
       TheDefaultsAllowAutomaticSelectionAndTheDisplayCap) {
  const auto limits = Limits();
  ASSERT_TRUE(limits.has_value());
  EXPECT_TRUE(limits->automatic);
  EXPECT_TRUE(limits->cap_to_display);
}

TEST_F(AdaptationLimitsHookTest, TheViewportCapIsReadAtTheTimeOfTheCall) {
  SetBoolean("abr.cap_to_viewport", false);
  ASSERT_TRUE(Limits().has_value());
  EXPECT_FALSE(Limits()->cap_to_display);
  SetBoolean("abr.cap_to_viewport", true);
  EXPECT_TRUE(Limits()->cap_to_display);
}

TEST_F(AdaptationLimitsHookTest, TheAdaptationSwitchIsReadAtTheTimeOfTheCall) {
  SetBoolean("abr.enabled", false);
  ASSERT_TRUE(Limits().has_value());
  EXPECT_FALSE(Limits()->automatic);
  SetBoolean("abr.enabled", true);
  EXPECT_TRUE(Limits()->automatic);
}

TEST_F(AdaptationLimitsHookTest, ThePortConditionsReachTheSource) {
  Do([this] {
    Fake()->SetOutputConditions(
        {.display_width = 640, .display_height = 360, .overload_height = 0});
  });
  const auto limits = Limits();
  ASSERT_TRUE(limits.has_value());
  EXPECT_EQ(limits->output.display_width, 640);
  EXPECT_EQ(limits->output.display_height, 360);
}

}
}
