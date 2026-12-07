#include "umbra/pipeline/buffer_manager.h"

#include <cstdint>
#include <limits>
#include <optional>

#include "gtest/gtest.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"

namespace umbra::pipeline {
namespace {

using penumbra::MediaTime;
using penumbra::StreamType;

constexpr std::int64_t kNoLimit = std::numeric_limits<std::int64_t>::max();

TEST(BufferManagerTest, DefaultsMatchBufferSettings) {
  const BufferManager::Config config;
  EXPECT_EQ(config.forward_goal_ms, 30000);
  EXPECT_EQ(config.back_goal_ms, 10000);
  EXPECT_EQ(config.video_max_bytes, 134217728U);
  EXPECT_EQ(config.audio_max_bytes, 16777216U);
}

TEST(BufferManagerTest, StopsFetchesAtTheForwardGoal) {
  BufferManager::Config config;
  config.forward_goal_ms = 5000;
  const BufferManager manager(config);

  EXPECT_TRUE(manager.CanFetch(StreamType::kVideo, MediaTime::Zero(),
                               MediaTime::Zero(), 0, kNoLimit));
  EXPECT_TRUE(manager.CanFetch(StreamType::kVideo, MediaTime::Zero(),
                               MediaTime::FromMilliseconds(4999), 0, kNoLimit));
  EXPECT_FALSE(manager.CanFetch(StreamType::kVideo, MediaTime::Zero(),
                                MediaTime::FromMilliseconds(5000), 0,
                                kNoLimit));
}

TEST(BufferManagerTest, TheGoalIsMeasuredFromThePlayhead) {
  BufferManager::Config config;
  config.forward_goal_ms = 5000;
  const BufferManager manager(config);

  EXPECT_FALSE(manager.CanFetch(StreamType::kVideo, MediaTime::Zero(),
                                MediaTime::FromMilliseconds(6000), 0,
                                kNoLimit));
  EXPECT_TRUE(manager.CanFetch(StreamType::kVideo,
                               MediaTime::FromMilliseconds(2000),
                               MediaTime::FromMilliseconds(6000), 0, kNoLimit));
}

TEST(BufferManagerTest, AnUnknownBufferedEndCountsAsNothingAhead) {
  const BufferManager manager;

  EXPECT_TRUE(manager.CanFetch(StreamType::kAudio, MediaTime::Zero(),
                               MediaTime::Unknown(), 0, kNoLimit));
  EXPECT_FALSE(manager.CanFetch(StreamType::kAudio, MediaTime::Unknown(),
                                MediaTime::Zero(), 0, kNoLimit));
}

TEST(BufferManagerTest, ALimitLowersTheGoalForOneDecision) {
  const BufferManager manager;

  EXPECT_FALSE(manager.CanFetch(StreamType::kVideo, MediaTime::Zero(),
                                MediaTime::FromMilliseconds(2000), 0, 2000));
  EXPECT_TRUE(manager.CanFetch(StreamType::kVideo, MediaTime::Zero(),
                               MediaTime::FromMilliseconds(1999), 0, 2000));
}

TEST(BufferManagerTest, ByteBudgetsAreKeptPerMediaType) {
  BufferManager::Config config;
  config.video_max_bytes = 1000;
  config.audio_max_bytes = 300;
  const BufferManager manager(config);

  EXPECT_TRUE(manager.WithinBudget(StreamType::kVideo, 999));
  EXPECT_FALSE(manager.WithinBudget(StreamType::kVideo, 1000));
  EXPECT_TRUE(manager.WithinBudget(StreamType::kAudio, 299));
  EXPECT_FALSE(manager.WithinBudget(StreamType::kAudio, 300));
  EXPECT_FALSE(manager.CanFetch(StreamType::kAudio, MediaTime::Zero(),
                                MediaTime::Zero(), 300, kNoLimit));
}

TEST(BufferManagerTest, PressureReducesBudgetAndForwardGoal) {
  BufferManager::Config config;
  config.forward_goal_ms = 20000;
  config.video_max_bytes = 1000;
  BufferManager manager(config);
  EXPECT_TRUE(manager.CanFetch(StreamType::kVideo, MediaTime::Zero(),
                               MediaTime::FromMilliseconds(4000), 600,
                               kNoLimit));

  manager.SetMemoryPressure(penumbra::MemoryPressure::kCritical);

  EXPECT_EQ(manager.EffectiveForwardGoalMs(), 10000);
  EXPECT_FALSE(manager.WithinBudget(StreamType::kVideo, 500));
  EXPECT_FALSE(manager.CanFetch(StreamType::kVideo, MediaTime::Zero(),
                                MediaTime::FromMilliseconds(4000), 600,
                                kNoLimit));
  manager.SetMemoryPressure(penumbra::MemoryPressure::kModerate);
  EXPECT_EQ(manager.EffectiveForwardGoalMs(), 15000);
  EXPECT_TRUE(manager.WithinBudget(StreamType::kVideo, 749));
  EXPECT_FALSE(manager.WithinBudget(StreamType::kVideo, 750));
  manager.SetMemoryPressure(penumbra::MemoryPressure::kNormal);
  EXPECT_EQ(manager.EffectiveForwardGoalMs(), 20000);
  EXPECT_TRUE(manager.WithinBudget(StreamType::kVideo, 999));
}

TEST(BufferManagerTest, PressureNeverLowersTheGoalBelowOneSecond) {
  BufferManager::Config config;
  config.forward_goal_ms = 1000;
  BufferManager manager(config);

  manager.SetMemoryPressure(penumbra::MemoryPressure::kCritical);

  EXPECT_EQ(manager.EffectiveForwardGoalMs(), 1000);
}

TEST(BufferManagerTest, PortBudgetCanLowerTheConfiguredLimit) {
  BufferManager::Config config;
  config.video_max_bytes = 1000;
  config.audio_max_bytes = 1000;
  BufferManager manager(config);
  manager.SetPortBudgets(
      {.video_max_bytes = 100, .audio_max_bytes = std::nullopt});

  EXPECT_TRUE(manager.WithinBudget(StreamType::kVideo, 99));
  EXPECT_FALSE(manager.WithinBudget(StreamType::kVideo, 100));
  EXPECT_TRUE(manager.WithinBudget(StreamType::kAudio, 999));
}

TEST(BufferManagerTest, APortBudgetNeverRaisesTheConfiguredLimit) {
  BufferManager::Config config;
  config.video_max_bytes = 100;
  BufferManager manager(config);
  manager.SetPortBudgets(
      {.video_max_bytes = 1000, .audio_max_bytes = std::nullopt});

  EXPECT_FALSE(manager.WithinBudget(StreamType::kVideo, 100));
}

TEST(BufferManagerTest, TheBackCutoffFollowsTheBackGoal) {
  BufferManager::Config config;
  config.back_goal_ms = 3000;
  const BufferManager manager(config);

  EXPECT_EQ(manager.BackCutoff(MediaTime::FromMilliseconds(10000)),
            MediaTime::FromMilliseconds(7000));
}

TEST(BufferManagerTest, PressureEvictsTheWholeBackBuffer) {
  BufferManager::Config config;
  config.back_goal_ms = 3000;
  BufferManager manager(config);

  manager.SetMemoryPressure(penumbra::MemoryPressure::kModerate);

  EXPECT_EQ(manager.BackCutoff(MediaTime::FromMilliseconds(10000)),
            MediaTime::FromMilliseconds(10000));
  manager.SetMemoryPressure(penumbra::MemoryPressure::kNormal);
  EXPECT_EQ(manager.BackCutoff(MediaTime::FromMilliseconds(10000)),
            MediaTime::FromMilliseconds(7000));
}

TEST(BufferManagerTest, ConfigChangesAffectTheNextDecision) {
  BufferManager manager;
  EXPECT_TRUE(manager.CanFetch(StreamType::kVideo, MediaTime::Zero(),
                               MediaTime::FromMilliseconds(20000), 0,
                               kNoLimit));

  BufferManager::Config config;
  config.forward_goal_ms = 10000;
  ASSERT_TRUE(manager.SetConfig(config));

  EXPECT_FALSE(manager.CanFetch(StreamType::kVideo, MediaTime::Zero(),
                                MediaTime::FromMilliseconds(10000), 0,
                                kNoLimit));
  EXPECT_EQ(manager.GetConfig().forward_goal_ms, 10000);
}

TEST(BufferManagerTest, AnInvalidConfigIsRejectedAndKeepsTheOldOne) {
  BufferManager manager;
  BufferManager::Config config;
  config.forward_goal_ms = 10;

  EXPECT_FALSE(manager.SetConfig(config));
  EXPECT_EQ(manager.GetConfig().forward_goal_ms, 30000);
}

}
}
