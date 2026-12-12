#include <cstdint>
#include <optional>

#include "gtest/gtest.h"
#include "ladder_player_fixture.h"
#include "umbra/player/player.h"
#include "umbra/player/statistics.h"

namespace umbra::player::test {
namespace {

class OutputLimitsStatisticsPlayerTest : public LadderPlayerTest {
 protected:
  [[nodiscard]] UnstableDebugStatistics Debug() const {
    const StatisticsSnapshot snapshot = player_->Statistics(true);
    EXPECT_TRUE(snapshot.unstable_debug.has_value());
    return snapshot.unstable_debug.value_or(UnstableDebugStatistics{});
  }
};

TEST_F(OutputLimitsStatisticsPlayerTest, NothingIsReportedBeforeAnyDecision) {
  Start();
  const UnstableDebugStatistics debug = Debug();
  EXPECT_FALSE(debug.display_width.value.has_value());
  EXPECT_FALSE(debug.display_height.value.has_value());
  EXPECT_FALSE(debug.overload_height.value.has_value());
  EXPECT_FALSE(debug.rendition_cap_height.value.has_value());
  EXPECT_FALSE(debug.rendition_cap_reason.value.has_value());
}

TEST_F(OutputLimitsStatisticsPlayerTest, TheFieldsAreOnlyInTheDebugExtension) {
  Start();
  SetOutput(1280, 720, 0);
  Steps(4);
  EXPECT_FALSE(player_->Statistics().unstable_debug.has_value());
}

TEST_F(OutputLimitsStatisticsPlayerTest, ASmallDisplayIsReportedAsTheCap) {
  Start();
  SetOutput(1280, 720, 0);
  Steps(4);
  const UnstableDebugStatistics debug = Debug();
  EXPECT_EQ(debug.display_width.value, 1280);
  EXPECT_EQ(debug.display_height.value, 720);
  EXPECT_FALSE(debug.overload_height.value.has_value());
  EXPECT_EQ(debug.rendition_cap_height.value, 720);
  EXPECT_EQ(debug.rendition_cap_reason.value, RenditionCapReason::kDisplay);
  EXPECT_EQ(debug.rendition_cap_height.stability, MetricStability::kUnstable);
}

TEST_F(OutputLimitsStatisticsPlayerTest, AnOverloadChangesTheReasonToDecode) {
  Start();
  SetOutput(1280, 720, 0);
  Steps(4);
  ASSERT_EQ(Debug().rendition_cap_reason.value, RenditionCapReason::kDisplay);
  SetOutput(1280, 720, 720);
  Steps(3);
  const UnstableDebugStatistics debug = Debug();
  EXPECT_EQ(debug.overload_height.value, 720);
  EXPECT_EQ(debug.rendition_cap_height.value, 360);
  EXPECT_EQ(debug.rendition_cap_reason.value, RenditionCapReason::kDecode);
  EXPECT_EQ(debug.display_height.value, 720);
}

TEST_F(OutputLimitsStatisticsPlayerTest, TheMaxHeightSettingIsReported) {
  Do([this] {
    ASSERT_FALSE(player_->settings().Set("abr.max_height", std::int64_t{1080}));
  });
  Start();
  Steps(4);
  const UnstableDebugStatistics debug = Debug();
  EXPECT_FALSE(debug.display_width.value.has_value());
  EXPECT_EQ(debug.rendition_cap_height.value, 1080);
  EXPECT_EQ(debug.rendition_cap_reason.value, RenditionCapReason::kSetting);
}

TEST_F(OutputLimitsStatisticsPlayerTest, WithTheDisplayCapOffOnlyTheSizeShows) {
  Do([this] {
    ASSERT_FALSE(player_->settings().Set("abr.cap_to_viewport", false));
  });
  Start();
  SetOutput(1280, 720, 0);
  Steps(4);
  const UnstableDebugStatistics debug = Debug();
  EXPECT_EQ(debug.display_width.value, 1280);
  EXPECT_EQ(debug.display_height.value, 720);
  EXPECT_FALSE(debug.rendition_cap_height.value.has_value());
  EXPECT_FALSE(debug.rendition_cap_reason.value.has_value());
}

TEST_F(OutputLimitsStatisticsPlayerTest, ADisplayAsLargeAsTheLadderIsNoCap) {
  Start();
  SetOutput(7680, 4320, 0);
  Steps(4);
  const UnstableDebugStatistics debug = Debug();
  EXPECT_EQ(debug.display_width.value, 7680);
  EXPECT_FALSE(debug.rendition_cap_height.value.has_value());
}

TEST_F(OutputLimitsStatisticsPlayerTest, ANewLoadForgetsTheLimits) {
  Start();
  SetOutput(1280, 720, 720);
  Steps(4);
  ASSERT_TRUE(Debug().rendition_cap_height.value.has_value());
  Do([this] { player_->set_src("https://cdn.example/other.mpd"); });
  const UnstableDebugStatistics debug = Debug();
  EXPECT_FALSE(debug.display_width.value.has_value());
  EXPECT_FALSE(debug.overload_height.value.has_value());
  EXPECT_FALSE(debug.rendition_cap_height.value.has_value());
}

}
}
