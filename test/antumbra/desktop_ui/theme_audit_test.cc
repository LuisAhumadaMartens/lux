#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "harness.h"
#include "lux/desktop_ui/accessibility_tree.h"
#include "lux/desktop_ui/compose.h"
#include "lux/desktop_ui/desktop_theme.h"
#include "lux/desktop_ui/draw_list.h"
#include "lux/desktop_ui/embedded_font.h"
#include "lux/desktop_ui/geometry.h"
#include "lux/desktop_ui/layout.h"
#include "lux/desktop_ui/strings.h"
#include "lux/desktop_ui/style.h"
#include "lux/desktop_ui/text_shaper.h"
#include "scenarios.h"
#include "umbra/base/json.h"
#include "umbra/theme/colour.h"
#include "umbra/theme/contexts.h"
#include "umbra/theme/contract.h"
#include "umbra/theme/embedded_themes.h"
#include "umbra/theme/layout.h"
#include "umbra/theme/library.h"
#include "umbra/theme/theme_files.h"
#include "umbra/ui/input.h"
#include "umbra/ui/player_menu.h"
#include "umbra/ui/types.h"
#include "umbra/ui/ui_player.h"
#include "umbra/ui/view_model.h"

namespace lux::desktop_ui {
namespace {

using umbra::ui::ControlId;
using umbra::ui::ControlView;

constexpr std::array kWindows = {
    Size{1920, 1080}, Size{1280, 720}, Size{960, 540}, Size{640, 360},
    Size{480, 270},   Size{426, 240},  Size{320, 180}, Size{360, 640}};
constexpr std::array kLocales = {Locale::kEnglish, Locale::kRussian,
                                 Locale::kPseudoAccented,
                                 Locale::kPseudoMirrored};
constexpr Size kRingWindow{480, 270};
constexpr double kGraphicContrast = 3.0;

struct Audited {
  std::string theme;
  std::string layout;
};

struct State {
  const char* name;
  void (*enter)(umbra::ui::Harness&);
};

umbra::ui::TrackCatalogue Tracks() {
  umbra::ui::TrackCatalogue tracks;
  tracks.audio = {
      {.id = "a-en", .label = "English", .language = "en", .selected = true},
      {.id = "a-es", .label = "", .language = "es", .selected = false}};
  tracks.quality = {
      {.id = "v0", .label = "", .height = 360, .bitrate_bps = 800'000},
      {.id = "v1", .label = "", .height = 720, .bitrate_bps = 2'500'000}};
  return tracks;
}

void WithMenu(umbra::ui::Harness& harness) {
  harness.Send(
      umbra::ui::SetMenu{.root = umbra::ui::BuildPlayerMenu(Tracks(), "")});
}

void OnDemand(umbra::ui::Harness& harness) {
  testing::Playing(harness);
  WithMenu(harness);
}

void Live(umbra::ui::Harness& harness) {
  testing::LiveBehind(harness);
  WithMenu(harness);
}

void AdBreak(umbra::ui::Harness& harness) {
  harness.Prepare(true);
  harness.Send(umbra::ui::AdBreakStarted{.owner = umbra::ui::AdInputOwner::kUi,
                                         .skippable = true,
                                         .provider_owns_skip = false,
                                         .countdown_seconds = 0,
                                         .pod_index = 1,
                                         .pod_size = 3,
                                         .click_through = true});
  harness.Send(umbra::ui::AdSkipAvailable{});
}

constexpr std::array kStates = {State{.name = "on demand", .enter = OnDemand},
                                State{.name = "live", .enter = Live},
                                State{.name = "ad break", .enter = AdBreak}};

std::vector<Audited> DesktopLayouts() {
  std::vector<Audited> audited;
  std::vector<std::filesystem::path> folders;
  for (const auto& entry :
       std::filesystem::directory_iterator(LUX_UI_THEME_DIR)) {
    if (std::filesystem::exists(entry.path() / "theme.json")) {
      folders.push_back(entry.path());
    }
  }
  std::ranges::sort(folders);
  for (const std::filesystem::path& folder : folders) {
    const std::ifstream file(folder / "theme.json", std::ios::binary);
    std::ostringstream text;
    text << file.rdbuf();
    const auto manifest = umbra::base::ParseJson(
        text.str(),
        umbra::base::JsonLimits{.max_nesting = 32, .max_entries = 4096});
    EXPECT_TRUE(manifest.ok()) << manifest.status();
    if (!manifest.ok()) {
      continue;
    }
    const auto* object =
        std::get_if<umbra::base::JsonValue::Object>(&manifest->value);
    const umbra::base::JsonValue* id = manifest->Find("id");
    const std::string* name =
        id == nullptr ? nullptr : std::get_if<std::string>(&id->value);
    EXPECT_NE(object, nullptr);
    EXPECT_NE(name, nullptr);
    if (object == nullptr || name == nullptr) {
      continue;
    }
    const umbra::theme::LayoutSet set =
        umbra::theme::ReadLayouts(*object, umbra::theme::EmbeddedContract());
    for (const umbra::theme::ThemeLayout& layout : set.layouts) {
      if (layout.Serves("desktop")) {
        audited.push_back(Audited{.theme = *name, .layout = layout.name});
      }
    }
  }
  return audited;
}

struct Case {
  State state;
  Locale locale;
  Size window;
};

std::vector<Case> Cases() {
  std::vector<Case> cases;
  for (const State& state : kStates) {
    for (const Locale locale : kLocales) {
      for (const Size window : kWindows) {
        cases.push_back(
            Case{.state = state, .locale = locale, .window = window});
      }
    }
  }
  return cases;
}

class ThemeAuditTest : public ::testing::Test {
 protected:
  void SetUp() override {
    absl::StatusOr<std::unique_ptr<TextShaper>> shaper =
        TextShaper::Create(EmbeddedFontData());
    ASSERT_TRUE(shaper.ok()) << shaper.status();
    shaper_ = *std::move(shaper);
  }

  void Open(const Audited& audited) {
    absl::StatusOr<DesktopTheme> theme = OpenDesktopTheme(ThemeRequest{
        .id = audited.theme, .options = {}, .layout = audited.layout});
    ASSERT_TRUE(theme.ok()) << theme.status();
    ASSERT_EQ(theme->id, audited.theme);
    ASSERT_NE(theme->layout, nullptr);
    ASSERT_EQ(theme->layout->name, audited.layout);
    theme_ = *std::move(theme);
    Select(umbra::theme::Contexts{});
  }

  void Select(const umbra::theme::Contexts& contexts) {
    std::vector<umbra::theme::Diagnostic> diagnostics;
    ASSERT_TRUE(theme_.feed->Select(umbra::theme::Palette::kSrgb, contexts,
                                    diagnostics));
    const absl::StatusOr<Style> style = StyleOf(*theme_.feed);
    ASSERT_TRUE(style.ok()) << style.status();
    style_ = *style;
  }

  void Enter(const State& state, Locale locale) {
    umbra::ui::UiConfig config;
    config.rtl = locale == Locale::kPseudoMirrored;
    config.theme_layout = theme_.layout;
    harness_ = std::make_unique<umbra::ui::Harness>(config);
    state.enter(*harness_);
    catalogue_ = StringCatalogue(locale);
    snapshot_ = harness_->Snapshot();
  }

  Layout Place(Size window) {
    snapshot_ = harness_->Snapshot();
    return ComputeLayout(LayoutInput{.viewport = window,
                                     .view_model = snapshot_.get(),
                                     .style = &style_,
                                     .shaper = shaper_.get(),
                                     .catalogue = &catalogue_});
  }

  std::vector<ControlId> Focusable() {
    std::vector<ControlId> ids;
    for (const ControlView& control : harness_->Snapshot()->controls.controls) {
      if (control.focusable) {
        ids.push_back(control.id);
      }
    }
    return ids;
  }

  std::vector<ControlId> Traverse(bool backward) {
    std::vector<ControlId> visited;
    for (std::size_t step = 0; step <= Focusable().size(); ++step) {
      harness_->Send(umbra::ui::FocusTraverse{.backward = backward});
      const auto target = harness_->Snapshot()->focus.target;
      if (!target || std::ranges::find(visited, *target) != visited.end()) {
        break;
      }
      visited.push_back(*target);
    }
    return visited;
  }

  DrawList Paint(const Layout& layout) {
    FrameInput input;
    input.view_model = snapshot_.get();
    input.layout = &layout;
    input.style = &style_;
    input.shaper = shaper_.get();
    input.catalogue = &catalogue_;
    input.chrome_alpha = 1.0F;
    input.viewport = layout.viewport;
    return Compose(input);
  }

  AccessibilityTree Tree(const Layout& layout) {
    return BuildAccessibilityTree(
        AccessibilityInput{.view_model = snapshot_.get(),
                           .layout = &layout,
                           .catalogue = &catalogue_,
                           .announced_through = 0});
  }

  void ExpectTraversalReachesEveryControl() {
    const std::vector<ControlId> expected = Focusable();
    ASSERT_FALSE(expected.empty());
    EXPECT_TRUE(std::ranges::is_permutation(Traverse(false), expected));
    EXPECT_TRUE(std::ranges::is_permutation(Traverse(true), expected));
  }

  void ExpectFullSizeTargets(Size window) {
    const Layout layout = Place(window);
    const Rect screen{0, 0, window.width, window.height};
    for (const ControlId id : Focusable()) {
      SCOPED_TRACE(static_cast<int>(id));
      const ControlLayout* control = layout.Find(id);
      ASSERT_NE(control, nullptr);
      EXPECT_GE(control->hit.width, style_.target);
      EXPECT_GE(control->hit.height, style_.target);
      EXPECT_EQ(control->hit.Intersected(screen), control->hit);
      EXPECT_EQ(layout.HitTest(control->hit.Centre()), id);
      EXPECT_FALSE(layout.IntersectsProviderReserved(control->hit));
    }
    ExpectNoOverlap(layout);
  }

  static void ExpectNoOverlap(const Layout& layout) {
    for (auto first = layout.controls.begin(); first != layout.controls.end();
         ++first) {
      for (auto second = std::next(first); second != layout.controls.end();
           ++second) {
        EXPECT_TRUE(first->hit.Intersected(second->hit).Empty());
      }
    }
  }

  void ExpectNames(Size window) {
    const Layout layout = Place(window);
    const AccessibilityTree tree = Tree(layout);
    for (const ControlView& control : snapshot_->controls.controls) {
      if (!control.visible) {
        continue;
      }
      SCOPED_TRACE(control.name);
      const AccessibleNode* node = tree.Find(
          kAccessibleControlBase + static_cast<std::uint32_t>(control.id));
      ASSERT_NE(node, nullptr);
      ASSERT_FALSE(control.label_key.empty());
      EXPECT_EQ(node->name, catalogue_.Resolve(control.label_key, {}));
      EXPECT_FALSE(node->name.empty());
      EXPECT_NE(node->name, control.label_key);
      EXPECT_FALSE(node->offscreen);
    }
  }

  void ExpectMenuRows(Size window, std::set<std::int32_t>& reached) {
    const Layout layout = Place(window);
    ASSERT_TRUE(layout.menu.has_value());
    const Rect screen{0, 0, window.width, window.height};
    for (const MenuRowLayout& row : layout.menu->rows) {
      EXPECT_GE(row.hit.width, style_.target);
      EXPECT_GE(row.hit.height, style_.target);
      EXPECT_EQ(row.hit.Intersected(screen), row.hit);
      EXPECT_FALSE(row.label.text.empty());
      if (row.highlighted) {
        reached.insert(row.item);
      }
    }
    for (const AccessibleNode& node : Tree(layout).nodes) {
      if (node.id >= kAccessibleMenuItemBase) {
        EXPECT_FALSE(node.name.empty());
      }
    }
  }

  void ExpectEverySubmenuEntry(Size window) {
    harness_->Send(umbra::ui::Activate{.id = ControlId::kSettings});
    const auto root = harness_->Snapshot()->menu.root;
    ASSERT_NE(root, nullptr);
    std::uint32_t section = 0;
    for (const umbra::ui::MenuNode& submenu : root->children) {
      harness_->Send(umbra::ui::MenuPick{.index = section++});
      std::set<std::int32_t> reached;
      for (std::size_t step = 0; step < submenu.children.size(); ++step) {
        ExpectMenuRows(window, reached);
        harness_->Send(
            umbra::ui::MenuNavigate{.direction = umbra::ui::Direction::kDown});
      }
      EXPECT_EQ(reached.size(), submenu.children.size());
      harness_->Send(umbra::ui::MenuBack{});
    }
  }

  void ExpectRing(ControlId id) {
    harness_->Send(umbra::ui::FocusControl{.id = id});
    const Layout layout = Place(kRingWindow);
    const ControlLayout* control = layout.Find(id);
    ASSERT_NE(control, nullptr);
    const Rect screen{0, 0, kRingWindow.width, kRingWindow.height};
    int rings = 0;
    const DrawList painted = Paint(layout);
    for (const DrawCommand& command : painted.Commands()) {
      const auto* box = std::get_if<RoundedRectCommand>(&command);
      if (box == nullptr || box->border_width <= 0 || box->fill.alpha != 0 ||
          box->border != style_.focus_ring) {
        continue;
      }
      ++rings;
      EXPECT_FALSE(box->rect.Intersected(screen).Empty());
      EXPECT_FALSE(box->rect.Intersected(control->hit).Empty());
    }
    EXPECT_EQ(rings, 1);
  }

  void ExpectRingContrast() const {
    const Rgba ring = style_.focus_ring;
    const Rgba scrim = style_.scrim;
    const double ring_luminance = umbra::theme::RelativeLuminance(
        {.red = ring.red, .green = ring.green, .blue = ring.blue, .alpha = 1});
    const double bar_luminance = umbra::theme::RelativeLuminance(
        {.red = static_cast<double>(scrim.red) * scrim.alpha,
         .green = static_cast<double>(scrim.green) * scrim.alpha,
         .blue = static_cast<double>(scrim.blue) * scrim.alpha,
         .alpha = 1});
    EXPECT_GE(umbra::theme::ContrastRatio(ring_luminance, bar_luminance),
              kGraphicContrast);
  }

  std::unique_ptr<TextShaper> shaper_;
  DesktopTheme theme_;
  Style style_;
  StringCatalogue catalogue_;
  std::unique_ptr<umbra::ui::Harness> harness_;
  std::shared_ptr<const umbra::ui::ViewModel> snapshot_;
};

std::string Where(const Audited& audited, const State& state, Size window,
                  Locale locale) {
  return absl::StrCat(audited.theme, " ", audited.layout, ", ", state.name,
                      ", ", window.width, "x", window.height, ", locale ",
                      static_cast<int>(locale));
}

TEST_F(ThemeAuditTest, EveryEmbeddedThemeHasADesktopLayoutToAudit) {
  umbra::theme::ThemeLibrary library;
  std::vector<umbra::theme::Diagnostic> diagnostics;
  ASSERT_TRUE(library.AddEmbedded(umbra::theme::EmbeddedThemes(), diagnostics));
  std::set<std::string> embedded;
  for (const umbra::theme::ThemeInfo& theme : library.Themes()) {
    embedded.insert(theme.id);
  }
  std::set<std::string> audited;
  for (const Audited& entry : DesktopLayouts()) {
    audited.insert(entry.theme);
  }
  EXPECT_FALSE(embedded.empty());
  EXPECT_EQ(embedded, audited);
}

TEST_F(ThemeAuditTest, TabReachesEveryControlAndEachOneIsAFullSizeTarget) {
  for (const Audited& audited : DesktopLayouts()) {
    Open(audited);
    ASSERT_GT(style_.target, 0.0F);
    for (const auto& [state, locale, window] : Cases()) {
      SCOPED_TRACE(Where(audited, state, window, locale));
      Enter(state, locale);
      ExpectTraversalReachesEveryControl();
      ExpectFullSizeTargets(window);
    }
  }
}

TEST_F(ThemeAuditTest, EveryControlIsNamedForAssistiveTechnology) {
  for (const Audited& audited : DesktopLayouts()) {
    Open(audited);
    for (const auto& [state, locale, window] : Cases()) {
      SCOPED_TRACE(Where(audited, state, window, locale));
      Enter(state, locale);
      ExpectNames(window);
    }
  }
}

TEST_F(ThemeAuditTest, EveryMenuEntryCanBeReachedAndIsAFullSizeNamedTarget) {
  for (const Audited& audited : DesktopLayouts()) {
    Open(audited);
    for (const Locale locale : kLocales) {
      for (const Size window : kWindows) {
        SCOPED_TRACE(Where(audited, kStates.front(), window, locale));
        Enter(kStates.front(), locale);
        ExpectEverySubmenuEntry(window);
      }
    }
  }
}

TEST_F(ThemeAuditTest, TheFocusedControlShowsARingThatStandsOutFromTheBar) {
  for (const Audited& audited : DesktopLayouts()) {
    Open(audited);
    for (const bool high_contrast : {false, true}) {
      umbra::theme::Contexts contexts;
      contexts.high_contrast = high_contrast;
      Select(contexts);
      SCOPED_TRACE(
          absl::StrCat(audited.theme, high_contrast ? " high contrast" : ""));
      ExpectRingContrast();
      for (const State& state : kStates) {
        SCOPED_TRACE(state.name);
        Enter(state, Locale::kEnglish);
        for (const ControlId id : Focusable()) {
          SCOPED_TRACE(static_cast<int>(id));
          ExpectRing(id);
        }
      }
    }
  }
}

}
}
