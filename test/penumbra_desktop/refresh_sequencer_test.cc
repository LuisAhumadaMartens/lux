#include "penumbra/desktop/video/refresh_sequencer.h"

#include <gtest/gtest.h>

#include <vector>

#include "penumbra/desktop/video/presenter.h"

namespace penumbra::desktop {
namespace {

class FakeLink final : public DisplayLinkSwitch {
 public:
  void SetPaused(bool value) override {
    paused = value;
    changes.push_back(value);
  }

  bool paused = false;
  std::vector<bool> changes;
};

TEST(RefreshSequencerTest, StartsIdleWithThePausedLink) {
  FakeLink link;
  const RefreshSequencer sequencer(link);
  EXPECT_EQ(sequencer.State(), RefreshState::kIdle);
  EXPECT_TRUE(link.paused);
  EXPECT_FALSE(sequencer.IsOpen());
}

TEST(RefreshSequencerTest, ASingleRequestArmsOneRefreshThenSleeps) {
  FakeLink link;
  RefreshSequencer sequencer(link);
  sequencer.Request(RefreshDemand::kSingle);
  EXPECT_EQ(sequencer.State(), RefreshState::kArmed);
  EXPECT_FALSE(link.paused);
  ASSERT_TRUE(sequencer.Open());
  EXPECT_TRUE(sequencer.IsOpen());
  sequencer.Submit();
  sequencer.Close();
  EXPECT_EQ(sequencer.State(), RefreshState::kIdle);
  EXPECT_TRUE(link.paused);
  EXPECT_EQ(sequencer.Counters().opened, 1U);
  EXPECT_EQ(sequencer.Counters().submitted, 1U);
  EXPECT_EQ(sequencer.Counters().skipped, 0U);
}

TEST(RefreshSequencerTest, ContinuousDemandStaysArmedAfterEveryRefresh) {
  FakeLink link;
  RefreshSequencer sequencer(link);
  sequencer.Request(RefreshDemand::kContinuous);
  for (int refresh = 0; refresh < 5; ++refresh) {
    ASSERT_TRUE(sequencer.Open());
    sequencer.Submit();
    sequencer.Close();
    EXPECT_EQ(sequencer.State(), RefreshState::kArmed);
    EXPECT_FALSE(link.paused);
  }
  EXPECT_EQ(link.changes, (std::vector<bool>{true, false}));
  EXPECT_EQ(sequencer.Counters().opened, 5U);
}

TEST(RefreshSequencerTest, ASingleRequestDowngradesContinuousDemand) {
  FakeLink link;
  RefreshSequencer sequencer(link);
  sequencer.Request(RefreshDemand::kContinuous);
  ASSERT_TRUE(sequencer.Open());
  sequencer.Close();
  sequencer.Request(RefreshDemand::kSingle);
  EXPECT_FALSE(sequencer.Continuous());
  EXPECT_EQ(sequencer.State(), RefreshState::kArmed);
  ASSERT_TRUE(sequencer.Open());
  sequencer.Close();
  EXPECT_EQ(sequencer.State(), RefreshState::kIdle);
  EXPECT_TRUE(link.paused);
}

TEST(RefreshSequencerTest, AnOpenRefreshThatPresentsNothingIsSkipped) {
  FakeLink link;
  RefreshSequencer sequencer(link);
  sequencer.Request(RefreshDemand::kSingle);
  ASSERT_TRUE(sequencer.Open());
  sequencer.Close();
  EXPECT_EQ(sequencer.Counters().skipped, 1U);
  EXPECT_EQ(sequencer.Counters().submitted, 0U);
  EXPECT_EQ(sequencer.State(), RefreshState::kIdle);
}

TEST(RefreshSequencerTest, OnlyTheFirstSubmitOfARefreshCounts) {
  FakeLink link;
  RefreshSequencer sequencer(link);
  sequencer.Request(RefreshDemand::kSingle);
  ASSERT_TRUE(sequencer.Open());
  sequencer.Submit();
  sequencer.Submit();
  sequencer.Close();
  EXPECT_EQ(sequencer.Counters().submitted, 1U);
}

TEST(RefreshSequencerTest, ASingleRequestMadeWhileOpenArmsTheNextRefresh) {
  FakeLink link;
  RefreshSequencer sequencer(link);
  sequencer.Request(RefreshDemand::kSingle);
  ASSERT_TRUE(sequencer.Open());
  sequencer.Request(RefreshDemand::kSingle);
  EXPECT_TRUE(sequencer.IsOpen());
  sequencer.Close();
  EXPECT_EQ(sequencer.State(), RefreshState::kArmed);
  EXPECT_FALSE(link.paused);
  ASSERT_TRUE(sequencer.Open());
  sequencer.Close();
  EXPECT_EQ(sequencer.State(), RefreshState::kIdle);
}

TEST(RefreshSequencerTest, AFireWhileIdleOrOpenIsSpurious) {
  FakeLink link;
  RefreshSequencer sequencer(link);
  EXPECT_FALSE(sequencer.Open());
  sequencer.Request(RefreshDemand::kSingle);
  ASSERT_TRUE(sequencer.Open());
  EXPECT_FALSE(sequencer.Open());
  EXPECT_TRUE(sequencer.IsOpen());
  sequencer.Close();
  EXPECT_EQ(sequencer.Counters().spurious, 2U);
  EXPECT_EQ(sequencer.Counters().opened, 1U);
}

TEST(RefreshSequencerTest, SubmitAndCloseOutsideAnOpenRefreshDoNothing) {
  FakeLink link;
  RefreshSequencer sequencer(link);
  sequencer.Submit();
  sequencer.Close();
  EXPECT_EQ(sequencer.State(), RefreshState::kIdle);
  EXPECT_EQ(sequencer.Counters().submitted, 0U);
  EXPECT_EQ(sequencer.Counters().skipped, 0U);
  sequencer.Request(RefreshDemand::kSingle);
  sequencer.Submit();
  sequencer.Close();
  EXPECT_EQ(sequencer.State(), RefreshState::kArmed);
  EXPECT_EQ(sequencer.Counters().submitted, 0U);
}

TEST(RefreshSequencerTest, RepeatedRequestsDoNotTouchTheLinkAgain) {
  FakeLink link;
  RefreshSequencer sequencer(link);
  sequencer.Request(RefreshDemand::kSingle);
  sequencer.Request(RefreshDemand::kSingle);
  sequencer.Request(RefreshDemand::kContinuous);
  EXPECT_EQ(link.changes, (std::vector<bool>{true, false}));
  EXPECT_EQ(sequencer.Counters().requests, 3U);
}

}
}
