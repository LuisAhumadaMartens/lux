#include <cstdint>
#include <memory>
#include <string>

#include "gtest/gtest.h"
#include "player_fixture.h"
#include "umbra/player/player.h"
#include "umbra/player/source_router.h"
#include "umbra/player/text_track.h"

namespace umbra::player {
namespace {

class PlayerTextSettingsTest : public test::PlayerFixture {
 protected:
  std::shared_ptr<TextTrack> AddTrack() {
    std::shared_ptr<TextTrack> track;
    Do([&] {
      track = player_->AddTextTrack(TextTrackKind::kSubtitles, "English", "en");
    });
    return track;
  }

  std::shared_ptr<TextTrack> Sideload() {
    std::shared_ptr<TextTrack> track;
    Do([&] {
      track = player_->AddTextTrackFromUrl("https://example.test/subtitle",
                                           "English", "en");
    });
    env_.RunUntilIdle();
    return track;
  }

  template <typename T>
  void Set(const char* key, T value) {
    Do([&] { ASSERT_FALSE(player_->settings().Set(key, value)); });
    env_.RunUntilIdle();
  }
};

TEST_F(PlayerTextSettingsTest, CueBudgetFollowsTheSettingLive) {
  Create();
  const auto before = AddTrack();
  EXPECT_EQ(before->MemoryBudgetBytes(), 1024U * 1024U);
  SetSrc("https://example.test/a.m3u8");
  ASSERT_FALSE(resolved_text_options_.empty());
  const internal::TextTrackRoutingOptions routed =
      resolved_text_options_.back();
  EXPECT_EQ(routed.CueMemoryBudgetBytes(), 1024U * 1024U);

  Set("text.cue_memory_budget_kb", std::int64_t{64});
  EXPECT_EQ(before->MemoryBudgetBytes(), 64U * 1024U);
  EXPECT_EQ(routed.CueMemoryBudgetBytes(), 64U * 1024U);
  EXPECT_EQ(AddTrack()->MemoryBudgetBytes(), 64U * 1024U);
  EXPECT_EQ(Sideload()->MemoryBudgetBytes(), 64U * 1024U);
}

TEST_F(PlayerTextSettingsTest, CueBudgetOptionAppliesUntilTheKeyIsSet) {
  options_.text_cue_memory_budget_kb = 128;
  Create();
  const auto track = AddTrack();
  EXPECT_EQ(track->MemoryBudgetBytes(), 128U * 1024U);
  Set("text.cue_memory_budget_kb", std::int64_t{256});
  EXPECT_EQ(track->MemoryBudgetBytes(), 256U * 1024U);
  EXPECT_EQ(AddTrack()->MemoryBudgetBytes(), 256U * 1024U);
}

TEST_F(PlayerTextSettingsTest, WebVttCueLimitAppliesToSideloadsAndSources) {
  text_track_payload_ = "WEBVTT\n\n00:00:01.000 --> 00:00:02.000\n" +
                        std::string(2000, 'a') +
                        "\n\n00:00:03.000 --> 00:00:04.000\nshort\n";
  Create();
  EXPECT_EQ(Sideload()->cues().size(), 2U);
  SetSrc("https://example.test/a.m3u8");
  ASSERT_FALSE(resolved_text_options_.empty());
  const internal::TextTrackRoutingOptions routed =
      resolved_text_options_.back();
  EXPECT_EQ(routed.parse.WebVttMaxCueTextBytes(), 65536U);

  Set("text.webvtt.max_cue_text_bytes", std::int64_t{1024});
  EXPECT_EQ(routed.parse.WebVttMaxCueTextBytes(), 1024U);
  const auto limited = Sideload();
  ASSERT_EQ(limited->cues().size(), 1U);
  EXPECT_EQ(limited->cues().front().runs.front().text, "short");
}

TEST_F(PlayerTextSettingsTest, TtmlDocumentLimitAppliesFromTheNextLoad) {
  text_track_payload_ =
      "<tt xmlns='http://www.w3.org/ns/ttml'><!--" + std::string(70000, 'a') +
      "--><body><div><p begin='1s' end='2s'>caption</p></div></body></tt>";
  Create();
  EXPECT_EQ(Sideload()->cues().size(), 1U);
  SetSrc("https://example.test/a.m3u8");
  ASSERT_FALSE(resolved_text_options_.empty());
  EXPECT_EQ(resolved_text_options_.back().parse.ttml_max_document_bytes,
            4194304U);

  Set("text.ttml.max_document_bytes", std::int64_t{65536});
  Sideload();
  Do([this] { EXPECT_EQ(player_->text_tracks().length(), 1U); });
  SetSrc("https://example.test/b.m3u8");
  EXPECT_EQ(resolved_text_options_.back().parse.ttml_max_document_bytes,
            65536U);
}

}
}
