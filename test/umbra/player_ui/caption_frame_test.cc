#include "umbra/player_ui/caption_frame.h"

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <ios>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "gtest/gtest.h"
#include "player_fixture.h"
#include "umbra/player/settings_access.h"
#include "umbra/player/text_track.h"
#include "umbra/player/text_track_routing.h"
#include "umbra/text/cea_decoder.h"

namespace umbra::player_ui {
namespace {

using player::TextTrack;
using player::TextTrackKind;
using player::TextTrackMode;

constexpr std::size_t kBudget = 1U << 20U;

bool Contains(const std::string& text, std::string_view part) {
  return text.find(part) != std::string::npos;
}

std::string ReadFile(const std::string& path) {
  const std::ifstream stream(path, std::ios::binary);
  std::ostringstream text;
  text << stream.rdbuf();
  return text.str();
}

class CaptionFrameTest : public player::test::PlayerFixture {
 protected:
  void SetUp() override {
    Create();
    ASSERT_NE(player_, nullptr);
    Do([this] {
      projector_ = std::make_unique<CaptionFrameProjector>(*player_);
    });
  }

  void TearDown() override {
    Do([this] { projector_.reset(); });
    PlayerFixture::TearDown();
  }

  std::shared_ptr<TextTrack> AddTrack(
      TextTrackKind kind = TextTrackKind::kCaptions,
      TextTrackMode mode = TextTrackMode::kShowing) {
    auto track = std::make_shared<TextTrack>(kind, "", "", kBudget);
    track->set_mode(mode);
    Do([&] { player_->text_tracks().Add(track); });
    return track;
  }

  std::shared_ptr<TextTrack> AddVtt(const std::string& body, double at) {
    auto track = AddTrack(TextTrackKind::kSubtitles);
    EXPECT_TRUE(player::internal::LoadTextTrackPayload(
        *track, "WEBVTT\n\n" + body, "utf-8", false));
    track->Update(at);
    return track;
  }

  CaptionFrameInfo Take() {
    CaptionFrameInfo info;
    Do([&] { info = projector_->Take(); });
    return info;
  }

  std::string Json() {
    std::string json;
    Do([&] { json = projector_->Json(); });
    return json;
  }

  void SetUser(std::string_view key, std::string_view value) {
    Do([&] {
      ASSERT_TRUE(player::internal::SettingsAccess::SetUserFromString(
                      player_->settings(), key, value)
                      .ok())
          << key;
    });
  }

  void CheckGolden(std::string_view name) {
    const std::string json = Json();
    const std::string path =
        std::string(LUX_CAPTION_GOLDEN_DIR) + "/" + std::string(name) + ".json";
    const std::string expected = ReadFile(path);
    if (expected.empty()) {
      std::ofstream(path, std::ios::binary) << json << '\n';
    }
    ASSERT_FALSE(expected.empty())
        << "recorded the missing golden " << path << "; review and commit it";
    EXPECT_EQ(expected, json + "\n") << path;
  }

