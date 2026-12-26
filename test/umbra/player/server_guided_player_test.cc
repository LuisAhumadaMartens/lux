#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "fixture_source.h"
#include "gtest/gtest.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "player_fixture.h"
#include "umbra/player/ad_breaks.h"
#include "umbra/player/events.h"
#include "umbra/player/player.h"
#include "umbra/player/time_ranges.h"

namespace umbra::player::test {
namespace {

using penumbra::MediaTime;
using penumbra::PlayerState;

class ServerGuidedPlayerTest : public PlayerFixture {
 protected:
  void Start(const std::string& policy = "none") {
    Create();
    SetSrc("https://example.test/interstitials.m3u8", 120000);
    Open();
    Preroll();
    StartPlayback();
    PortState(PlayerState::kPresenting);
    Do([&] {
      ASSERT_FALSE(player_->settings()
                       .Set("ads.seek.play_skipped_breaks", policy)
                       .has_value());
    });
  }

  void StartGuided(const std::string& policy = "none") {
    Start(policy);
    Do([&] { ASSERT_TRUE(player_->SetServerGuidedAdBreaks(Breaks())); });
  }

  static std::vector<ServerGuidedAdBreak> Breaks() {
    return {{.id = "replace",
             .content_start = 30.0,
             .duration = 15.0,
             .resume_offset = std::nullopt},
            {.id = "insert",
             .content_start = 60.0,
             .duration = 20.0,
             .resume_offset = 0.0}};
  }

  void FinishSeek() {
    Grant(kVideoTrack);
    Grant(kAudioTrack);
    PortState(PlayerState::kReady);
    PortState(PlayerState::kPresenting);
    Dispatch();
  }

  void PlayTo(int64_t seconds) {
    Do([&] { Fake()->SetMediaTime(MediaTime::FromSeconds(seconds)); });
    Dispatch();
  }

  double Now() {
    double now = 0.0;
    Do([&] { now = player_->current_time(); });
    return now;
  }

  double Content() {
    double content = 0.0;
    Do([&] { content = player_->content_time(); });
    return content;
  }

  std::optional<std::string> BreakId() {
    std::optional<std::string> id;
    Do([&] {
      if (const auto ad_break = player_->current_ad_break()) {
        id = ad_break->id;
      }
    });
    return id;
  }

