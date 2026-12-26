#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/statusor.h"
#include "committed_theme.h"
#include "driver_harness.h"
#include "golden_expect.h"
#include "golden_image.h"
#include "lux/desktop_ui/accessibility_bridge.h"
#include "lux/desktop_ui/accessibility_tree.h"
#include "lux/desktop_ui/accessibility_update.h"
#include "lux/desktop_ui/desktop_theme.h"
#include "lux/desktop_ui/desktop_ui.h"
#include "offscreen_presenter.h"
#include "penumbra/desktop/video/presenter.h"
#include "scenarios.h"
#include "theme_animation_vectors.h"
#include "ui_rig.h"
#include "umbra/base/error_catalogue.h"
#include "umbra/theme/colour.h"
#include "umbra/theme/contexts.h"
#include "umbra/theme/feed.h"
#include "umbra/theme/layout.h"
#include "umbra/theme/theme_files.h"
#include "umbra/ui/animation.h"
#include "umbra/ui/input.h"
#include "umbra/ui/types.h"

namespace lux::desktop_ui {
namespace {

using penumbra::desktop::RgbaImage;
using testing::DriverHarness;
using testing::Rig;
using testing::RigOptions;
using testing::UiGpuTest;
using umbra::ui::AnimationSlot;

constexpr int kSettleMillis = 1000;
constexpr int kSpinnerDelayMillis = 600;
constexpr int kLoadingLoopMillis = 250;

class VectorFeed final : public umbra::theme::ThemeFeed {
 public:
  VectorFeed(std::shared_ptr<umbra::theme::ThemeFeed> base,
             testing::AnimationVectors vectors)
      : base_(std::move(base)), vectors_(std::move(vectors)) {
    Replace(false);
  }

  bool Select(umbra::theme::Palette palette,
              const umbra::theme::Contexts& contexts,
              std::vector<umbra::theme::Diagnostic>& diagnostics) override {
    if (!base_->Select(palette, contexts, diagnostics)) {
      return false;
    }
    Replace(contexts.reduced_motion);
    return true;
  }

  std::shared_ptr<const umbra::theme::ThemeLayout> SelectLayout(
      std::string_view layout_class, std::string_view requested,
      std::vector<umbra::theme::Diagnostic>& diagnostics) override {
    return base_->SelectLayout(layout_class, requested, diagnostics);
  }

  [[nodiscard]] const umbra::theme::Contexts& DefaultContexts() const override {
    return base_->DefaultContexts();
  }
  [[nodiscard]] const umbra::theme::SectionBodies& Bodies() const override {
    return bodies_;
  }
  [[nodiscard]] std::string_view Settings() const override {
    return base_->Settings();
  }
  [[nodiscard]] const umbra::theme::ThemeColours& SrgbColours() const override {
    return base_->SrgbColours();
  }
  [[nodiscard]] const umbra::theme::ThemeAmbientFilters& AmbientFilters()
      const override {
    return base_->AmbientFilters();
  }

 private:
  void Replace(bool reduced) {
    bodies_ = base_->Bodies();
    bodies_.at(
        static_cast<std::size_t>(umbra::theme::ThemeSection::kAnimations)) =
        reduced ? vectors_.reduced_section : vectors_.full_section;
  }

