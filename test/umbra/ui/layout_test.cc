#include "umbra/theme/layout.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <ios>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "gtest/gtest.h"
#include "harness.h"
#include "umbra/base/json.h"
#include "umbra/theme/contract.h"
#include "umbra/theme/folder.h"
#include "umbra/theme/theme_files.h"
#include "umbra/ui/input.h"
#include "umbra/ui/types.h"
#include "umbra/ui/view_model.h"
#include "umbra/ui/view_model_json.h"

namespace umbra::ui {
namespace {

std::string ReadFile(const std::string& path) {
  const std::ifstream input(path, std::ios::binary);
  std::stringstream buffer;
  buffer << input.rdbuf();
  return buffer.str();
}

theme::LayoutSet LayoutsOf(const std::string& text) {
  absl::StatusOr<base::JsonValue> manifest = base::ParseJson(
      text, base::JsonLimits{.max_nesting = 64, .max_entries = 100000});
  EXPECT_TRUE(manifest.ok());
  const auto* root = std::get_if<base::JsonValue::Object>(&manifest->value);
  EXPECT_NE(root, nullptr);
  return theme::ReadLayouts(*root, theme::EmbeddedContract());
}

theme::LayoutSet Fixture(const std::string& name) {
  return LayoutsOf(
      ReadFile(absl::StrCat(LUX_THEME_FIXTURES, "/", name, ".theme.json")));
}

std::shared_ptr<const MenuNode> SampleMenu() {
  MenuNode root;
  root.children.push_back(MenuNode{.id = "captions",
                                   .label_key = "menu.captions",
                                   .kind = MenuItemKind::kToggle,
                                   .selected = false,
                                   .children = {},
                                   .label_args = {}});
  return std::make_shared<const MenuNode>(std::move(root));
}

struct Case {
  std::string name;
  std::string theme;
  std::string layout_class;
  std::string layout;
  Layout layout_enum;
};

const std::vector<Case>& Cases() {
  static const std::vector<Case> kCases{
      {"harbour_edge", "harbour", "desktop", "edge", Layout::kDesktop},
      {"harbour_hybrid", "harbour", "mobile", "hybrid", Layout::kMobile},
      {"harbour_edge_tv", "harbour", "tv", "edge", Layout::kTv},
      {"slate_two_row", "slate", "desktop", "two_row", Layout::kDesktop},
      {"slate_two_row_tv", "slate", "tv", "two_row_tv", Layout::kTv},
      {"thread_inline", "thread", "desktop", "inline", Layout::kDesktop}};
  return kCases;
}

std::shared_ptr<const theme::ThemeLayout> Select(
    const std::string& theme_name, const std::string& layout_class,
    const std::string& layout) {
  theme::LayoutSelector selector(Fixture(theme_name));
  std::vector<theme::Diagnostic> diagnostics;
  EXPECT_TRUE(selector.Select(layout_class, layout, diagnostics));
  return selector.Current();
}

UiConfig ConfigFor(const Case& item) {
  UiConfig config;
  config.layout = item.layout_enum;
  config.theme_layout = Select(item.theme, item.layout_class, item.layout);
  return config;
}

void Populate(Harness& harness) {
  harness.Send(RegisterControl{.name = "cast",
                               .label_key = "app.cast",
                               .icon_token = "app.icon_cast",
                               .slot = Slot::kTrailing});
  harness.Prepare(true);
  harness.Send(BufferedChanged{
      .ranges = {TimeRange{.start_us = 0, .end_us = 30'000'000}}});
}

const LayoutItemView* FindItem(const LayoutSection& layout,
                               std::string_view slot) {
  for (const LayoutRegionView& region : layout.regions) {
    for (const LayoutRowView& row : region.rows) {
      for (const LayoutItemView& item : row.items) {
        if (item.slot == slot) {
          return &item;
        }
      }
    }
  }
  return nullptr;
}

std::vector<std::string> Names(const ViewModel& view_model,
                               const std::vector<ControlId>& ids) {
  std::vector<std::string> names;
  for (const ControlId id : ids) {
    const ControlView* control = FindControl(view_model.controls.controls, id);
    names.push_back(control == nullptr ? "?" : control->name);
  }
  return names;
}

std::optional<ControlId> Edge(const ViewModel& view_model, ControlId from,
                              Direction direction) {
  for (const FocusEdges& edges : view_model.focus.edges) {
    if (edges.id != from) {
      continue;
    }
    switch (direction) {
      case Direction::kUp:
        return edges.up;
      case Direction::kDown:
        return edges.down;
      case Direction::kLeft:
        return edges.left;
      case Direction::kRight:
        return edges.right;
    }
  }
  return std::nullopt;
}

std::vector<ControlId> FocusableInOrder(const ViewModel& view_model) {
  std::vector<ControlId> ids;
  for (const ControlView& control : view_model.controls.controls) {
    if (control.focusable) {
      ids.push_back(control.id);
    }
  }
  return ids;
}

std::vector<ControlId> Traverse(const ViewModel& view_model) {
  std::vector<ControlId> visited;
  std::optional<ControlId> row_start = FocusableInOrder(view_model).front();
  while (const auto above = Edge(view_model, *row_start, Direction::kUp)) {
    row_start = above;
  }
  std::set<ControlId> rows_seen;
  while (row_start && rows_seen.insert(*row_start).second) {
    std::vector<ControlId> row{*row_start};
    for (auto next = Edge(view_model, *row_start, Direction::kRight); next;
         next = Edge(view_model, *next, Direction::kRight)) {
      row.push_back(*next);
    }
    visited.insert(visited.end(), row.begin(), row.end());
    std::optional<ControlId> below;
    for (const ControlId id : row) {
      below = Edge(view_model, id, Direction::kDown);
      if (below) {
        break;
      }
    }
    row_start = below;
    while (row_start) {
      const auto left = Edge(view_model, *row_start, Direction::kLeft);
      if (!left) {
        break;
      }
      row_start = left;
    }
  }
  return visited;
}

std::optional<ControlId> Press(Harness& harness, ControlId from,
                               Direction direction) {
  harness.Send(FocusControl{.id = from});
  harness.Send(Navigate{.direction = direction});
  return harness.Snapshot()->focus.target;
}

using Moves = std::map<ControlId, std::set<ControlId>>;

Moves PressEveryDirection(Harness& harness,
                          const std::vector<ControlId>& controls) {
  Moves moves;
  for (const ControlId from : controls) {
    for (const Direction direction : {Direction::kUp, Direction::kDown,
                                      Direction::kLeft, Direction::kRight}) {
      if (const auto to = Press(harness, from, direction)) {
        moves[from].insert(*to);
      }
    }
  }
  return moves;
}

std::set<ControlId> Reachable(const Moves& moves, ControlId start) {
  std::set<ControlId> seen{start};
  std::vector<ControlId> pending{start};
  while (!pending.empty()) {
    const auto found = moves.find(pending.back());
    pending.pop_back();
    if (found == moves.end()) {
      continue;
    }
    for (const ControlId to : found->second) {
      if (seen.insert(to).second) {
        pending.push_back(to);
      }
    }
  }
  return seen;
}

void ExpectDpadConnectsEveryControl(Harness& harness,
                                    std::string_view context) {
  const std::vector<ControlId> focusable =
      FocusableInOrder(*harness.Snapshot());
  const std::set<ControlId> expected(focusable.begin(), focusable.end());
  const Moves moves = PressEveryDirection(harness, focusable);
  for (const ControlId start : focusable) {
    const std::set<ControlId> reached = Reachable(moves, start);
    EXPECT_EQ(Names(*harness.Snapshot(), {reached.begin(), reached.end()}),
              Names(*harness.Snapshot(), {expected.begin(), expected.end()}))
        << "from " << Names(*harness.Snapshot(), {start}).front() << " in "
        << context;
  }
}

class LayoutCaseTest : public testing::TestWithParam<std::size_t> {};

TEST_P(LayoutCaseTest, DpadTraversalVisitsEveryFocusableItemOnceInLayoutOrder) {
  const Case& item = Cases()[GetParam()];
  Harness harness(ConfigFor(item));
  Populate(harness);
  const auto snapshot = harness.Snapshot();
  ASSERT_TRUE(snapshot->layout.active);
  std::vector<ControlId> expected = FocusableInOrder(*snapshot);
  ASSERT_GE(expected.size(), 6U);
  if (item.name == "thread_inline") {
    const auto seek = std::ranges::find(expected, ControlId::kSeekBar);
    ASSERT_NE(seek, expected.end());
    std::rotate(expected.begin(), seek, std::next(seek));
  }
  EXPECT_EQ(Traverse(*snapshot), expected) << item.name;
}

TEST_P(LayoutCaseTest, DpadInputsConnectEveryControlWhateverIsHidden) {
  const Case& item = Cases()[GetParam()];
  const std::vector<std::string> optional{"play_pause", "mute", "live",
                                          "fullscreen", "seek_bar"};
  for (std::size_t mask = 0; mask < (std::size_t{1} << optional.size());
       ++mask) {
    UiConfig config = ConfigFor(item);
    for (std::size_t bit = 0; bit < optional.size(); ++bit) {
      if ((mask >> bit & 1U) != 0) {
        config.hidden_controls.push_back(optional[bit]);
      }
    }
    Harness harness(config);
    Populate(harness);
    ExpectDpadConnectsEveryControl(
        harness, absl::StrCat(item.name, " with hidden mask ", mask));
  }
}

TEST_P(LayoutCaseTest, EveryPlaceableControlAppearsExactlyOnce) {
  const Case& item = Cases()[GetParam()];
  Harness harness(ConfigFor(item));
  Populate(harness);
  const auto snapshot = harness.Snapshot();
  std::multiset<ControlId> placed;
  for (const LayoutRegionView& region : snapshot->layout.regions) {
    for (const LayoutRowView& row : region.rows) {
      for (const LayoutItemView& entry : row.items) {
        placed.insert(entry.controls.begin(), entry.controls.end());
      }
    }
  }
  placed.insert(snapshot->layout.ad_band.begin(),
                snapshot->layout.ad_band.end());
  for (const ControlView& control : snapshot->controls.controls) {
    EXPECT_EQ(placed.count(control.id), 1U)
        << control.name << " in " << item.name;
  }
}

TEST_P(LayoutCaseTest, TheViewModelAndFocusMatchTheRecordedGolden) {
  const Case& item = Cases()[GetParam()];
  Harness harness(ConfigFor(item));
  Populate(harness);
  const auto snapshot = harness.Snapshot();
  JsonWriter out(JsonStyle::kIndented);
  out.Begin('{');
  out.Key("layout");
  WriteLayoutSection(out, *snapshot);
  out.Key("focus");
  WriteSection(out, *snapshot, Section::kFocus);
  out.End('}');
  const std::string actual = out.Take();
  const std::string path =
      absl::StrCat(LUX_UI_GOLDEN_DIR, "/layout/", item.name, ".json");
  const std::string expected = ReadFile(path);
  if (expected.empty()) {
    std::ofstream(path, std::ios::binary) << actual;
  }
  ASSERT_FALSE(expected.empty())
      << "recorded the missing golden " << path << "; review and commit it";
  EXPECT_EQ(actual, expected) << "golden " << path;
}

INSTANTIATE_TEST_SUITE_P(Examples, LayoutCaseTest,
                         testing::Range<std::size_t>(0, Cases().size()),
                         [](const testing::TestParamInfo<std::size_t>& info) {
                           return Cases()[info.param].name;
                         });

TEST(ThemeLayoutView, ACustomAndAnUnlistedControlLandInTheRestSlot) {
  Harness harness(ConfigFor(Cases()[1]));
  Populate(harness);
  const auto snapshot = harness.Snapshot();
  const LayoutItemView* rest = FindItem(snapshot->layout, "top_trailing");
  ASSERT_NE(rest, nullptr);
  EXPECT_EQ(Names(*snapshot, rest->controls),
            (std::vector<std::string>{"settings", "volume", "cast"}));
  const LayoutItemView* centre = FindItem(snapshot->layout, "centre");
  ASSERT_NE(centre, nullptr);
  EXPECT_EQ(Names(*snapshot, centre->controls),
            std::vector<std::string>{"play_pause"});
}

TEST(ThemeLayoutView, TheProgressItemHoldsTheSeekBar) {
  Harness harness(ConfigFor(Cases()[0]));
  Populate(harness);
  const auto snapshot = harness.Snapshot();
  bool found = false;
  for (const LayoutRegionView& region : snapshot->layout.regions) {
    for (const LayoutRowView& row : region.rows) {
      for (const LayoutItemView& item : row.items) {
        if (item.kind == theme::LayoutItemKind::kProgress) {
          found = true;
          EXPECT_EQ(item.controls, std::vector<ControlId>{ControlId::kSeekBar});
          EXPECT_EQ(region.name, "edge");
        }
      }
    }
  }
  EXPECT_TRUE(found);
}

TEST(ThemeLayoutView,
     ControlsFollowTheOrderOfTheLayoutRatherThanTheLegacySlots) {
  Harness harness(ConfigFor(Cases()[0]));
  Populate(harness);
  const auto snapshot = harness.Snapshot();
  std::vector<std::string> names;
  for (const ControlView& control : snapshot->controls.controls) {
    names.push_back(control.name);
  }
  EXPECT_EQ(names,
            (std::vector<std::string>{"play_pause", "mute", "volume", "live",
                                      "settings", "pip", "fullscreen", "cast",
                                      "seek_bar", "ad_learn_more", "skip_ad"}));
}

TEST(ThemeLayoutView, HiddenControlsAreLeftOutOfTheLayout) {
  UiConfig config = ConfigFor(Cases()[0]);
  config.hidden_controls = {"mute"};
  Harness harness(config);
  Populate(harness);
  const auto snapshot = harness.Snapshot();
  const LayoutItemView* leading = FindItem(snapshot->layout, "leading");
  ASSERT_NE(leading, nullptr);
  EXPECT_EQ(Names(*snapshot, leading->controls),
            (std::vector<std::string>{"play_pause", "volume", "live"}));
}

TEST(ThemeLayoutView, AControlListedInTwoSlotsIsPlacedOnce) {
  auto layout = std::make_shared<theme::ThemeLayout>(
      *Select("harbour", "desktop", "edge"));
  layout->slots[1].controls.insert(layout->slots[1].controls.begin(), "mute");
  UiConfig config;
  config.theme_layout = layout;
  Harness harness(config);
  Populate(harness);
  const auto snapshot = harness.Snapshot();
  const LayoutItemView* leading = FindItem(snapshot->layout, "leading");
  const LayoutItemView* trailing = FindItem(snapshot->layout, "trailing");
  ASSERT_NE(leading, nullptr);
  ASSERT_NE(trailing, nullptr);
  EXPECT_NE(std::ranges::find(leading->controls, ControlId::kMute),
            leading->controls.end());
  EXPECT_EQ(std::ranges::find(trailing->controls, ControlId::kMute),
            trailing->controls.end());
}

TEST(ThemeLayoutView, TheAdBandIsFixedAndFollowsTheLayoutRows) {
  Harness harness(ConfigFor(Cases()[0]));
  Populate(harness);
  const auto snapshot = harness.Snapshot();
  EXPECT_EQ(Names(*snapshot, snapshot->layout.ad_band),
            (std::vector<std::string>{"ad_learn_more", "skip_ad"}));
  for (const LayoutRegionView& region : snapshot->layout.regions) {
    for (const LayoutRowView& row : region.rows) {
      for (const LayoutItemView& item : row.items) {
        for (const ControlId id : item.controls) {
          EXPECT_NE(id, ControlId::kSkipAd);
          EXPECT_NE(id, ControlId::kAdLearnMore);
        }
      }
    }
  }
}

TEST(ThemeLayoutView, WithoutAThemeLayoutTheViewModelKeepsTheLegacyGraph) {
  Harness harness;
  Populate(harness);
  const auto snapshot = harness.Snapshot();
  EXPECT_FALSE(snapshot->layout.active);
  EXPECT_TRUE(snapshot->layout.regions.empty());
  EXPECT_EQ(Edge(*snapshot, ControlId::kSeekBar, Direction::kDown),
            ControlId::kPlayPause);
}

TEST(ThemeLayoutView, TheFocusGraphMovesVerticallyBetweenRows) {
  Harness harness(ConfigFor(Cases()[3]));
  Populate(harness);
  const auto snapshot = harness.Snapshot();
  EXPECT_EQ(Edge(*snapshot, ControlId::kSeekBar, Direction::kUp), std::nullopt);
  const std::optional<ControlId> below =
      Edge(*snapshot, ControlId::kSeekBar, Direction::kDown);
  ASSERT_TRUE(below.has_value());
  EXPECT_EQ(Edge(*snapshot, *below, Direction::kUp), ControlId::kSeekBar);
}

TEST(ThemeLayoutView, VolumeHasNoVerticalEdgesBecauseUpAndDownAdjustIt) {
  Harness harness(ConfigFor(Cases()[0]));
  Populate(harness);
  const auto snapshot = harness.Snapshot();
  EXPECT_EQ(Edge(*snapshot, ControlId::kVolume, Direction::kUp), std::nullopt);
  EXPECT_EQ(Edge(*snapshot, ControlId::kVolume, Direction::kDown),
            std::nullopt);
  const std::optional<ControlId> landing =
      Edge(*snapshot, ControlId::kSeekBar, Direction::kUp);
  ASSERT_TRUE(landing.has_value());
  EXPECT_NE(landing, ControlId::kVolume);
}

TEST(ThemeLayoutView, AnInlineSeekBarDoesNotBlockTheControlsAfterIt) {
  Harness harness(ConfigFor(Cases()[5]));
  Populate(harness);
  EXPECT_EQ(Press(harness, ControlId::kVolume, Direction::kRight),
            ControlId::kFullscreen);
  EXPECT_EQ(Press(harness, ControlId::kFullscreen, Direction::kLeft),
            ControlId::kVolume);
  EXPECT_EQ(Press(harness, ControlId::kPlayPause, Direction::kUp),
            ControlId::kSeekBar);
  EXPECT_EQ(Press(harness, ControlId::kSeekBar, Direction::kDown),
            ControlId::kPlayPause);
  EXPECT_EQ(Press(harness, ControlId::kSeekBar, Direction::kRight),
            ControlId::kSeekBar);
}

TEST(ThemeLayoutView, AVolumeAloneInTheFirstRowJoinsTheRowBelow) {
  Harness harness(ConfigFor(Cases()[1]));
  harness.Prepare(true);
  const auto snapshot = harness.Snapshot();
  const std::vector<ControlId> focusable = FocusableInOrder(*snapshot);
  ASSERT_EQ(focusable.front(), ControlId::kVolume);
  EXPECT_EQ(Press(harness, ControlId::kVolume, Direction::kRight),
            ControlId::kPlayPause);
  EXPECT_EQ(Press(harness, ControlId::kPlayPause, Direction::kLeft),
            ControlId::kVolume);
}

TEST(ThemeLayoutView, AVolumeAloneInALaterRowJoinsTheRowAbove) {
  auto layout = std::make_shared<theme::ThemeLayout>(
      *Select("slate", "desktop", "two_row"));
  for (theme::LayoutSlot& slot : layout->slots) {
    std::erase(slot.controls, "volume");
  }
  layout->slots.push_back(
      theme::LayoutSlot{.name = "centre", .controls = {"volume"}});
  layout->regions.front().rows.push_back(theme::LayoutRow{
      .items = {theme::LayoutItem{.kind = theme::LayoutItemKind::kSlot,
                                  .slot = "centre",
                                  .grow = false}}});
  UiConfig config;
  config.theme_layout = layout;
  Harness harness(config);
  harness.Prepare(true);
  EXPECT_EQ(Press(harness, ControlId::kFullscreen, Direction::kRight),
            ControlId::kVolume);
  EXPECT_EQ(Press(harness, ControlId::kVolume, Direction::kLeft),
            ControlId::kFullscreen);
}

TEST(ThemeLayoutView, AVolumeWithOnlyTheSeekBarLeftExitsToIt) {
  UiConfig config = ConfigFor(Cases()[3]);
  config.hidden_controls = {"play_pause", "mute", "live", "fullscreen"};
  Harness harness(config);
  harness.Prepare(true);
  EXPECT_EQ(Press(harness, ControlId::kSeekBar, Direction::kDown),
            ControlId::kVolume);
  EXPECT_EQ(Press(harness, ControlId::kVolume, Direction::kLeft),
            ControlId::kSeekBar);
  EXPECT_EQ(Press(harness, ControlId::kVolume, Direction::kRight),
            ControlId::kSeekBar);
}

TEST(ThemeLayoutView, TheRestSlotFollowsTheControlOrderAcrossBuiltInSlots) {
  UiConfig config = ConfigFor(Cases()[1]);
  config.control_order = {"cast", "volume"};
  Harness harness(config);
  Populate(harness);
  const auto snapshot = harness.Snapshot();
  const LayoutItemView* rest = FindItem(snapshot->layout, "top_trailing");
  ASSERT_NE(rest, nullptr);
  EXPECT_EQ(Names(*snapshot, rest->controls),
            (std::vector<std::string>{"settings", "cast", "volume"}));
  const std::vector<ControlId> focusable = FocusableInOrder(*snapshot);
  ASSERT_GE(focusable.size(), 2U);
  EXPECT_EQ(Names(*snapshot, {focusable[0], focusable[1]}),
            (std::vector<std::string>{"cast", "volume"}));
}

TEST(ThemeLayoutView, RightToLeftSwapsTheHorizontalEdges) {
  UiConfig config = ConfigFor(Cases()[0]);
  config.rtl = true;
  Harness harness(config);
  Populate(harness);
  const auto snapshot = harness.Snapshot();
  EXPECT_EQ(Edge(*snapshot, ControlId::kPlayPause, Direction::kLeft),
            ControlId::kMute);
  EXPECT_EQ(Edge(*snapshot, ControlId::kPlayPause, Direction::kRight),
            std::nullopt);
}

TEST(ThemeLayoutView, KeyboardNavigationFollowsTheLayoutGraph) {
  Harness harness(ConfigFor(Cases()[3]));
  Populate(harness);
  harness.Send(FocusControl{.id = ControlId::kSeekBar});
  harness.Send(Navigate{.direction = Direction::kDown});
  const auto snapshot = harness.Snapshot();
  ASSERT_TRUE(snapshot->focus.target.has_value());
  EXPECT_EQ(snapshot->focus.target,
            Edge(*snapshot, ControlId::kSeekBar, Direction::kDown));
}

TEST(ThemeLayoutView, SwitchingTheLayoutAtRunTimeRebuildsTheSectionAndFocus) {
  Harness harness(ConfigFor(Cases()[0]));
  Populate(harness);
  harness.Send(FocusControl{.id = ControlId::kMute});
  const std::uint64_t before = harness.Snapshot()->layout.version;
  harness.Machine().SetConfig(ConfigFor(Cases()[1]));
  const auto snapshot = harness.Snapshot();
  EXPECT_EQ(snapshot->layout.name, "hybrid");
  EXPECT_GT(snapshot->layout.version, before);
  ASSERT_TRUE(snapshot->focus.target.has_value());
  EXPECT_TRUE(FindControl(snapshot->controls.controls, *snapshot->focus.target)
                  ->focusable);
}

TEST(ThemeLayoutView, AFailedSelectionLeavesThePreviousLayoutInPlace) {
  theme::LayoutSelector selector(Fixture("harbour"));
  std::vector<theme::Diagnostic> diagnostics;
  ASSERT_TRUE(selector.Select("tv", "", diagnostics));
  UiConfig config;
  config.layout = Layout::kTv;
  config.theme_layout = selector.Current();
  Harness harness(config);
  Populate(harness);
  EXPECT_FALSE(selector.Select("tv", "hybrid", diagnostics));
  EXPECT_FALSE(diagnostics.empty());
  harness.Machine().SetConfig([&] {
    UiConfig next = config;
    next.theme_layout = selector.Current();
    return next;
  }());
  EXPECT_EQ(harness.Snapshot()->layout.name, "edge");
}

TEST(ThemeLayoutView, SectionVersionsBumpOnlyWhenTheLayoutChanges) {
  Harness harness(ConfigFor(Cases()[0]));
  Populate(harness);
  const std::uint64_t version = harness.Snapshot()->layout.version;
  harness.Send(VolumeChanged{.volume = 0.5, .muted = true});
  EXPECT_EQ(harness.Snapshot()->layout.version, version);
}

struct OfficialTheme {
  std::string folder;
  theme::LayoutSet layouts;
};

std::vector<OfficialTheme> OfficialThemes() {
  std::vector<OfficialTheme> themes;
  const std::string root(LUX_OFFICIAL_THEMES);
  const absl::StatusOr<base::JsonValue> index =
      base::ParseJson(ReadFile(absl::StrCat(root, "/index.json")),
                      base::JsonLimits{.max_nesting = 8, .max_entries = 1000});
  EXPECT_TRUE(index.ok()) << index.status();
  const base::JsonValue* listed = index.ok() ? index->Find("themes") : nullptr;
  const auto* entries =
      listed == nullptr ? nullptr
                        : std::get_if<base::JsonValue::Array>(&listed->value);
  if (entries == nullptr) {
    return themes;
  }
  for (const base::JsonValue& entry : *entries) {
    const base::JsonValue* path = entry.Find("path");
    const auto* folder =
        path == nullptr ? nullptr : std::get_if<std::string>(&path->value);
    if (folder == nullptr) {
      ADD_FAILURE() << "a theme in index.json has no path";
      continue;
    }
    std::vector<theme::Diagnostic> diagnostics;
    const std::optional<theme::ThemeFiles> files =
        theme::ReadFolder(absl::StrCat(root, "/", *folder), diagnostics);
    if (!files.has_value()) {
      ADD_FAILURE() << "cannot read the theme folder " << *folder;
      continue;
    }
    themes.push_back(OfficialTheme{
        .folder = *folder, .layouts = LayoutsOf(files->at("theme.json"))});
  }
  return themes;
}

std::set<std::string> CatalogueKeys() {
  std::set<std::string> keys;
  const absl::StatusOr<base::JsonValue> catalogue = base::ParseJson(
      ReadFile(LUX_UI_STRINGS),
      base::JsonLimits{.max_nesting = 16, .max_entries = 100000});
  EXPECT_TRUE(catalogue.ok()) << catalogue.status();
  const base::JsonValue* messages =
      catalogue.ok() ? catalogue->Find("messages") : nullptr;
  const auto* list =
      messages == nullptr
          ? nullptr
          : std::get_if<base::JsonValue::Array>(&messages->value);
  if (list == nullptr) {
    return keys;
  }
  for (const base::JsonValue& message : *list) {
    const base::JsonValue* key = message.Find("key");
    if (const auto* text =
            key == nullptr ? nullptr : std::get_if<std::string>(&key->value)) {
      keys.insert(*text);
    }
  }
  return keys;
}

struct Situation {
  std::string name;
  std::vector<std::string> required;
  void (*enter)(Harness&);
};

const std::vector<Situation>& Situations() {
  static const std::vector<Situation> kSituations{
      {"on_demand",
       {"play_pause", "seek_bar", "mute", "settings", "fullscreen"},
       [](Harness&) {}},
      {"behind_the_live_edge",
       {"play_pause", "seek_bar", "live", "settings", "fullscreen"},
       [](Harness& harness) {
         harness.Send(DurationChanged{.duration_us = 0, .live = true});
         harness.Send(SeekableChanged{.start_us = 0, .end_us = 120'000'000});
         harness.Send(LiveEdgeChanged{.at_live_edge = false});
       }},
      {"skippable_ad",
       {"play_pause", "mute", "skip_ad", "ad_learn_more", "fullscreen"},
       [](Harness& harness) {
         harness.Send(AdBreakStarted{.owner = AdInputOwner::kUi,
                                     .skippable = true,
                                     .click_through = true});
         harness.Send(AdSkipAvailable{});
       }},
      {"provider_owned_ad",
       {"play_pause", "mute", "fullscreen"},
       [](Harness& harness) {
         harness.Send(AdBreakStarted{.owner = AdInputOwner::kProvider,
                                     .skippable = true,
                                     .provider_owns_skip = true});
       }}};
  return kSituations;
}

std::set<ControlId> TabStops(Harness& harness, bool backward) {
  std::set<ControlId> stops;
  const std::size_t presses = harness.Snapshot()->controls.controls.size() + 1;
  for (std::size_t press = 0; press < presses; ++press) {
    harness.Send(FocusTraverse{.backward = backward});
    if (const auto target = harness.Snapshot()->focus.target) {
      stops.insert(*target);
    }
  }
  return stops;
}

void ExpectOperableByKeyboardAndName(Harness& harness,
                                     const Situation& situation,
                                     const std::set<std::string>& catalogue,
                                     std::string_view context) {
  const auto snapshot = harness.Snapshot();
  std::set<std::string> focusable_names;
  for (const ControlView& control : snapshot->controls.controls) {
    if (!control.focusable) {
      continue;
    }
    focusable_names.insert(control.name);
    EXPECT_TRUE(catalogue.contains(control.label_key))
        << control.name << " is named '" << control.label_key
        << "', which the strings catalogue lacks, in " << context;
  }
  for (const std::string& name : situation.required) {
    EXPECT_TRUE(focusable_names.contains(name))
        << name << " cannot take focus in " << context;
  }
  const std::vector<ControlId> focusable = FocusableInOrder(*snapshot);
  const std::set<ControlId> expected(focusable.begin(), focusable.end());
  EXPECT_EQ(TabStops(harness, false), expected) << "Tab in " << context;
  EXPECT_EQ(TabStops(harness, true), expected) << "Shift+Tab in " << context;
  ExpectDpadConnectsEveryControl(harness, context);
}

TEST(OfficialThemeFocus, EveryControlIsReachableAndNamedInEveryLayoutClass) {
  const std::vector<OfficialTheme> themes = OfficialThemes();
  ASSERT_FALSE(themes.empty());
  const std::set<std::string> catalogue = CatalogueKeys();
  ASSERT_FALSE(catalogue.empty());
  const std::map<std::string, Layout> classes{{"desktop", Layout::kDesktop},
                                              {"mobile", Layout::kMobile},
                                              {"tv", Layout::kTv}};
  EXPECT_EQ(theme::EmbeddedContract().layout_classes.size(), classes.size());
  for (const OfficialTheme& theme : themes) {
    for (const auto& [layout_class, layout] : classes) {
      std::size_t served = 0;
      for (const theme::ThemeLayout& candidate : theme.layouts.layouts) {
        if (!candidate.Serves(layout_class)) {
          continue;
        }
        ++served;
        for (const bool rtl : {false, true}) {
          for (const Situation& situation : Situations()) {
            UiConfig config;
            config.layout = layout;
            config.rtl = rtl;
            config.theme_layout =
                std::make_shared<const theme::ThemeLayout>(candidate);
            Harness harness(config);
            harness.Send(SetMenu{.root = SampleMenu()});
            harness.Prepare(true);
            situation.enter(harness);
            ASSERT_TRUE(harness.Snapshot()->layout.active);
            ExpectOperableByKeyboardAndName(
                harness, situation, catalogue,
                absl::StrCat(theme.folder, "/", candidate.name, " ",
                             layout_class, " ", situation.name,
                             rtl ? " right to left" : ""));
          }
        }
      }
      EXPECT_GT(served, 0U)
          << theme.folder << " has no " << layout_class << " layout";
    }
  }
}

}
}