  std::vector<int64_t> SeekSeconds() {
    std::vector<int64_t> seconds;
    Do([&] {
      for (const MediaTime time : Fake()->Seeks()) {
        seconds.push_back(time.InMicroseconds() / 1'000'000);
      }
    });
    return seconds;
  }
};

TEST_F(ServerGuidedPlayerTest, CurrentTimeReportsContentTimeAroundBreaks) {
  StartGuided();
  PlayTo(10);
  EXPECT_DOUBLE_EQ(Now(), 10.0);
  EXPECT_EQ(BreakId(), std::nullopt);
  PlayTo(70);
  EXPECT_DOUBLE_EQ(Now(), 60.0);
  EXPECT_DOUBLE_EQ(Content(), 60.0);
  EXPECT_EQ(BreakId(), "insert");
  Do([&] { EXPECT_DOUBLE_EQ(player_->current_ad_break_time(), 10.0); });
  PlayTo(90);
  EXPECT_DOUBLE_EQ(Now(), 70.0);
  EXPECT_DOUBLE_EQ(Content(), 70.0);
  EXPECT_EQ(BreakId(), std::nullopt);
}

TEST_F(ServerGuidedPlayerTest, ReplacedContentDoesNotMoveTheCurrentTimeBack) {
  StartGuided();
  PlayTo(29);
  const double before = Now();
  PlayTo(35);
  EXPECT_EQ(BreakId(), "replace");
  EXPECT_GE(Now(), before);
  PlayTo(50);
  EXPECT_DOUBLE_EQ(Now(), 50.0);
}

TEST_F(ServerGuidedPlayerTest, DurationAndSeekableExcludeInsertedAdTime) {
  StartGuided();
  Do([&] {
    EXPECT_DOUBLE_EQ(player_->duration(), 100.0);
    const TimeRanges seekable = player_->seekable();
    ASSERT_EQ(seekable.length(), 1U);
    EXPECT_DOUBLE_EQ(seekable.start(0), 0.0);
    EXPECT_DOUBLE_EQ(seekable.end(0), 100.0);
  });
}

TEST_F(ServerGuidedPlayerTest, SettingBreaksFiresDurationChangeInContentTime) {
  Start();
  std::vector<ElementState> changes;
  Subscription subscription;
  Do([&] {
    subscription = player_->AddEventListener<DurationChangeEvent>(
        [&](const DurationChangeEvent& event) {
          changes.push_back(event.state);
        });
  });
  PlayTo(90);
  changes.clear();
  Do([&] { ASSERT_TRUE(player_->SetServerGuidedAdBreaks(Breaks())); });
  Dispatch();
  ASSERT_EQ(changes.size(), 1U);
  EXPECT_DOUBLE_EQ(changes.front().duration, 100.0);
  EXPECT_DOUBLE_EQ(changes.front().current_time, 70.0);
  Do([&] { ASSERT_TRUE(player_->SetServerGuidedAdBreaks(Breaks())); });
  Dispatch();
  EXPECT_EQ(changes.size(), 1U);
}

TEST_F(ServerGuidedPlayerTest, SeeksTakeContentTime) {
  StartGuided();
  Do([&] { EXPECT_TRUE(player_->set_current_time(70.0)); });
  EXPECT_EQ(SeekSeconds(), (std::vector<int64_t>{90}));
  EXPECT_DOUBLE_EQ(Now(), 70.0);
}

TEST_F(ServerGuidedPlayerTest, ForwardSeekPlaysTheCrossedBreakFirst) {
  StartGuided("last");
  PlayTo(10);
  Do([&] { EXPECT_TRUE(player_->set_current_time(70.0)); });
  EXPECT_DOUBLE_EQ(Now(), 60.0);
  FinishSeek();
  PlayTo(80);
  EXPECT_EQ(SeekSeconds(), (std::vector<int64_t>{60, 90}));
  FinishSeek();
  PlayTo(90);
  EXPECT_DOUBLE_EQ(Now(), 70.0);
}

TEST_F(ServerGuidedPlayerTest, InvalidBreaksAreRejected) {
  StartGuided();
  Do([&] {
    EXPECT_FALSE(
        player_->SetServerGuidedAdBreaks({{.id = "nan",
                                           .content_start = std::nan(""),
                                           .duration = 5.0,
                                           .resume_offset = std::nullopt}}));
    EXPECT_FALSE(player_->SetServerGuidedAdBreaks({{.id = "back",
                                                    .content_start = 5.0,
                                                    .duration = 5.0,
                                                    .resume_offset = -1.0}}));
    EXPECT_FALSE(
        player_->SetServerGuidedAdBreaks({{.id = "a",
                                           .content_start = 20.0,
                                           .duration = 10.0,
                                           .resume_offset = std::nullopt},
                                          {.id = "b",
                                           .content_start = 25.0,
                                           .duration = 5.0,
                                           .resume_offset = std::nullopt}}));
    EXPECT_EQ(player_->ad_breaks().size(), 2U);
  });
}

TEST_F(ServerGuidedPlayerTest, StitchedAndServerGuidedBreaksReplaceEachOther) {
  StartGuided();
  Do([&] {
    ASSERT_TRUE(player_->SetStitchedAdBreaks(
        {{.id = "stitched", .start = 10.0, .duration = 5.0}}));
    ASSERT_EQ(player_->ad_breaks().size(), 1U);
    EXPECT_EQ(player_->ad_breaks().front().id, "stitched");
    EXPECT_DOUBLE_EQ(player_->duration(), 120.0);
    ASSERT_TRUE(player_->SetServerGuidedAdBreaks(Breaks()));
    EXPECT_EQ(player_->ad_breaks().size(), 2U);
    EXPECT_DOUBLE_EQ(player_->duration(), 100.0);
    ASSERT_TRUE(player_->SetServerGuidedAdBreaks({}));
    EXPECT_TRUE(player_->ad_breaks().empty());
    EXPECT_DOUBLE_EQ(player_->duration(), 120.0);
  });
}

TEST_F(ServerGuidedPlayerTest, LoadingANewSourceClearsTheBreaks) {
  StartGuided();
  Do([&] {
    player_->Load();
    EXPECT_TRUE(player_->ad_breaks().empty());
  });
}

}
}
