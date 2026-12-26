#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/strings/str_join.h"
#include "ad_timeline_fixture.h"
#include "element_harness.h"
#include "gtest/gtest.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "umbra/pipeline/live_timeline.h"
#include "umbra/player/ad_breaks.h"
#include "umbra/player/player.h"

namespace umbra::player::conformance {
namespace {

std::string ReadFile(const std::filesystem::path& path) {
  std::ifstream stream(path);
  return {std::istreambuf_iterator<char>(stream),
          std::istreambuf_iterator<char>()};
}

std::vector<std::filesystem::path> FixtureFiles() {
  std::vector<std::filesystem::path> files;
  for (const auto& entry :
       std::filesystem::directory_iterator(LUX_AD_TIMELINE_DIRECTORY)) {
    if (entry.path().extension() == ".timeline") {
      files.push_back(entry.path());
    }
  }
  std::ranges::sort(files);
  return files;
}

std::string ParameterName(
    const ::testing::TestParamInfo<std::filesystem::path>& info) {
  std::string name = info.param.stem().string();
  std::ranges::replace(name, '-', '_');
  return name;
}

bool SetBreaks(Player& player, const AdTimelineFixture& fixture) {
  switch (fixture.model) {
    case AdTimelineModel::kStitched:
    case AdTimelineModel::kStitchedLive: {
      std::vector<StitchedAdBreak> breaks;
      breaks.reserve(fixture.breaks.size());
      for (const AdTimelineBreak& ad_break : fixture.breaks) {
        breaks.push_back({.id = ad_break.id,
                          .start = ad_break.start,
                          .duration = ad_break.duration});
      }
      return player.SetStitchedAdBreaks(breaks);
    }
    case AdTimelineModel::kServerGuided: {
      std::vector<InterstitialAdBreak> breaks;
      breaks.reserve(fixture.breaks.size());
      for (const AdTimelineBreak& ad_break : fixture.breaks) {
        breaks.push_back({.id = ad_break.id,
                          .content_start = ad_break.content_start,
                          .duration = ad_break.duration,
                          .resume_offset = ad_break.resume_offset});
      }
      return player.SetServerGuidedAdBreaks(breaks);
    }
    case AdTimelineModel::kClientSide: {
      std::vector<ClientSideAdBreak> breaks;
      breaks.reserve(fixture.breaks.size());
      for (const AdTimelineBreak& ad_break : fixture.breaks) {
        breaks.push_back(
            {.id = ad_break.id, .content_start = ad_break.content_start});
      }
      return player.SetClientSideAdBreaks(breaks);
    }
  }
  return false;
}

class AdTimelineConformance
    : public ElementHarness,
      public ::testing::WithParamInterface<std::filesystem::path> {
 protected:
  void DescribeLiveWindow() {
    source_->description.duration = penumbra::MediaTime::Infinite();
    source_->description.live = pipeline::LiveTimeline{
        .window_start = penumbra::MediaTime::FromSeconds(0),
        .edge = penumbra::MediaTime::FromSeconds(120),
        .target_latency = penumbra::TimeDelta::FromSeconds(6),
        .min_latency = penumbra::TimeDelta::FromSeconds(3),
        .max_latency = penumbra::TimeDelta::FromSeconds(12),
        .min_rate = 1.0,
        .max_rate = 1.0,
        .edge_step = penumbra::TimeDelta::FromSeconds(2),
        .segment_duration = penumbra::TimeDelta::FromSeconds(2),
        .clock_position = std::nullopt};
    source_->description.start_position = penumbra::MediaTime::FromSeconds(0);
  }
};

TEST_P(AdTimelineConformance, ReportsTheFixtureTimeline) {
  AdTimelineFixture fixture;
  std::string error;
  ASSERT_TRUE(ParseAdTimelineFixture(ReadFile(GetParam()), fixture, error))
      << error;
  EXPECT_EQ(fixture.name, GetParam().stem().string());
  EXPECT_TRUE(fixture.provenance.starts_with("ADR-0048 "));
  StartElement();
  BeginLoad(120000);
  if (fixture.model == AdTimelineModel::kStitchedLive) {
    DescribeLiveWindow();
  }
  Open();
  Preroll();
  Pull();
  PlayWithMarkers();
  PortState(penumbra::PlayerState::kPresenting);
  Pull();
  Do([this, &fixture] { EXPECT_TRUE(SetBreaks(*player_, fixture)); });
  Pull();
  Do([this, &fixture] {
    const std::vector<AdBreakInfo> breaks = player_->ad_breaks();
    ASSERT_EQ(breaks.size(), fixture.expected_breaks.size());
    for (size_t index = 0; index < breaks.size(); ++index) {
      const AdTimelineExpectedBreak& expected = fixture.expected_breaks[index];
      SCOPED_TRACE(expected.id);
      EXPECT_EQ(breaks[index].id, expected.id);
      EXPECT_DOUBLE_EQ(breaks[index].start, expected.start);
      EXPECT_DOUBLE_EQ(breaks[index].end, expected.end);
      EXPECT_DOUBLE_EQ(breaks[index].content_start, expected.content_start);
      EXPECT_DOUBLE_EQ(breaks[index].content_resume, expected.content_resume);
    }
  });
  source_->Hold();
  for (const AdTimelineExpectedSeek& expected : fixture.expected_seeks) {
    SCOPED_TRACE(expected.target);
    Do([this, &expected] {
      EXPECT_TRUE(player_->set_current_time(expected.target));
      EXPECT_DOUBLE_EQ(player_->current_time(), expected.current_time);
      EXPECT_DOUBLE_EQ(player_->content_time(), expected.content_time);
    });
    Pull();
  }
}

INSTANTIATE_TEST_SUITE_P(Fixtures, AdTimelineConformance,
                         ::testing::ValuesIn(FixtureFiles()), ParameterName);

TEST(AdTimelineFixtureTest, ParsesEveryKey) {
  AdTimelineFixture fixture;
  std::string error;
  ASSERT_TRUE(ParseAdTimelineFixture(
      "scenario: sample\n"
      "provenance: written for this test\n"
      "model: server-guided\n"
      "break: one content_start=4 duration=6 resume_offset=0\n"
      "break: two content_start=9 duration=3\n"
      "expect_break: one start=4 end=10 content_start=4 content_resume=4\n"
      "expect_seek: to=8 current=7 content=7\n",
      fixture, error))
      << error;
  EXPECT_EQ(fixture.name, "sample");
  EXPECT_EQ(fixture.model, AdTimelineModel::kServerGuided);
  ASSERT_EQ(fixture.breaks.size(), 2U);
  EXPECT_DOUBLE_EQ(fixture.breaks[0].content_start, 4.0);
  EXPECT_DOUBLE_EQ(fixture.breaks[0].duration, 6.0);
  EXPECT_EQ(fixture.breaks[0].resume_offset, 0.0);
  EXPECT_FALSE(fixture.breaks[1].resume_offset.has_value());
  ASSERT_EQ(fixture.expected_breaks.size(), 1U);
  EXPECT_DOUBLE_EQ(fixture.expected_breaks[0].end, 10.0);
  ASSERT_EQ(fixture.expected_seeks.size(), 1U);
  EXPECT_DOUBLE_EQ(fixture.expected_seeks[0].target, 8.0);
  EXPECT_DOUBLE_EQ(fixture.expected_seeks[0].current_time, 7.0);
  EXPECT_DOUBLE_EQ(fixture.expected_seeks[0].content_time, 7.0);
}

TEST(AdTimelineFixtureTest, LiveStitchedTakesTheStitchedBreakFields) {
  AdTimelineFixture fixture;
  std::string error;
  ASSERT_TRUE(ParseAdTimelineFixture(
      "scenario: live\n"
      "provenance: written for this test\n"
      "model: stitched-live\n"
      "break: one start=20 duration=10\n"
      "expect_break: one start=20 end=30 content_start=20 content_resume=30\n",
      fixture, error))
      << error;
  EXPECT_EQ(fixture.model, AdTimelineModel::kStitchedLive);
  ASSERT_EQ(fixture.breaks.size(), 1U);
  EXPECT_DOUBLE_EQ(fixture.breaks[0].start, 20.0);
  EXPECT_DOUBLE_EQ(fixture.breaks[0].duration, 10.0);
  EXPECT_FALSE(ParseAdTimelineFixture(
      "scenario: live\n"
      "provenance: written for this test\n"
      "model: stitched-live\n"
      "break: one content_start=20 duration=10\n"
      "expect_break: one start=20 end=30 content_start=20 content_resume=30\n",
      fixture, error));
}

TEST(AdTimelineFixtureTest, RejectsMalformedFixtures) {
  const std::vector<std::vector<std::string>> broken = {
      {"model: stitched"},
      {"model: stitched", "break: x start=1",
       "expect_break: x start=1 end=2 content_start=1 content_resume=1"},
      {"break: x start=1 duration=1"},
      {"model: stitched", "break: x start=1 duration=1 content_start=1"},
      {"model: stitched", "break: x start=one duration=1"},
      {"model: stitched", "break: x start=1 start=2 duration=1"},
      {"model: replaced"},
      {"model: stitched", "model: stitched"},
      {"model: client-side", "break: x",
       "expect_break: x start=1 end=1 content_start=1"},
      {"model: client-side", "break: x content_start=1",
       "expect_break: x start=1 end=1 content_start=1 content_resume=1",
       "expect_seek: to=1 current=1"},
      {"model: client-side", "unknown: 1"},
      {"model: client-side", "no colon"},
  };
  for (const std::vector<std::string>& lines : broken) {
    const std::string text = absl::StrCat("scenario: a\nprovenance: b\n",
                                          absl::StrJoin(lines, "\n"), "\n");
    SCOPED_TRACE(text);
    AdTimelineFixture fixture;
    std::string error;
    EXPECT_FALSE(ParseAdTimelineFixture(text, fixture, error));
    EXPECT_FALSE(error.empty());
  }
}

}
}