  std::unique_ptr<CaptionFrameProjector> projector_;
};

TEST_F(CaptionFrameTest, AnEmptyFrameHasNoCuesAndNoTrackShowing) {
  const CaptionFrameInfo info = Take();
  EXPECT_EQ(info.version, 1U);
  EXPECT_TRUE(info.changed);
  EXPECT_EQ(info.showing, 0U);
  EXPECT_EQ(info.cue_count, 0U);
  const std::string json = Json();
  EXPECT_TRUE(json.starts_with(R"({"version":1,"showing":0,)")) << json;
  EXPECT_TRUE(Contains(json, R"("cues":[])"));
  EXPECT_TRUE(Contains(json, R"("bitmap_cues":[])"));
}

TEST_F(CaptionFrameTest, AnUnchangedDocumentKeepsItsVersion) {
  AddVtt("00:00.000 --> 00:05.000\nHello", 1.0);
  const CaptionFrameInfo first = Take();
  const CaptionFrameInfo second = Take();
  EXPECT_TRUE(first.changed);
  EXPECT_FALSE(second.changed);
  EXPECT_EQ(first.version, second.version);
  EXPECT_EQ(second.cue_count, 1U);
  EXPECT_EQ(second.showing, 1U);
}

TEST_F(CaptionFrameTest, TheVersionChangesWhenTheShowingCuesChange) {
  const auto track = AddVtt(
      "00:00.000 --> 00:02.000\nOne\n\n00:03.000 --> 00:05.000\nTwo", 1.0);
  const std::uint64_t first = Take().version;
  track->Update(2.5);
  const CaptionFrameInfo gap = Take();
  EXPECT_GT(gap.version, first);
  EXPECT_EQ(gap.cue_count, 0U);
  track->Update(4.0);
  const CaptionFrameInfo second = Take();
  EXPECT_GT(second.version, gap.version);
  EXPECT_TRUE(Contains(Json(), "Two"));
  EXPECT_FALSE(Contains(Json(), "One"));
}

TEST_F(CaptionFrameTest, TheVersionChangesWhenACueChangesContent) {
  const auto track = AddTrack();
  player::TextCue cue;
  cue.start_time = 0;
  cue.end_time = 10;
  player::StyledTextRun run;
  run.text = "before";
  cue.runs.push_back(run);
  ASSERT_TRUE(track->AddCue(cue));
  track->Update(1.0);
  const std::uint64_t first = Take().version;
  const std::vector<player::TextCue> cues = track->cues();
  ASSERT_EQ(cues.size(), 1U);
  track->RemoveCue(cues[0].id);
  cue.runs[0].text = "after";
  ASSERT_TRUE(track->AddCue(cue));
  track->Update(1.0);
  const CaptionFrameInfo second = Take();
  EXPECT_GT(second.version, first);
  EXPECT_TRUE(Contains(Json(), "after"));
}

TEST_F(CaptionFrameTest, OnlyShowingCaptionAndSubtitleTracksContribute) {
  AddVtt("00:00.000 --> 00:05.000\nShown", 1.0);
  const auto hidden =
      AddTrack(TextTrackKind::kCaptions, TextTrackMode::kHidden);
  const auto chapters =
      AddTrack(TextTrackKind::kChapters, TextTrackMode::kShowing);
  const auto disabled =
      AddTrack(TextTrackKind::kSubtitles, TextTrackMode::kDisabled);
  for (const auto& track : {hidden, chapters, disabled}) {
    player::TextCue cue;
    cue.start_time = 0;
    cue.end_time = 10;
    player::StyledTextRun run;
    run.text = "other";
    cue.runs.push_back(run);
    ASSERT_TRUE(track->AddCue(cue));
    track->Update(1.0);
  }
  const CaptionFrameInfo info = Take();
  EXPECT_EQ(info.showing, 1U);
  EXPECT_EQ(info.cue_count, 1U);
  EXPECT_TRUE(Contains(Json(), "Shown"));
  EXPECT_FALSE(Contains(Json(), "other"));
}

TEST_F(CaptionFrameTest, CuesOfTwoShowingTracksCarryTheirTrackPosition) {
  AddVtt("00:00.000 --> 00:05.000\nFirst", 1.0);
  AddVtt("00:00.000 --> 00:05.000\nSecond", 1.0);
  ASSERT_EQ(Take().cue_count, 2U);
  const std::string json = Json();
  EXPECT_TRUE(Contains(json, "\"track\":0,\"id\""));
  EXPECT_TRUE(Contains(json, "\"track\":1,\"id\""));
}

TEST_F(CaptionFrameTest, UserPreferencesOverrideOnlyTheirOwnField) {
  AddVtt("00:00.000 --> 00:05.000\nHello", 1.0);
  Take();
  const std::string before = Json();
  EXPECT_TRUE(Contains(before, R"("font_size_scale":null)"));
  EXPECT_TRUE(Contains(before, R"("background_color":null)"));
  SetUser("text.font_size_percent", "150");
  const CaptionFrameInfo info = Take();
  EXPECT_TRUE(info.changed);
  const std::string after = Json();
  EXPECT_TRUE(Contains(after, R"("font_size_scale":1.5)")) << after;
  EXPECT_TRUE(Contains(after, R"("background_color":null)"));
  EXPECT_TRUE(Contains(after, R"("text_color":null)"));
  SetUser("text.background_colour", "#102030");
  Take();
  EXPECT_TRUE(Contains(Json(), R"("background_color":"#102030")"));
  EXPECT_TRUE(Contains(Json(), R"("font_size_scale":1.5)"));
}

TEST_F(CaptionFrameTest, LayoutSettingsReachTheDocument) {
  Take();
  EXPECT_TRUE(Contains(Json(), R"("safe_area":{"inset_percent":0})"));
  EXPECT_TRUE(Contains(Json(), R"("avoid_controls":true)"));
  SetUser("text.layout.safe_area_percent", "90");
  SetUser("text.layout.avoid_controls", "false");
  EXPECT_TRUE(Take().changed);
  EXPECT_TRUE(Contains(Json(), R"("safe_area":{"inset_percent":5})"));
  EXPECT_TRUE(Contains(Json(), R"("avoid_controls":false)"));
}

TEST_F(CaptionFrameTest, ActiveBitmapCuesAreListedWithGeometryOnly) {
  const auto track = AddTrack();
  player::BitmapCue bitmap;
  bitmap.start_time = 0;
  bitmap.end_time = 4;
  bitmap.width = 3;
  bitmap.height = 2;
  bitmap.rgba.assign(static_cast<std::size_t>(3) * 2 * 4, 0xFF);
  ASSERT_TRUE(track->AddBitmapCue(bitmap));
  const CaptionFrameInfo info = Take();
  EXPECT_EQ(info.cue_count, 0U);
  EXPECT_TRUE(Contains(Json(), R"("width":3,"height":2)"));
  EXPECT_FALSE(Contains(Json(), "rgba"));
}

TEST_F(CaptionFrameTest, TextIsEscaped) {
  const auto track = AddTrack();
  player::TextCue cue;
  cue.start_time = 0;
  cue.end_time = 10;
  player::StyledTextRun run;
  run.text = "say \"hi\"\n\\ ";
  cue.runs.push_back(run);
  ASSERT_TRUE(track->AddCue(cue));
  track->Update(1.0);
  Take();
  const std::string json = Json();
  EXPECT_TRUE(Contains(json, R"(say \"hi\"\u000a\\ )")) << json;
}

TEST_F(CaptionFrameTest, GoldenWebVttDefaultPlacement) {
  AddVtt("00:00.000 --> 00:05.000\nHello", 1.0);
  Take();
  CheckGolden("webvtt_default");
}

TEST_F(CaptionFrameTest, GoldenWebVttLinePositionSizeAndAlignment) {
  AddVtt(
      "00:00.000 --> 00:05.000 line:10% position:20% size:60% align:start\n"
      "Top left",
      1.0);
  Take();
  CheckGolden("webvtt_percent_line");
}

TEST_F(CaptionFrameTest, GoldenWebVttSnappedLines) {
  AddVtt(
      "00:00.000 --> 00:05.000 line:2\nSecond line\n\n"
      "00:00.000 --> 00:05.000 line:-3\nThird from the bottom",
      1.0);
  Take();
  CheckGolden("webvtt_snapped_lines");
}

TEST_F(CaptionFrameTest, GoldenWebVttCentredAndEndAligned) {
  AddVtt(
      "00:00.000 --> 00:05.000 position:75% align:end line:50% size:40%\n"
      "Right\n\n"
      "00:00.000 --> 00:05.000 position:50% align:center line:80%\nMiddle",
      1.0);
  Take();
  CheckGolden("webvtt_alignments");
}

TEST_F(CaptionFrameTest, ExplicitWebVttMidpointKeepsItsInlineOffset) {
  AddVtt(
      "00:00.000 --> 00:05.000 position:50% align:right\n"
      "Midpoint",
      1.0);
  Take();
  const std::string json = Json();
  EXPECT_TRUE(Contains(
      json,
      R"("horizontal":{"from":"start","anchor":"end","unit":"percent","offset":50,"extent":50})"))
      << json;
}

TEST_F(CaptionFrameTest, ResolvesRightToLeftWebVttStartAtTheMidpoint) {
  AddVtt("00:00.000 --> 00:05.000 align:start\n123 <b>שלום</b>", 1.0);
  Take();
  const std::string json = Json();
  EXPECT_TRUE(Contains(json, R"("direction":"rtl","text_align":"right")"))
      << json;
  EXPECT_TRUE(Contains(
      json,
      R"("horizontal":{"from":"start","anchor":"end","unit":"percent","offset":50,"extent":50})"))
      << json;
}

TEST_F(CaptionFrameTest, GoldenWebVttVerticalText) {
  AddVtt("00:00.000 --> 00:05.000 vertical:rl line:1 position:30%\nTall", 1.0);
  Take();
  CheckGolden("webvtt_vertical");
}

TEST_F(CaptionFrameTest, GoldenWebVttStyledRuns) {
  AddVtt(
      "00:00.000 --> 00:05.000\n<v Bob><b>Bold</b> <i>italic</i> "
      "<u>under</u> <c.yellow>class</c></v>",
      1.0);
  Take();
  CheckGolden("webvtt_styled_runs");
}

struct CeaFeed {
  text::CeaDecoder decoder;
  player::internal::CaptionCueTimeline timeline;

  void Push(TextTrack& track, const std::vector<std::uint8_t>& pairs,
            double time) {
    std::vector<std::uint8_t> data;
    for (std::size_t index = 0; index + 1 < pairs.size(); index += 2) {
      data.insert(data.end(), {0xFC, pairs[index], pairs[index + 1]});
    }
    for (const auto& snapshot : decoder.Push(data, time)) {
      timeline.Apply(track, snapshot);
    }
  }
};

TEST_F(CaptionFrameTest, GoldenCea608PopOnKeepsItsRow) {
  const auto track = AddTrack();
  CeaFeed feed;
  feed.Push(*track,
            {0x14, 0x20, 0x14, 0x20, 0x48, 0x49, 0x14, 0x2F, 0x14, 0x2F}, 1.0);
  track->Update(1.5);
  Take();
  CheckGolden("cea608_pop_on");
}

TEST_F(CaptionFrameTest, GoldenCea608RollUpScrollsRowsWithoutReplacingThem) {
  const auto track = AddTrack();
  CeaFeed feed;
  feed.Push(
      *track,
      {0x14, 0x25, 0x14, 0x25, 0x48, 0x49, 0x14, 0x2D, 0x14, 0x2D, 0x59, 0x4F},
      1.0);
  track->Update(1.5);
  Take();
  const std::string first = Json();
  CheckGolden("cea608_roll_up_two_rows");
  feed.Push(*track, {0x14, 0x2D, 0x14, 0x2D, 0x4F, 0x4B}, 2.0);
  track->Update(2.5);
  const CaptionFrameInfo scrolled = Take();
  EXPECT_TRUE(scrolled.changed);
  EXPECT_NE(Json(), first);
  CheckGolden("cea608_roll_up_scrolled");
}

}
}