  std::shared_ptr<umbra::theme::ThemeFeed> base_;
  testing::AnimationVectors vectors_;
  umbra::theme::SectionBodies bodies_;
};

void Nothing(DriverHarness& /*harness*/) {}

void PlayingWithCaptionsButton(DriverHarness& harness) {
  harness.Send(umbra::ui::RegisterControl{.name = "captions_button",
                                          .label_key = "menu.captions",
                                          .icon_token = "icon.captions",
                                          .slot = umbra::ui::Slot::kTrailing});
  testing::Playing(harness);
}

struct Scenario {
  AnimationSlot slot;
  void (*arrange)(DriverHarness&);
  void (*trigger)(DriverHarness&);
  int middle_millis;
  bool loops;
  bool has_reduced_variant;
};

constexpr std::array<Scenario, umbra::ui::kAnimationSlotCount> kScenarios = {{
    {.slot = AnimationSlot::kControlsShow,
     .arrange = testing::ControlsHidden<DriverHarness>,
     .trigger =
         [](DriverHarness& harness) { harness.Send(umbra::ui::FocusChrome{}); },
     .middle_millis = 50,
     .loops = false,
     .has_reduced_variant = true},
    {.slot = AnimationSlot::kControlsHide,
     .arrange = testing::Playing<DriverHarness>,
     .trigger =
         [](DriverHarness& harness) {
           harness.Send(umbra::ui::HideControls{});
         },
     .middle_millis = 140,
     .loops = false,
     .has_reduced_variant = false},
    {.slot = AnimationSlot::kLoading,
     .arrange = Nothing,
     .trigger =
         [](DriverHarness& harness) {
           harness.Send(umbra::ui::LoadStarted{});
           harness.AdvanceMillis(kSpinnerDelayMillis);
         },
     .middle_millis = 250,
     .loops = true,
     .has_reduced_variant = true},
    {.slot = AnimationSlot::kBuffering,
     .arrange = testing::Playing<DriverHarness>,
     .trigger =
         [](DriverHarness& harness) {
           harness.Send(umbra::ui::Waiting{});
           harness.AdvanceMillis(kSpinnerDelayMillis);
         },
     .middle_millis = 400,
     .loops = true,
     .has_reduced_variant = false},
    {.slot = AnimationSlot::kPlayPause,
     .arrange = testing::Playing<DriverHarness>,
     .trigger =
         [](DriverHarness& harness) {
           harness.Send(umbra::ui::TogglePlay{});
           harness.Send(umbra::ui::PlaybackPaused{});
         },
     .middle_millis = 100,
     .loops = false,
     .has_reduced_variant = false},
    {.slot = AnimationSlot::kVolume,
     .arrange = testing::Playing<DriverHarness>,
     .trigger =
         [](DriverHarness& harness) {
           harness.Send(umbra::ui::VolumeChanged{.volume = 0.7, .muted = true});
         },
     .middle_millis = 40,
     .loops = false,
     .has_reduced_variant = false},
    {.slot = AnimationSlot::kCaptionsToggle,
     .arrange = PlayingWithCaptionsButton,
     .trigger =
         [](DriverHarness& harness) {
           harness.Send(
               umbra::ui::CaptionsChanged{.showing = true, .animate = true});
         },
     .middle_millis = 60,
     .loops = false,
     .has_reduced_variant = false},
    {.slot = AnimationSlot::kFullscreenToggle,
     .arrange = testing::Paused<DriverHarness>,
     .trigger =
         [](DriverHarness& harness) {
           harness.Send(umbra::ui::PresentationChanged{
               .mode = umbra::ui::PresentationMode::kFullscreen});
         },
     .middle_millis = 100,
     .loops = false,
     .has_reduced_variant = false},
    {.slot = AnimationSlot::kSeek,
     .arrange = testing::Playing<DriverHarness>,
     .trigger =
         [](DriverHarness& harness) {
           harness.Send(umbra::ui::SeekSteps{.steps = 1});
         },
     .middle_millis = 200,
     .loops = false,
     .has_reduced_variant = false},
    {.slot = AnimationSlot::kScrub,
     .arrange = testing::Playing<DriverHarness>,
     .trigger =
         [](DriverHarness& harness) {
           harness.Send(umbra::ui::ScrubBegin{.fraction = 0.5});
         },
     .middle_millis = 50,
     .loops = false,
     .has_reduced_variant = false},
    {.slot = AnimationSlot::kError,
     .arrange = testing::Playing<DriverHarness>,
     .trigger =
         [](DriverHarness& harness) {
           harness.Send(umbra::ui::PlaybackFailed{
               .code = umbra::base::ErrorCode::kNetworkTimeout});
         },
     .middle_millis = 80,
     .loops = false,
     .has_reduced_variant = true},
}};

enum class Pressure { kNone, kLowMemory, kThermal, kLateFrame, kPowerSaving };

void Apply(DriverHarness& harness, Pressure pressure) {
  switch (pressure) {
    case Pressure::kNone:
      break;
    case Pressure::kLowMemory:
      harness.Send(umbra::ui::AnimationEnvironmentChanged{.low_memory = true,
                                                          .power_saving = false,
                                                          .thermal = false,
                                                          .visible = true});
      break;
    case Pressure::kThermal:
      harness.Send(umbra::ui::AnimationEnvironmentChanged{.low_memory = false,
                                                          .power_saving = false,
                                                          .thermal = true,
                                                          .visible = true});
      break;
    case Pressure::kLateFrame:
      harness.Send(umbra::ui::FrameLate{});
      break;
    case Pressure::kPowerSaving:
      harness.Send(umbra::ui::AnimationEnvironmentChanged{.low_memory = false,
                                                          .power_saving = true,
                                                          .thermal = false,
                                                          .visible = true});
      break;
  }
}

struct Conditions {
  Pressure from_start = Pressure::kNone;
  Pressure part_way = Pressure::kNone;
  bool reduced_motion = false;
};

struct Frames {
  RgbaImage middle;
  RgbaImage later;
};

using Spoken = std::vector<std::string>;

std::string Describe(const AccessibleNode& node) {
  std::string line = std::to_string(node.id) + " role " +
                     std::to_string(static_cast<int>(node.role)) + " '" +
                     node.name + "' '" + node.description + "' '" +
                     node.value_text + "'";
  if (node.busy) {
    line += " busy";
  }
  if (node.offscreen) {
    line += " offscreen";
  }
  if (!node.enabled) {
    line += " disabled";
  }
  if (node.focused) {
    line += " focused";
  }
  return line;
}

struct SpokenState {
  Spoken nodes;
  std::vector<AccessibleAnnouncement> announcements;
  bool busy = false;
  friend bool operator==(const SpokenState&, const SpokenState&) = default;
};

class ListeningBridge final : public AccessibilityBridge {
 public:
  explicit ListeningBridge(std::shared_ptr<SpokenState> reader)
      : reader_(std::move(reader)) {}

