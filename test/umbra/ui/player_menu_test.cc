#include "umbra/ui/player_menu.h"

#include <string>
#include <variant>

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
  EXPECT_TRUE(BuildPlayerMenu({}, "")->children.empty());
  TrackCatalogue single;
  single.audio = {{.id = "a", .label = "", .language = "", .selected = true}};
  single.quality = {{.id = "v", .label = "", .height = 0, .bitrate_bps = 0}};
  EXPECT_TRUE(BuildPlayerMenu(single, "")->children.empty());
  const auto menu = BuildPlayerMenu(Catalogue(), "");
  ASSERT_EQ(menu->children.size(), 2U);
  EXPECT_EQ(menu->children[0].label_key, "menu.audio");
  EXPECT_EQ(menu->children[0].kind, MenuItemKind::kSubmenu);
  EXPECT_EQ(menu->children[1].label_key, "menu.quality");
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
                              .track_id = ""}));
  EXPECT_EQ(ParsePlayerMenuChoice("audio:a:1"),
            (PlayerMenuChoice{.action = PlayerMenuAction::kSelectAudio,
                              .track_id = "a:1"}));
  EXPECT_EQ(ParsePlayerMenuChoice("quality:track:v2"),
            (PlayerMenuChoice{.action = PlayerMenuAction::kSelectQuality,
                              .track_id = "v2"}));
  EXPECT_EQ(ParsePlayerMenuChoice("audio:").action, PlayerMenuAction::kNone);
  EXPECT_EQ(ParsePlayerMenuChoice("quality:track:").action,
            PlayerMenuAction::kNone);
  EXPECT_EQ(ParsePlayerMenuChoice("captions:off").action,
            PlayerMenuAction::kNone);
  EXPECT_EQ(ParsePlayerMenuChoice("").action, PlayerMenuAction::kNone);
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
