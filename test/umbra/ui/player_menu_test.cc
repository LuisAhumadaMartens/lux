#include "umbra/ui/player_menu.h"

#include <array>
#include <cstddef>
#include <string>

#include "gtest/gtest.h"
#include "umbra/ui/types.h"
#include "umbra/ui/ui_player.h"

namespace umbra::ui {
namespace {

TrackCatalogue Catalogue() {
  TrackCatalogue tracks;
  tracks.audio = {
      {.id = "a1", .label = "English", .language = "en", .selected = true},
      {.id = "a2", .label = "", .language = "es", .selected = false},
      {.id = "a3", .label = "", .language = "", .selected = false}};
  tracks.quality = {
      {.id = "v1", .label = "", .height = 720, .bitrate_bps = 2'500'000},
      {.id = "v2", .label = "", .height = 720, .bitrate_bps = 4'000'000},
      {.id = "v3", .label = "", .height = 0, .bitrate_bps = 640'000},
      {.id = "v4", .label = "Source", .height = 0, .bitrate_bps = 0},
      {.id = "v5", .label = "", .height = 0, .bitrate_bps = 0}};
  return tracks;
}

std::string Text(const MenuNode& node) {
  return std::get<std::string>(node.label_args.at(0).value);
}

TEST(PlayerMenuTest, ListsASubmenuOnlyWhenThereIsAChoice) {
  const auto empty = BuildPlayerMenu({}, "");
  ASSERT_EQ(empty->children.size(), 1U);
  EXPECT_EQ(empty->children[0].id, "speed");
  TrackCatalogue single;
  single.audio = {{.id = "a", .label = "", .language = "", .selected = true}};
  single.quality = {{.id = "v", .label = "", .height = 0, .bitrate_bps = 0}};
  const auto one = BuildPlayerMenu(single, "");
  ASSERT_EQ(one->children.size(), 1U);
  EXPECT_EQ(one->children[0].id, "speed");
  const auto menu = BuildPlayerMenu(Catalogue(), "");
  ASSERT_EQ(menu->children.size(), 3U);
  EXPECT_EQ(menu->children[0].label_key, "menu.audio");
  EXPECT_EQ(menu->children[0].kind, MenuItemKind::kSubmenu);
  EXPECT_EQ(menu->children[1].label_key, "menu.quality");
  EXPECT_EQ(menu->children[2].label_key, "menu.speed");
}

TEST(PlayerMenuTest, LabelsAudioByLabelThenLanguageThenIdentifier) {
  const auto menu = BuildPlayerMenu(Catalogue(), "");
  const MenuNode& audio = menu->children[0];
  ASSERT_EQ(audio.children.size(), 3U);
  EXPECT_EQ(audio.children[0].id, "audio:a1");
  EXPECT_EQ(audio.children[0].label_key, "menu.literal");
  EXPECT_EQ(Text(audio.children[0]), "English");
  EXPECT_TRUE(audio.children[0].selected);
  EXPECT_EQ(Text(audio.children[1]), "es");
  EXPECT_FALSE(audio.children[1].selected);
  EXPECT_EQ(Text(audio.children[2]), "a3");
}

TEST(PlayerMenuTest, LabelsQualityAndTellsEqualHeightsApartByBitrate) {
  const auto menu = BuildPlayerMenu(Catalogue(), "");
  const MenuNode& quality = menu->children[1];
  ASSERT_EQ(quality.children.size(), 6U);
  EXPECT_EQ(quality.children[0].id, "quality:auto");
  EXPECT_EQ(quality.children[0].label_key, "menu.quality.auto");
  EXPECT_TRUE(quality.children[0].selected);
  EXPECT_EQ(quality.children[1].id, "quality:track:v1");
  EXPECT_EQ(Text(quality.children[1]), "720p (2.5 Mbps)");
  EXPECT_EQ(Text(quality.children[2]), "720p (4.0 Mbps)");
  EXPECT_EQ(Text(quality.children[3]), "640 kbps");
  EXPECT_EQ(Text(quality.children[4]), "Source");
  EXPECT_EQ(Text(quality.children[5]), "v5");
}

TEST(PlayerMenuTest, AManualQualityReplacesAutomaticOnlyWhileItExists) {
  const auto manual = BuildPlayerMenu(Catalogue(), "v2");
  EXPECT_FALSE(manual->children[1].children[0].selected);
  EXPECT_TRUE(manual->children[1].children[2].selected);
  const auto stale = BuildPlayerMenu(Catalogue(), "gone");
  EXPECT_TRUE(stale->children[1].children[0].selected);
}

TEST(PlayerMenuTest, ParsesItsOwnItemIdentifiers) {
  EXPECT_EQ(ParsePlayerMenuChoice("quality:auto"),
            (PlayerMenuChoice{.action = PlayerMenuAction::kAutomaticQuality,
                              .track_id = "",
                              .rate = 0}));
  EXPECT_EQ(ParsePlayerMenuChoice("audio:a:1"),
            (PlayerMenuChoice{.action = PlayerMenuAction::kSelectAudio,
                              .track_id = "a:1",
                              .rate = 0}));
  EXPECT_EQ(ParsePlayerMenuChoice("quality:track:v2"),
            (PlayerMenuChoice{.action = PlayerMenuAction::kSelectQuality,
                              .track_id = "v2",
                              .rate = 0}));
  EXPECT_EQ(
      ParsePlayerMenuChoice("captions:off"),
      (PlayerMenuChoice{
          .action = PlayerMenuAction::kHideText, .track_id = "", .rate = 0}));
  EXPECT_EQ(ParsePlayerMenuChoice("captions:track:t:1"),
            (PlayerMenuChoice{.action = PlayerMenuAction::kSelectText,
                              .track_id = "t:1",
                              .rate = 0}));
  EXPECT_EQ(
      ParsePlayerMenuChoice("speed:1.25"),
      (PlayerMenuChoice{
          .action = PlayerMenuAction::kSetRate, .track_id = "", .rate = 1.25}));
  EXPECT_EQ(ParsePlayerMenuChoice("audio:").action, PlayerMenuAction::kNone);
  EXPECT_EQ(ParsePlayerMenuChoice("quality:track:").action,
            PlayerMenuAction::kNone);
  EXPECT_EQ(ParsePlayerMenuChoice("captions:track:").action,
            PlayerMenuAction::kNone);
  EXPECT_EQ(ParsePlayerMenuChoice("speed:3").action, PlayerMenuAction::kNone);
  EXPECT_EQ(ParsePlayerMenuChoice("speed:").action, PlayerMenuAction::kNone);
  EXPECT_EQ(ParsePlayerMenuChoice("").action, PlayerMenuAction::kNone);
}

TrackCatalogue WithText() {
  TrackCatalogue tracks;
  tracks.text = {{.id = "t1",
                  .label = "English",
                  .language = "en",
                  .kind = TextOptionKind::kSubtitles,
                  .showing = false},
                 {.id = "t2",
                  .label = "",
                  .language = "es",
                  .kind = TextOptionKind::kCaptions,
                  .showing = false},
                 {.id = "t3",
                  .label = "",
                  .language = "",
                  .kind = TextOptionKind::kSubtitles,
                  .showing = false}};
  return tracks;
}

TEST(PlayerMenuTest, ListsCaptionsOnlyWhenATextTrackExists) {
  const auto without = BuildPlayerMenu({}, "");
  for (const MenuNode& node : without->children) {
    EXPECT_NE(node.id, "captions");
  }
  const auto menu = BuildPlayerMenu(WithText(), "");
  ASSERT_EQ(menu->children.size(), 2U);
  EXPECT_EQ(menu->children[0].id, "captions");
  EXPECT_EQ(menu->children[0].label_key, "menu.captions");
  EXPECT_EQ(menu->children[0].kind, MenuItemKind::kSubmenu);
  EXPECT_EQ(menu->children[1].id, "speed");
}

TEST(PlayerMenuTest, CaptionsOfferOffAndOneItemPerTrack) {
  const auto menu = BuildPlayerMenu(WithText(), "");
  const MenuNode& captions = menu->children[0];
  ASSERT_EQ(captions.children.size(), 4U);
  EXPECT_EQ(captions.children[0].id, "captions:off");
  EXPECT_EQ(captions.children[0].label_key, "menu.captions.off");
  EXPECT_TRUE(captions.children[0].selected);
  EXPECT_EQ(captions.children[1].id, "captions:track:t1");
  EXPECT_EQ(captions.children[1].label_key, "menu.literal");
  EXPECT_EQ(Text(captions.children[1]), "English");
  EXPECT_EQ(Text(captions.children[2]), "es");
  EXPECT_EQ(Text(captions.children[3]), "t3");
  for (std::size_t index = 1; index < captions.children.size(); ++index) {
    EXPECT_FALSE(captions.children[index].selected);
  }
}

TEST(PlayerMenuTest, ACaptionTrackShowingReplacesOff) {
  TrackCatalogue tracks = WithText();
  tracks.text[1].showing = true;
  const auto menu = BuildPlayerMenu(tracks, "");
  const MenuNode& captions = menu->children[0];
  EXPECT_FALSE(captions.children[0].selected);
  EXPECT_FALSE(captions.children[1].selected);
  EXPECT_TRUE(captions.children[2].selected);
  EXPECT_FALSE(captions.children[3].selected);
}

TEST(PlayerMenuTest, SpeedListsSixRatesAndSelectsTheCurrentOne) {
  const auto normal = BuildPlayerMenu({}, "");
  const MenuNode& speed = normal->children.back();
  EXPECT_EQ(speed.id, "speed");
  EXPECT_EQ(speed.label_key, "menu.speed");
  ASSERT_EQ(speed.children.size(), 6U);
  const std::array<std::string, 6> ids{"speed:0.5",  "speed:0.75", "speed:1",
                                       "speed:1.25", "speed:1.5",  "speed:2"};
  for (std::size_t index = 0; index < ids.size(); ++index) {
    EXPECT_EQ(speed.children[index].id, ids.at(index));
    EXPECT_EQ(speed.children[index].selected, index == 2U);
  }
  EXPECT_EQ(speed.children[2].label_key, "menu.speed.normal");
  EXPECT_TRUE(speed.children[2].label_args.empty());
  EXPECT_EQ(speed.children[0].label_key, "menu.literal");
  EXPECT_EQ(Text(speed.children[0]), "0.5\u00d7");
  EXPECT_EQ(Text(speed.children[5]), "2\u00d7");
  TrackCatalogue fast;
  fast.rate = 1.5;
  const auto menu = BuildPlayerMenu(fast, "");
  const MenuNode& chosen = menu->children.back();
  for (std::size_t index = 0; index < chosen.children.size(); ++index) {
    EXPECT_EQ(chosen.children[index].selected, index == 4U);
  }
}

TEST(PlayerMenuTest, ARateOutsideTheListSelectsNoSpeed) {
  TrackCatalogue odd;
  odd.rate = 1.1;
  const auto menu = BuildPlayerMenu(odd, "");
  for (const MenuNode& item : menu->children.back().children) {
    EXPECT_FALSE(item.selected);
  }
}

TEST(PlayerMenuTest, QualityLabelPrefersHeightThenBitrateThenLabel) {
  EXPECT_EQ(
      QualityLabel({.id = "x", .label = "L", .height = 1080, .bitrate_bps = 1}),
      "1080p");
  EXPECT_EQ(
      QualityLabel(
          {.id = "x", .label = "L", .height = 0, .bitrate_bps = 12'340'000}),
      "12.3 Mbps");
  EXPECT_EQ(
      QualityLabel({.id = "x", .label = "L", .height = 0, .bitrate_bps = 0}),
      "L");
}

}
}