  void Apply(const AccessibilityTree& tree,
             const AccessibilityUpdate& update) override {
    reader_->nodes.clear();
    for (const AccessibleNode& node : tree.nodes) {
      reader_->nodes.push_back(Describe(node));
    }
    const AccessibleNode* root = tree.Find(kAccessibleRootId);
    reader_->busy = root != nullptr && root->busy;
    reader_->announcements.insert(reader_->announcements.end(),
                                  update.announcements.begin(),
                                  update.announcements.end());
  }

 private:
  std::shared_ptr<SpokenState> reader_;
};

struct Waits {
  SpokenState loading;
  SpokenState playing;
  SpokenState buffering;
  SpokenState resumed;
  RgbaImage loading_frame;
};

class DesktopUiSlotAnimationTest : public UiGpuTest {
 protected:
  static bool Same(const RgbaImage& first, const RgbaImage& second) {
    return first.size == second.size &&
           testing::Compare(first, second, testing::kPerPixelThreshold)
                   .exceeding_fraction == 0;
  }

  static std::unique_ptr<Rig> MakeAnimatedRig(bool reduced_motion) {
    const std::optional<DesktopTheme> edge = testing::CommittedTheme("edge");
    absl::StatusOr<testing::AnimationVectors> vectors =
        testing::ReadAnimationVectors();
    if (!edge.has_value() || !vectors.ok()) {
      ADD_FAILURE() << "The theme or the vectors cannot be read";
      return nullptr;
    }
    RigOptions options;
    options.ui.theme =
        std::make_shared<VectorFeed>(edge->feed, *std::move(vectors));
    options.ui.contexts.reduced_motion = reduced_motion;
    options.config.theme_layout = edge->layout;
    std::unique_ptr<Rig> rig = MakeRig(options);
    if (rig != nullptr && reduced_motion) {
      rig->harness.Send(umbra::ui::SystemMotionChanged{.reduced = true});
    }
    return rig;
  }

  static std::optional<Waits> Listen(bool reduced_motion) {
    std::unique_ptr<Rig> rig = MakeAnimatedRig(reduced_motion);
    if (rig == nullptr) {
      return std::nullopt;
    }
    const auto reader = std::make_shared<SpokenState>();
    rig->ui->SetAccessibilityBridge(std::make_unique<ListeningBridge>(reader));
    const auto capture = [&reader] {
      return SpokenState{
          .nodes = reader->nodes,
          .announcements = std::exchange(reader->announcements, {}),
          .busy = reader->busy};
    };
    const auto hear = [&rig, &capture] {
      static_cast<void>(rig->Render());
      return capture();
    };
    Waits waits;
    rig->harness.Send(umbra::ui::LoadStarted{});
    rig->harness.AdvanceMillis(kSpinnerDelayMillis);
    static_cast<void>(rig->Render());
    rig->harness.AdvanceMillis(kLoadingLoopMillis);
    waits.loading_frame = rig->Render();
    waits.loading = capture();
    rig->harness.Prepare(true);
    waits.playing = hear();
    rig->harness.Send(umbra::ui::Waiting{});
    rig->harness.AdvanceMillis(kSpinnerDelayMillis);
    waits.buffering = hear();
    rig->harness.Send(umbra::ui::PlaybackStarted{});
    waits.resumed = hear();
    return waits;
  }

