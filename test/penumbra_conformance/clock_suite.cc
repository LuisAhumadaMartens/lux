#include <cstddef>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "gtest/gtest.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port_types.h"
#include "penumbra_conformance/conformance.h"
#include "penumbra_conformance/port_harness.h"

namespace penumbra::conformance {
namespace {

constexpr int kSteps = 10;

PlayerConfig VideoOnlyConfig() {
  PlayerConfig config = DefaultPlayerConfig();
  config.streams = {VideoStream()};
  return config;
}

}

TEST_P(ClockConformance, SnapshotLatencyIsUnknownOrNonNegative) {
  ASSERT_TRUE(Create().ok());
  absl::StatusOr<PlaybackSnapshot> created;
  absl::StatusOr<PlaybackSnapshot> playing;
  absl::StatusOr<PlaybackSnapshot> held;
  Run([&] {
    created = CurrentPlayer().GetSnapshot();
    EXPECT_TRUE(CurrentPlayer().SetPlaybackRate(1).ok());
    playing = CurrentPlayer().GetSnapshot();
    EXPECT_TRUE(CurrentPlayer().SetPlaybackRate(0).ok());
    held = CurrentPlayer().GetSnapshot();
  });
  for (const auto* snapshot : {&created, &playing, &held}) {
    ASSERT_TRUE(snapshot->ok()) << snapshot->status();
    const TimeDelta latency = (*snapshot)->audio_output_latency;
    EXPECT_TRUE(latency.is_unknown() ||
                (latency.is_finite() && latency >= TimeDelta::Zero()));
    const MediaTime position = (*snapshot)->media_time;
    EXPECT_TRUE(position.is_unknown() || position.is_finite());
  }
}

TEST_P(ClockConformance, SnapshotLatencySurvivesSeekAndFlush) {
  ASSERT_TRUE(Create().ok());
  ASSERT_TRUE(DoSeek(2, MediaTime::FromSeconds(5)).ok());
  absl::StatusOr<PlaybackSnapshot> sought;
  Run([&] { sought = CurrentPlayer().GetSnapshot(); });
  ASSERT_TRUE(DoFlush(3).ok());
  absl::StatusOr<PlaybackSnapshot> flushed;
  Run([&] { flushed = CurrentPlayer().GetSnapshot(); });
  for (const auto* snapshot : {&sought, &flushed}) {
    ASSERT_TRUE(snapshot->ok()) << snapshot->status();
    const TimeDelta latency = (*snapshot)->audio_output_latency;
    EXPECT_TRUE(latency.is_unknown() ||
                (latency.is_finite() && latency >= TimeDelta::Zero()));
  }
}

TEST_P(ClockConformance, MediaTimeNeverDecreasesWhilePlaying) {
  LUX_PORT_REQUIRE(Capability::kClockAdvance);
  ASSERT_TRUE(Create(VideoOnlyConfig()).ok());
  ASSERT_TRUE(DoSeek(2, MediaTime::FromSeconds(10)).ok());
  Run([this] { EXPECT_TRUE(CurrentPlayer().SetPlaybackRate(1).ok()); });
  std::vector<MediaTime> positions;
  for (int step = 0; step < kSteps; ++step) {
    absl::StatusOr<PlaybackSnapshot> snapshot;
    Run([&] {
      EXPECT_TRUE(Harness()
                      .AdvancePlayback(CurrentPlayer(), absl::Milliseconds(100))
                      .ok());
      snapshot = CurrentPlayer().GetSnapshot();
    });
    ASSERT_TRUE(snapshot.ok()) << snapshot.status();
    ASSERT_TRUE(snapshot->media_time.is_finite());
    positions.push_back(snapshot->media_time);
  }
  for (size_t i = 1; i < positions.size(); ++i) {
    EXPECT_GE(positions[i], positions[i - 1]) << "step " << i;
  }
  EXPECT_GT(positions.back(), MediaTime::FromSeconds(10));
}

TEST_P(ClockConformance, PausedPlayerDoesNotAdvance) {
  LUX_PORT_REQUIRE(Capability::kClockAdvance);
  ASSERT_TRUE(Create().ok());
  ASSERT_TRUE(DoSeek(2, MediaTime::FromSeconds(3)).ok());
  absl::StatusOr<PlaybackSnapshot> snapshot;
  Run([&] {
    EXPECT_TRUE(CurrentPlayer().SetPlaybackRate(0).ok());
    EXPECT_TRUE(
        Harness().AdvancePlayback(CurrentPlayer(), absl::Seconds(1)).ok());
    snapshot = CurrentPlayer().GetSnapshot();
  });
  ASSERT_TRUE(snapshot.ok()) << snapshot.status();
  EXPECT_EQ(snapshot->media_time, MediaTime::FromSeconds(3));
}

TEST_P(ClockConformance, SeekAfterPlaybackResetsTheClock) {
  LUX_PORT_REQUIRE(Capability::kClockAdvance);
  ASSERT_TRUE(Create(VideoOnlyConfig()).ok());
  Run([this] { EXPECT_TRUE(CurrentPlayer().SetPlaybackRate(1).ok()); });
  Run([this] {
    EXPECT_TRUE(
        Harness().AdvancePlayback(CurrentPlayer(), absl::Seconds(2)).ok());
  });
  absl::StatusOr<PlaybackSnapshot> advanced;
  Run([&] { advanced = CurrentPlayer().GetSnapshot(); });
  ASSERT_TRUE(advanced.ok()) << advanced.status();
  EXPECT_GE(advanced->media_time, MediaTime::FromSeconds(2));
  ASSERT_TRUE(DoSeek(2, MediaTime::FromSeconds(1)).ok());
  absl::StatusOr<PlaybackSnapshot> snapshot;
  Run([&] { snapshot = CurrentPlayer().GetSnapshot(); });
  ASSERT_TRUE(snapshot.ok()) << snapshot.status();
  EXPECT_EQ(snapshot->media_time, MediaTime::FromSeconds(1));
}

TEST_P(ClockConformance, FlushAfterPlaybackPreservesTheClock) {
  LUX_PORT_REQUIRE(Capability::kClockAdvance);
  ASSERT_TRUE(Create(VideoOnlyConfig()).ok());
  ASSERT_TRUE(DoSeek(2, MediaTime::FromSeconds(4)).ok());
  Run([this] { EXPECT_TRUE(CurrentPlayer().SetPlaybackRate(1).ok()); });
  absl::StatusOr<PlaybackSnapshot> before;
  Run([&] {
    EXPECT_TRUE(
        Harness().AdvancePlayback(CurrentPlayer(), absl::Seconds(1)).ok());
    before = CurrentPlayer().GetSnapshot();
  });
  ASSERT_TRUE(before.ok()) << before.status();
  EXPECT_GT(before->media_time, MediaTime::FromSeconds(4));
  ASSERT_TRUE(DoFlush(3).ok());
  absl::StatusOr<PlaybackSnapshot> after;
  Run([&] { after = CurrentPlayer().GetSnapshot(); });
  ASSERT_TRUE(after.ok()) << after.status();
  EXPECT_EQ(after->media_time, before->media_time);
}

}
