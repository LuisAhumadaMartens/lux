#include <cstddef>
#include <cstdint>
#include <vector>

#include "gtest/gtest.h"
#include "ladder_fixture.h"
#include "ladder_player_fixture.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"
#include "player_fixture.h"
#include "umbra/pipeline/sample_source.h"
#include "umbra/player/media_state.h"
#include "umbra/player/statistics.h"

namespace umbra::player::test {
namespace {

constexpr std::size_t kSegmentBytes = 1'000'000;
constexpr double kLowestDeclaredBps = 800'000;
constexpr double kHighestDeclaredBps = 12'000'000;
constexpr double kSegmentSeconds = 4;
constexpr int kMaximumSteps = 80;

class DeliveryStatisticsPlayerTest : public LadderPlayerTest {
 protected:
  std::vector<uint8_t> SegmentBody() override {
    std::vector<uint8_t> body = pipeline::test::ReadLadderSegmentFixture();
    const std::size_t padding = kSegmentBytes - body.size();
    body.insert(body.end(),
                {static_cast<uint8_t>(padding >> 24),
                 static_cast<uint8_t>(padding >> 16),
                 static_cast<uint8_t>(padding >> 8),
                 static_cast<uint8_t>(padding), 'f', 'r', 'e', 'e'});
    body.resize(kSegmentBytes, 0);
    return body;
  }

  void SetUp() override {
    LadderPlayerTest::SetUp();
    Do([this] {
      player_->set_preload(Preload::kAuto);
      ASSERT_FALSE(player_->settings()
                       .Set("buffer.forward_goal_ms", std::int64_t{600'000})
                       .has_value());
    });
  }

  [[nodiscard]] StatisticsSnapshot Snapshot() const {
    return player_->Statistics();
  }

  void StepUntilSwitches(std::uint64_t count) {
    for (int step = 0; step < kMaximumSteps; ++step) {
      if (Snapshot().rendition_switch_count.value.value_or(0) >= count) {
        return;
      }
      Steps(1);
    }
    FAIL() << "no " << count << " switches after " << kMaximumSteps << " steps";
  }
};

TEST_F(DeliveryStatisticsPlayerTest, TwoAutomaticSwitchesAreCounted) {
  Start();
  Steps(1);
  EXPECT_EQ(Snapshot().rendition_switch_count.value, 0U);
  SetOutput(1280, 720, 0);
  StepUntilSwitches(1);
  EXPECT_EQ(Renditions().back(), "p720");
  SetOutput(1280, 720, 720);
  StepUntilSwitches(2);
  EXPECT_EQ(Renditions().back(), "p360");
  Steps(2);
  EXPECT_EQ(Snapshot().rendition_switch_count.value, 2U);
}

TEST_F(DeliveryStatisticsPlayerTest, BitRatesComeFromTheDeliveredBytes) {
  Start();
  Steps(1);
  SetOutput(1280, 720, 0);
  StepUntilSwitches(1);
  const StatisticsSnapshot snapshot = Snapshot();
  ASSERT_TRUE(snapshot.average_segment_bitrate_bps.value.has_value());
  ASSERT_TRUE(snapshot.average_playback_bitrate_kbps.value.has_value());
  const double expected_bps = kSegmentBytes * 8 / kSegmentSeconds;
  EXPECT_GT(expected_bps, kLowestDeclaredBps);
  EXPECT_LT(expected_bps, kHighestDeclaredBps);
  EXPECT_NEAR(*snapshot.average_segment_bitrate_bps.value, expected_bps, 1.0);
  EXPECT_NEAR(*snapshot.average_playback_bitrate_kbps.value,
              expected_bps / 1000, 0.001);
}

TEST_F(DeliveryStatisticsPlayerTest, ASteadyRenditionCountsNoSwitch) {
  Do([this] { ASSERT_FALSE(player_->settings().Set("abr.enabled", false)); });
  Start();
  Steps(12);
  EXPECT_EQ(Snapshot().rendition_switch_count.value, 0U);
  EXPECT_TRUE(Snapshot().average_segment_bitrate_bps.value.has_value());
}

class SourceWithoutDeliveriesTest : public PlayerFixture {};

class SourceDeliveryTest : public PlayerFixture {
 protected:
  void SetUp() override {
    Create();
    SetSrc("https://example.test/a.mpd");
    Open();
  }

  void Delivered(penumbra::SeekTicket ticket, const char* rendition,
                 int64_t bitrate_bps) {
    Do([&] {
      source_->sink->OnMediaDelivered(
          ticket, kVideoTrack,
          pipeline::DeliveredMedia{
              .type = penumbra::StreamType::kVideo,
              .rendition_id = rendition,
              .bitrate_bps = bitrate_bps,
              .bytes = 500'000,
              .start = penumbra::MediaTime::Zero(),
              .duration = penumbra::TimeDelta::FromSeconds(4)});
    });
  }
};

TEST_F(SourceDeliveryTest, ASeekIntoAnotherRenditionCountsOneSwitch) {
  const penumbra::SeekTicket first = Fake()->Ticket();
  Delivered(first, "high", 5'000'000);
  EXPECT_EQ(player_->Statistics().rendition_switch_count.value, 0U);
  Do([this] { EXPECT_TRUE(player_->set_current_time(2.0)); });
  const penumbra::SeekTicket second = Fake()->Ticket();
  ASSERT_NE(first, second);
  Delivered(second, "low", 1'000'000);
  EXPECT_EQ(player_->Statistics().rendition_switch_count.value, 1U);
  Delivered(second, "low", 1'000'000);
  EXPECT_EQ(player_->Statistics().rendition_switch_count.value, 1U);
}

TEST_F(SourceDeliveryTest, MediaOfAnEarlierSeekIsIgnored) {
  const penumbra::SeekTicket first = Fake()->Ticket();
  Delivered(first, "high", 5'000'000);
  Do([this] { EXPECT_TRUE(player_->set_current_time(2.0)); });
  Delivered(first, "low", 1'000'000);
  const StatisticsSnapshot snapshot = player_->Statistics();
  EXPECT_EQ(snapshot.rendition_switch_count.value, 0U);
}

TEST_F(SourceWithoutDeliveriesTest, ReportsNoBitRatesAndNoSwitches) {
  Create();
  SetSrc("https://example.test/a.mp4");
  Open();
  Preroll(2);
  const StatisticsSnapshot snapshot = player_->Statistics();
  EXPECT_EQ(snapshot.rendition_switch_count.value, 0U);
  EXPECT_FALSE(snapshot.average_segment_bitrate_bps.value.has_value());
  EXPECT_FALSE(snapshot.average_playback_bitrate_kbps.value.has_value());
}

}
}