  static std::optional<Frames> Play(const Scenario& scenario,
                                    const Conditions& run) {
    std::unique_ptr<Rig> rig = MakeAnimatedRig(run.reduced_motion);
    if (rig == nullptr) {
      return std::nullopt;
    }
    Apply(rig->harness, run.from_start);
    scenario.arrange(rig->harness);
    static_cast<void>(rig->Render());
    scenario.trigger(rig->harness);
    static_cast<void>(rig->Render());
    rig->harness.AdvanceMillis(scenario.middle_millis);
    if (run.part_way != Pressure::kNone) {
      static_cast<void>(rig->Render());
      Apply(rig->harness, run.part_way);
    }
    Frames frames;
    frames.middle = rig->Render();
    rig->harness.AdvanceMillis(kSettleMillis - scenario.middle_millis);
    frames.later = rig->Render();
    return frames;
  }
};

TEST_P(DesktopUiSlotAnimationTest, EverySlotPlaysAndEndsAsASkippedOne) {
  for (const Scenario& scenario : kScenarios) {
    SCOPED_TRACE(umbra::ui::AnimationSlotName(scenario.slot));
    const std::optional<Frames> played = Play(scenario, Conditions{});
    const std::optional<Frames> skipped =
        Play(scenario, {.from_start = Pressure::kPowerSaving,
                        .part_way = Pressure::kNone,
                        .reduced_motion = false});
    if (!played.has_value() || !skipped.has_value()) {
      return;
    }
    EXPECT_FALSE(Same(played->middle, skipped->middle));
    if (!scenario.loops) {
      EXPECT_TRUE(Same(played->later, skipped->later));
    }
  }
}

TEST_P(DesktopUiSlotAnimationTest, EverySlotJumpsToTheEndWhenItGivesWay) {
  for (const Scenario& scenario : kScenarios) {
    SCOPED_TRACE(umbra::ui::AnimationSlotName(scenario.slot));
    const std::optional<Frames> skipped =
        Play(scenario, {.from_start = Pressure::kPowerSaving,
                        .part_way = Pressure::kNone,
                        .reduced_motion = false});
    if (!skipped.has_value()) {
      return;
    }
    for (const Pressure pressure :
         {Pressure::kLowMemory, Pressure::kThermal, Pressure::kLateFrame}) {
      SCOPED_TRACE(static_cast<int>(pressure));
      const std::optional<Frames> gave_way =
          Play(scenario, {.from_start = Pressure::kNone,
                          .part_way = pressure,
                          .reduced_motion = false});
      if (!gave_way.has_value()) {
        return;
      }
      EXPECT_TRUE(Same(gave_way->middle, skipped->middle));
    }
  }
}

TEST_P(DesktopUiSlotAnimationTest, EverySlotHonoursReducedMotion) {
  for (const Scenario& scenario : kScenarios) {
    SCOPED_TRACE(umbra::ui::AnimationSlotName(scenario.slot));
    const std::optional<Frames> reduced =
        Play(scenario, {.from_start = Pressure::kNone,
                        .part_way = Pressure::kNone,
                        .reduced_motion = true});
    const std::optional<Frames> end =
        Play(scenario, {.from_start = Pressure::kPowerSaving,
                        .part_way = Pressure::kNone,
                        .reduced_motion = true});
    if (!reduced.has_value() || !end.has_value()) {
      return;
    }
    EXPECT_EQ(Same(reduced->middle, end->middle),
              !scenario.has_reduced_variant);
    if (!scenario.loops) {
      EXPECT_TRUE(Same(reduced->later, end->later));
    }
  }
}

TEST_P(DesktopUiSlotAnimationTest,
       LoadingAndBufferingSoundTheSameWithReducedMotion) {
  const std::optional<Waits> full = Listen(false);
  const std::optional<Waits> reduced = Listen(true);
  if (!full.has_value() || !reduced.has_value()) {
    return;
  }
  EXPECT_FALSE(Same(full->loading_frame, reduced->loading_frame));

  EXPECT_TRUE(full->loading.busy);
  EXPECT_FALSE(full->playing.busy);
  EXPECT_TRUE(full->buffering.busy);
  EXPECT_FALSE(full->resumed.busy);
  EXPECT_TRUE(full->loading.announcements.empty());
  ASSERT_EQ(full->playing.announcements.size(), 1U);
  EXPECT_EQ(full->playing.announcements.front().text, "Playing");
  EXPECT_EQ(full->playing.announcements.front().politeness,
            umbra::ui::Politeness::kPolite);
  EXPECT_TRUE(full->buffering.announcements.empty());
  EXPECT_TRUE(full->resumed.announcements.empty());

  EXPECT_EQ(reduced->loading, full->loading);
  EXPECT_EQ(reduced->playing, full->playing);
  EXPECT_EQ(reduced->buffering, full->buffering);
  EXPECT_EQ(reduced->resumed, full->resumed);
}

INSTANTIATE_TEST_SUITE_P(
    Presenters, DesktopUiSlotAnimationTest,
    ::testing::ValuesIn(penumbra::desktop::testing::AvailableBackends()),
    [](const ::testing::TestParamInfo<
        penumbra::desktop::testing::PresenterBackend>& info) {
      return penumbra::desktop::testing::BackendName(info.param);
    });

}
}
