#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "gtest/gtest.h"
#include "harness.h"
#include "umbra/base/error_catalogue.h"
#include "umbra/ui/effect.h"
#include "umbra/ui/input.h"
#include "umbra/ui/keyboard_map.h"
#include "umbra/ui/reduce.h"
#include "umbra/ui/state.h"
#include "umbra/ui/types.h"
#include "umbra/ui/view_model.h"

namespace umbra::ui {
namespace {

template <class T>
std::size_t Count(const Harness& harness) {
  std::size_t count = 0;
  for (const SequencedEffect& sequenced : harness.Effects()) {
    if (std::holds_alternative<T>(sequenced.effect)) {
      ++count;
    }
  }
  return count;
}

template <class T>
const T* LastOf(const Harness& harness) {
  const T* found = nullptr;
  for (const SequencedEffect& sequenced : harness.Effects()) {
    if (const auto* effect = std::get_if<T>(&sequenced.effect)) {
      found = effect;
    }
  }
  return found;
}

const ControlView* Find(const ViewModel& view_model, ControlId id) {
  return FindControl(view_model.controls.controls, id);
}

bool ChromeShown(Harness& harness) {
  return harness.Snapshot()->modes.chrome_visible;
}

std::shared_ptr<const MenuNode> SampleMenu() {
  MenuNode root;
  MenuNode quality{.id = "quality",
                   .label_key = "menu.quality",
                   .kind = MenuItemKind::kSubmenu,
                   .selected = false,
                   .children = {},
                   .label_args = {}};
  quality.children.push_back(MenuNode{.id = "quality.auto",
                                      .label_key = "menu.quality.auto",
                                      .kind = MenuItemKind::kChoice,
                                      .selected = true,
                                      .children = {},
                                      .label_args = {}});
  quality.children.push_back(MenuNode{.id = "quality.1080",
                                      .label_key = "menu.quality.1080",
                                      .kind = MenuItemKind::kChoice,
                                      .selected = false,
                                      .children = {},
                                      .label_args = {}});
  root.children.push_back(std::move(quality));
  root.children.push_back(MenuNode{.id = "captions",
                                   .label_key = "menu.captions",
                                   .kind = MenuItemKind::kToggle,
                                   .selected = false,
                                   .children = {},
                                   .label_args = {}});
  return std::make_shared<const MenuNode>(std::move(root));
}

UiConfig TvConfig() {
  UiConfig config;
  config.layout = Layout::kTv;
  return config;
}

TEST(AutoHide, HidesAfterTheConfiguredInactivity) {
  Harness harness;
  harness.Prepare(true);
  harness.Send(PointerActivity{});
  harness.AdvanceMillis(2999);
  EXPECT_TRUE(ChromeShown(harness));
  harness.AdvanceMillis(1);
  EXPECT_FALSE(ChromeShown(harness));
  EXPECT_FALSE(Find(*harness.Snapshot(), ControlId::kPlayPause)->visible);
}

TEST(AutoHide, ActivityMovesTheDeadlineWithoutAnotherTimer) {
  Harness harness;
  harness.Prepare(true);
  harness.AdvanceMillis(2000);
  harness.Send(PointerActivity{});
  harness.AdvanceMillis(2999);
  EXPECT_TRUE(ChromeShown(harness));
  harness.AdvanceMillis(1);
  EXPECT_FALSE(ChromeShown(harness));
  std::size_t auto_hide_timers = 0;
  for (const SequencedEffect& sequenced : harness.Effects()) {
    const auto* timer = std::get_if<StartTimer>(&sequenced.effect);
    if (timer != nullptr && timer->kind == TimerKind::kAutoHide) {
      ++auto_hide_timers;
    }
  }
  EXPECT_EQ(auto_hide_timers, 2U);
}

TEST(AutoHide, PausedPlaybackKeepsTheChromeShown) {
  Harness harness;
  harness.Prepare(true);
  harness.Send(Pause{});
  harness.AdvanceMillis(60'000);
  EXPECT_TRUE(ChromeShown(harness));
}

TEST(AutoHide, PointerOverTheControlsPinsTheChrome) {
  Harness harness;
  harness.Prepare(true);
  harness.Send(PointerEntered{});
  harness.AdvanceMillis(10'000);
  EXPECT_TRUE(ChromeShown(harness));
  harness.Send(PointerLeft{});
  harness.AdvanceMillis(2999);
  EXPECT_TRUE(ChromeShown(harness));
  harness.AdvanceMillis(1);
  EXPECT_FALSE(ChromeShown(harness));
}

TEST(AutoHide, ATapTogglesTheChrome) {
  Harness harness;
  harness.Prepare(false);
  harness.Send(ToggleControls{});
  EXPECT_FALSE(ChromeShown(harness));
  harness.Send(ToggleControls{});
  EXPECT_TRUE(ChromeShown(harness));
}

TEST(AutoHide, StaleTimersAreIgnored) {
  Harness harness;
  harness.Prepare(true);
  harness.Send(TimerFired{.kind = TimerKind::kAutoHide, .generation = 9999});
  harness.Send(TimerFired{.kind = TimerKind::kSpinner, .generation = 1});
  harness.Send(TimerFired{.kind = TimerKind::kValueText, .generation = 77});
  EXPECT_TRUE(ChromeShown(harness));
}

TEST(Spinner, AppearsOnlyAfterTheDelay) {
  Harness harness;
  harness.Prepare(true);
  harness.Send(Waiting{});
  harness.AdvanceMillis(499);
  EXPECT_FALSE(harness.Snapshot()->modes.spinner);
  harness.AdvanceMillis(1);
  const auto snapshot = harness.Snapshot();
  EXPECT_TRUE(snapshot->modes.spinner);
  EXPECT_EQ(snapshot->modes.phase, PlaybackPhase::kBuffering);
}

TEST(Spinner, ShortStallsNeverFlicker) {
  Harness harness;
  harness.Prepare(true);
  harness.Send(Waiting{});
  harness.AdvanceMillis(100);
  harness.Send(PlaybackStarted{});
  harness.AdvanceMillis(1000);
  const auto snapshot = harness.Snapshot();
  EXPECT_FALSE(snapshot->modes.spinner);
  EXPECT_EQ(snapshot->modes.phase, PlaybackPhase::kPlaying);
}

TEST(Spinner, InitialLoadAlsoWaitsForTheDelay) {
  Harness harness;
  harness.Send(LoadStarted{});
  harness.AdvanceMillis(499);
  EXPECT_FALSE(harness.Snapshot()->modes.spinner);
  harness.AdvanceMillis(1);
  EXPECT_TRUE(harness.Snapshot()->modes.spinner);
}

TEST(ErrorPanel, ShowsTheCatalogueCodeAndAnnouncesAssertively) {
  Harness harness;
  harness.Prepare(true);
  harness.Send(PlaybackFailed{.code = base::ErrorCode::kNetworkTimeout});
  const auto snapshot = harness.Snapshot();
  ASSERT_TRUE(snapshot->modes.error.has_value());
  EXPECT_EQ(snapshot->modes.error->code, base::ErrorCode::kNetworkTimeout);
  EXPECT_TRUE(snapshot->modes.error->retryable);
  EXPECT_EQ(snapshot->modes.phase, PlaybackPhase::kError);
  EXPECT_FALSE(Find(*snapshot, ControlId::kPlayPause)->enabled);
  ASSERT_FALSE(snapshot->announcements.queue.empty());
  EXPECT_EQ(snapshot->announcements.queue.back().key, "announce.error");
  EXPECT_EQ(snapshot->announcements.queue.back().politeness,
            Politeness::kAssertive);
  harness.AdvanceMillis(60'000);
  EXPECT_TRUE(ChromeShown(harness));
}

TEST(Scrubbing, PreviewFollowsTheThumbWithOneSeekOutstanding) {
  Harness harness;
  harness.Prepare(true);
  harness.ClearEffects();
  harness.Send(ScrubBegin{.fraction = 0.25});
  ASSERT_EQ(Count<PlayerSeek>(harness), 1U);
  EXPECT_EQ(LastOf<PlayerSeek>(harness)->position_us, 150'000'000);
  EXPECT_FALSE(LastOf<PlayerSeek>(harness)->precise);
  auto snapshot = harness.Snapshot();
  ASSERT_TRUE(snapshot->seek_bar.scrub.has_value());
  EXPECT_EQ(snapshot->seek_bar.scrub->position_us, 150'000'000);
  EXPECT_EQ(snapshot->seek_bar.playhead.rate, 0.0);
  harness.Send(ScrubMove{.fraction = 0.5});
  EXPECT_EQ(Count<PlayerSeek>(harness), 1U);
  EXPECT_EQ(harness.Snapshot()->seek_bar.scrub->position_us, 300'000'000);
  harness.Send(Seeked{.position_us = 150'000'000});
  ASSERT_EQ(Count<PlayerSeek>(harness), 2U);
  EXPECT_EQ(LastOf<PlayerSeek>(harness)->position_us, 300'000'000);
  harness.Send(ScrubEnd{});
  ASSERT_EQ(Count<PlayerSeek>(harness), 3U);
  EXPECT_TRUE(LastOf<PlayerSeek>(harness)->precise);
  snapshot = harness.Snapshot();
  EXPECT_FALSE(snapshot->seek_bar.scrub.has_value());
  EXPECT_EQ(snapshot->seek_bar.playhead.position_us, 300'000'000);
  EXPECT_EQ(snapshot->seek_bar.playhead.rate, 0.0);
  harness.Send(Seeked{.position_us = 300'000'000});
  EXPECT_EQ(harness.Snapshot()->seek_bar.playhead.rate, 1.0);
}

TEST(Scrubbing, PinsTheChromeUntilItEnds) {
  Harness harness;
  harness.Prepare(true);
  harness.Send(ScrubBegin{.fraction = 0.1});
  harness.AdvanceMillis(10'000);
  EXPECT_TRUE(ChromeShown(harness));
  harness.Send(ScrubCancel{});
  harness.AdvanceMillis(3000);
  EXPECT_FALSE(ChromeShown(harness));
}

TEST(Playback, TogglePlayFlipsAtOnceAndTheEngineCorrectsIt) {
  Harness harness;
  harness.Prepare(false);
  harness.ClearEffects();
  harness.Send(TogglePlay{});
  EXPECT_EQ(Count<PlayerPlay>(harness), 1U);
  auto snapshot = harness.Snapshot();
  EXPECT_EQ(Find(*snapshot, ControlId::kPlayPause)->label_key, "control.pause");
  EXPECT_EQ(snapshot->modes.phase, PlaybackPhase::kPlaying);
  harness.Send(PlayRejected{});
  snapshot = harness.Snapshot();
  EXPECT_EQ(Find(*snapshot, ControlId::kPlayPause)->label_key, "control.play");
  EXPECT_EQ(snapshot->modes.phase, PlaybackPhase::kPaused);
}

TEST(Playback, EndedPlaybackRestartsFromTheBeginning) {
  Harness harness;
  harness.Prepare(true);
  harness.AdvanceMillis(5000);
  harness.Send(PlaybackEnded{});
  EXPECT_EQ(harness.Snapshot()->modes.phase, PlaybackPhase::kEnded);
  harness.Send(TogglePlay{});
  const auto snapshot = harness.Snapshot();
  EXPECT_EQ(snapshot->modes.phase, PlaybackPhase::kPlaying);
  EXPECT_EQ(snapshot->seek_bar.playhead.position_us, 0);
}

TEST(Playback, ControlsAreUnavailableWithoutASource) {
  Harness harness;
  const auto snapshot = harness.Snapshot();
  EXPECT_FALSE(Find(*snapshot, ControlId::kPlayPause)->enabled);
  harness.Send(TogglePlay{});
  EXPECT_TRUE(harness.Effects().empty());
}

TEST(Playhead, SteadyPlaybackPublishesNothingPerTimeUpdate) {
  Harness harness;
  harness.Prepare(true);
  const auto before = harness.Snapshot();
  harness.AdvanceMillis(10'000);
  harness.Send(TimeUpdate{.position_us = 10'050'000, .anchor_us = 0});
  const auto steady = harness.Snapshot();
  EXPECT_EQ(steady->seek_bar.version, before->seek_bar.version);
  harness.Send(TimeUpdate{.position_us = 11'000'000, .anchor_us = 0});
  const auto corrected = harness.Snapshot();
  EXPECT_EQ(corrected->seek_bar.version, before->seek_bar.version + 1);
  EXPECT_EQ(corrected->seek_bar.playhead.position_us, 11'000'000);
}

TEST(Playhead, RateIsThePlaybackRateTimesTheResampleRatio) {
  Harness harness;
  harness.Prepare(true);
  harness.Send(RateChanged{.rate = 2.0, .resample_ratio = 0.5});
  EXPECT_EQ(harness.Snapshot()->seek_bar.playhead.rate, 1.0);
  harness.Send(RateChanged{.rate = 1.5, .resample_ratio = 1.0});
  EXPECT_EQ(harness.Snapshot()->seek_bar.playhead.rate, 1.5);
  harness.Send(Waiting{});
  EXPECT_EQ(harness.Snapshot()->seek_bar.playhead.rate, 0.0);
  harness.Send(PlaybackStarted{});
  EXPECT_EQ(harness.Snapshot()->seek_bar.playhead.rate, 1.5);
  harness.Send(Pause{});
  EXPECT_EQ(harness.Snapshot()->seek_bar.playhead.rate, 0.0);
}

TEST(Playhead, ARateChangeKeepsTheElapsedPosition) {
  Harness harness;
  harness.Prepare(true);
  harness.AdvanceMillis(4000);
  harness.Send(Pause{});
  const Playhead playhead = harness.Snapshot()->seek_bar.playhead;
  EXPECT_EQ(playhead.position_us, 4'000'000);
  EXPECT_EQ(playhead.anchor_us, 4'000'000);
}

TEST(Playhead, ValueTextFollowsPlaybackAtACoarseInterval) {
  Harness harness;
  harness.Prepare(true);
  const auto text = [&harness] {
    return std::get<std::int64_t>(harness.Snapshot()
                                      ->controls.controls.front()
                                      .value_text->args.front()
                                      .value);
  };
  EXPECT_EQ(text(), 0);
  harness.AdvanceMillis(4999);
  EXPECT_EQ(text(), 0);
  harness.AdvanceMillis(1);
  EXPECT_EQ(text(), 5);
  harness.AdvanceMillis(5000);
  EXPECT_EQ(text(), 10);
}

TEST(Playhead, LiveStreamsDescribeTheDistanceBehindTheEdge) {
  Harness harness;
  harness.Send(LoadStarted{});
  harness.Send(DurationChanged{.duration_us = 0, .live = true});
  harness.Send(SeekableChanged{.start_us = 100'000'000, .end_us = 160'000'000});
  harness.Send(CanPlay{});
  const auto snapshot = harness.Snapshot();
  const ControlView* seek = Find(*snapshot, ControlId::kSeekBar);
  ASSERT_TRUE(seek->value_text.has_value());
  EXPECT_EQ(seek->value_text->key, "value.live");
  EXPECT_TRUE(snapshot->seek_bar.live);
  EXPECT_TRUE(seek->enabled);
}

void PrepareLive(Harness& harness, bool at_edge) {
  harness.Send(LoadStarted{});
  harness.Send(DurationChanged{.duration_us = 0, .live = true});
  harness.Send(SeekableChanged{.start_us = 100'000'000, .end_us = 160'000'000});
  harness.Send(LiveEdgeChanged{.at_live_edge = at_edge});
  harness.Send(CanPlay{});
  harness.Send(PlaybackStarted{});
}

TEST(LiveBadge, IsHiddenForOnDemandMedia) {
  Harness harness;
  harness.Prepare(true);
  const auto snapshot = harness.Snapshot();
  const ControlView* live = Find(*snapshot, ControlId::kLive);
  ASSERT_NE(live, nullptr);
  EXPECT_FALSE(live->visible);
  EXPECT_FALSE(live->enabled);
  EXPECT_FALSE(live->focusable);
  EXPECT_FALSE(snapshot->seek_bar.at_live_edge);
  harness.ClearEffects();
  harness.Send(Activate{.id = ControlId::kLive});
  harness.Send(SeekToLive{});
  harness.Send(KeyboardInput{SeekToLive{}});
  EXPECT_TRUE(harness.Effects().empty());
}

TEST(LiveBadge, FollowsTheLiveEdgeState) {
  Harness harness;
  PrepareLive(harness, true);
  auto snapshot = harness.Snapshot();
  const ControlView* live = Find(*snapshot, ControlId::kLive);
  ASSERT_NE(live, nullptr);
  EXPECT_TRUE(live->visible);
  EXPECT_TRUE(live->enabled);
  EXPECT_EQ(live->kind, ControlKind::kButton);
  EXPECT_EQ(live->role, Role::kButton);
  EXPECT_EQ(live->label_key, "control.live");
  EXPECT_TRUE(snapshot->seek_bar.at_live_edge);
  harness.Send(LiveEdgeChanged{.at_live_edge = false});
  snapshot = harness.Snapshot();
  EXPECT_EQ(Find(*snapshot, ControlId::kLive)->label_key, "control.go_live");
  EXPECT_FALSE(snapshot->seek_bar.at_live_edge);
  harness.Send(LiveEdgeChanged{.at_live_edge = true});
  snapshot = harness.Snapshot();
  EXPECT_EQ(Find(*snapshot, ControlId::kLive)->label_key, "control.live");
}

TEST(LiveBadge, ActivationSeeksToLive) {
  Harness harness;
  PrepareLive(harness, false);
  harness.ClearEffects();
  harness.Send(Activate{.id = ControlId::kLive});
  EXPECT_EQ(Count<PlayerSeekToLive>(harness), 1U);
  harness.ClearEffects();
  harness.Send(SeekToLive{});
  EXPECT_EQ(Count<PlayerSeekToLive>(harness), 1U);
}

TEST(LiveBadge, IsReachableByTheKeyboardAndFocusActivation) {
  Harness harness;
  PrepareLive(harness, false);
  harness.Send(ShowControls{});
  bool reached = false;
  for (int step = 0; step < 8 && !reached; ++step) {
    harness.Send(KeyboardInput{FocusTraverse{.backward = false}});
    reached = harness.Snapshot()->focus.target == ControlId::kLive;
  }
  ASSERT_TRUE(reached);
  harness.ClearEffects();
  harness.Send(KeyboardInput{ActivateFocused{}});
  EXPECT_EQ(Count<PlayerSeekToLive>(harness), 1U);
}

TEST(LiveBadge, AnnouncesEdgeChangesOnceEach) {
  Harness harness;
  PrepareLive(harness, true);
  static_cast<void>(harness.Snapshot());
  harness.Send(LiveEdgeChanged{.at_live_edge = false});
  auto snapshot = harness.Snapshot();
  ASSERT_FALSE(snapshot->announcements.queue.empty());
  EXPECT_EQ(snapshot->announcements.queue.back().key,
            "announce.behind_live_edge");
  EXPECT_EQ(snapshot->announcements.queue.back().politeness,
            Politeness::kPolite);
  harness.Send(LiveEdgeChanged{.at_live_edge = false});
  harness.Send(LiveEdgeChanged{.at_live_edge = true});
  snapshot = harness.Snapshot();
  EXPECT_EQ(snapshot->announcements.queue.back().key, "announce.live_edge");
}

TEST(LiveBadge, HidesInAdBreaksAndWhenTheSourceIsCleared) {
  Harness harness;
  PrepareLive(harness, true);
  harness.Send(AdBreakStarted{.owner = AdInputOwner::kUi});
  EXPECT_FALSE(Find(*harness.Snapshot(), ControlId::kLive)->visible);
  harness.Send(AdBreakEnded{});
  EXPECT_TRUE(Find(*harness.Snapshot(), ControlId::kLive)->visible);
  harness.Send(SourceCleared{});
  const auto snapshot = harness.Snapshot();
  EXPECT_FALSE(Find(*snapshot, ControlId::kLive)->visible);
  EXPECT_FALSE(snapshot->seek_bar.at_live_edge);
}

TEST(LiveBadge, ALiveStreamBecomingOnDemandClearsTheEdgeState) {
  Harness harness;
  PrepareLive(harness, true);
  harness.Send(DurationChanged{.duration_us = 60'000'000, .live = false});
  const auto snapshot = harness.Snapshot();
  EXPECT_FALSE(Find(*snapshot, ControlId::kLive)->visible);
  EXPECT_FALSE(snapshot->seek_bar.at_live_edge);
}

TEST(LiveSeekBar, OffersNoPositionBehindAnEmptyDvrWindow) {
  Harness harness;
  harness.Send(LoadStarted{});
  harness.Send(DurationChanged{.duration_us = 0, .live = true});
  harness.Send(SeekableChanged{.start_us = 160'000'000, .end_us = 160'000'000});
  harness.Send(CanPlay{});
  harness.Send(PlaybackStarted{});
  auto snapshot = harness.Snapshot();
  EXPECT_FALSE(Find(*snapshot, ControlId::kSeekBar)->enabled);
  harness.ClearEffects();
  harness.Send(SeekToFraction{.fraction = 0});
  harness.Send(SeekSteps{.steps = -3});
  for (const SequencedEffect& sequenced : harness.Effects()) {
    if (const auto* seek = std::get_if<PlayerSeek>(&sequenced.effect)) {
      EXPECT_GE(seek->position_us, 160'000'000);
    }
  }
}

TEST(LiveSeekBar, ScrubbingStaysInsideTheSeekableWindow) {
  Harness harness;
  PrepareLive(harness, true);
  harness.Send(SeekableChanged{.start_us = 150'000'000, .end_us = 160'000'000});
  harness.ClearEffects();
  harness.Send(SeekToFraction{.fraction = 0});
  const auto* seek = LastOf<PlayerSeek>(harness);
  ASSERT_NE(seek, nullptr);
  EXPECT_EQ(seek->position_us, 150'000'000);
  harness.Send(SeekSteps{.steps = -100});
  seek = LastOf<PlayerSeek>(harness);
  ASSERT_NE(seek, nullptr);
  EXPECT_GE(seek->position_us, 150'000'000);
}

TEST(Publication, OneFrameRequestPerFrameAndNothingWhenNothingChanges) {
  Harness harness;
  harness.Prepare(true);
  static_cast<void>(harness.Snapshot());
  int requests = 0;
  harness.Machine().SetFrameRequestHook([&requests] { ++requests; });
  harness.Send(PointerActivity{});
  EXPECT_EQ(requests, 0);
  harness.Send(ToggleMute{});
  harness.Send(ToggleMute{});
  harness.Send(ToggleMute{});
  EXPECT_EQ(requests, 1);
  static_cast<void>(harness.Snapshot());
  harness.Send(ToggleMute{});
  EXPECT_EQ(requests, 2);
}

TEST(Publication, OnlyChangedSectionsGetANewVersion) {
  Harness harness;
  harness.Prepare(true);
  const auto before = harness.Snapshot();
  harness.Send(ToggleMute{});
  const auto after = harness.Snapshot();
  EXPECT_EQ(after->controls.version, before->controls.version + 1);
  EXPECT_EQ(after->seek_bar.version, before->seek_bar.version);
  EXPECT_EQ(after->focus.version, before->focus.version);
  EXPECT_EQ(after->menu.version, before->menu.version);
  EXPECT_EQ(after->modes.version, before->modes.version);
}

TEST(Announcements, AreDeliveredOnceThroughASnapshot) {
  Harness harness;
  harness.Prepare(false);
  harness.Send(TogglePlay{});
  auto snapshot = harness.Snapshot();
  ASSERT_EQ(snapshot->announcements.queue.size(), 1U);
  EXPECT_EQ(snapshot->announcements.queue[0].key, "announce.play");
  EXPECT_EQ(harness.Snapshot()->announcements.queue.size(), 1U);
  harness.Send(TogglePlay{});
  snapshot = harness.Snapshot();
  ASSERT_EQ(snapshot->announcements.queue.size(), 1U);
  EXPECT_EQ(snapshot->announcements.queue[0].key, "announce.pause");
  EXPECT_EQ(snapshot->announcements.queue[0].sequence, 2U);
}

TEST(Announcements, CoalescedFramesDoNotDropThem) {
  Harness harness;
  harness.Prepare(false);
  harness.Send(TogglePlay{});
  harness.Send(TogglePlay{});
  harness.Send(TogglePlay{});
  EXPECT_EQ(harness.Snapshot()->announcements.queue.size(), 3U);
}

TEST(Seeking, DefaultModeControlsKeyboardAndSliderSeeks) {
  UiConfig config;
  config.default_seek_mode = DefaultSeekMode::kFast;
  Harness harness(config);
  harness.Prepare(true);

  harness.Send(SeekSteps{.steps = 1});
  ASSERT_NE(LastOf<PlayerSeek>(harness), nullptr);
  EXPECT_FALSE(LastOf<PlayerSeek>(harness)->precise);

  harness.ClearEffects();
  harness.Send(SeekToFraction{.fraction = 0.5});
  ASSERT_NE(LastOf<PlayerSeek>(harness), nullptr);
  EXPECT_FALSE(LastOf<PlayerSeek>(harness)->precise);

  harness.ClearEffects();
  harness.Send(ScrubBegin{.fraction = 0.5});
  harness.Send(ScrubEnd{});
  ASSERT_NE(LastOf<PlayerSeek>(harness), nullptr);
  EXPECT_FALSE(LastOf<PlayerSeek>(harness)->precise);
  EXPECT_EQ(LastOf<PlayerSeek>(harness)->position_us, 300'000'000);
}

TEST(Seeking, ADragAlwaysEndsWithAnAccurateSeek) {
  for (const DefaultSeekMode mode :
       {DefaultSeekMode::kAccurate, DefaultSeekMode::kFast}) {
    UiConfig config;
    config.default_seek_mode = mode;
    Harness harness(config);
    harness.Prepare(true);
    harness.ClearEffects();
    harness.Send(ScrubBegin{.fraction = 0.25});
    harness.Send(ScrubMove{.fraction = 0.5});
    harness.Send(ScrubEnd{});
    ASSERT_NE(LastOf<PlayerSeek>(harness), nullptr);
    EXPECT_TRUE(LastOf<PlayerSeek>(harness)->precise);
    EXPECT_EQ(LastOf<PlayerSeek>(harness)->position_us, 300'000'000);
  }
}

TEST(Seeking, AMoveThatDoesNotChangeTheFractionIsStillAClick) {
  UiConfig config;
  config.default_seek_mode = DefaultSeekMode::kFast;
  Harness harness(config);
  harness.Prepare(true);
  harness.ClearEffects();
  harness.Send(ScrubBegin{.fraction = 0.5});
  harness.Send(ScrubMove{.fraction = 0.5});
  harness.Send(ScrubEnd{});
  ASSERT_NE(LastOf<PlayerSeek>(harness), nullptr);
  EXPECT_FALSE(LastOf<PlayerSeek>(harness)->precise);
}

TEST(Seeking, AnAccurateDefaultMakesAClickPrecise) {
  Harness harness;
  harness.Prepare(true);
  harness.ClearEffects();
  harness.Send(ScrubBegin{.fraction = 0.5});
  harness.Send(ScrubEnd{});
  ASSERT_NE(LastOf<PlayerSeek>(harness), nullptr);
  EXPECT_TRUE(LastOf<PlayerSeek>(harness)->precise);
}

TEST(Seeking, ThePlayheadFollowsThePositionTheSeekResolvedTo) {
  UiConfig config;
  config.default_seek_mode = DefaultSeekMode::kFast;
  Harness harness(config);
  harness.Prepare(true);
  harness.Send(ScrubBegin{.fraction = 0.5});
  harness.Send(ScrubEnd{});
  harness.Send(Seeking{});
  harness.Send(Seeked{.position_us = 290'000'000});
  EXPECT_EQ(harness.Snapshot()->seek_bar.playhead.position_us, 290'000'000);
  harness.Send(TimeUpdate{.position_us = 295'000'000,
                          .anchor_us = harness.Machine().NowMicros()});
  EXPECT_EQ(harness.Snapshot()->seek_bar.playhead.position_us, 295'000'000);
}

TEST(Announcements, ASeekThatLandsIsAnnounced) {
  Harness harness;
  harness.Prepare(true);
  harness.Send(SeekSteps{.steps = 1});
  harness.Send(Seeked{.position_us = 5'000'000});
  const auto snapshot = harness.Snapshot();
  EXPECT_EQ(snapshot->announcements.queue.back().key, "announce.seeked");
}

TEST(Menu, OpeningPinsTheChromeAndBackUnwindsInOrder) {
  Harness harness;
  harness.Send(SetMenu{.root = SampleMenu()});
  harness.Prepare(true);
  EXPECT_TRUE(Find(*harness.Snapshot(), ControlId::kSettings)->visible);
  harness.Send(Activate{.id = ControlId::kSettings});
  EXPECT_TRUE(harness.Snapshot()->menu.open);
  EXPECT_EQ(Find(*harness.Snapshot(), ControlId::kSettings)->expanded,
            std::optional<bool>(true));
  harness.AdvanceMillis(10'000);
  EXPECT_TRUE(ChromeShown(harness));
  harness.Send(Navigate{.direction = Direction::kDown});
  EXPECT_EQ(harness.Snapshot()->menu.highlighted, 1U);
  harness.Send(Navigate{.direction = Direction::kUp});
  harness.Send(Navigate{.direction = Direction::kRight});
  EXPECT_EQ(harness.Snapshot()->menu.path, std::vector<std::uint32_t>{0});
  harness.Send(Back{});
  EXPECT_TRUE(harness.Snapshot()->menu.path.empty());
  EXPECT_TRUE(harness.Snapshot()->menu.open);
  harness.Send(Back{});
  EXPECT_FALSE(harness.Snapshot()->menu.open);
  EXPECT_TRUE(ChromeShown(harness));
  harness.ClearEffects();
  harness.Send(Back{});
  EXPECT_FALSE(ChromeShown(harness));
  harness.Send(Back{});
  EXPECT_EQ(Count<BackToApp>(harness), 1U);
}

TEST(Menu, ChoicesNotifyTheAppAndCloseTheMenu) {
  Harness harness;
  harness.Send(SetMenu{.root = SampleMenu()});
  harness.Prepare(true);
  harness.Send(Activate{.id = ControlId::kSettings});
  harness.Send(Navigate{.direction = Direction::kRight});
  harness.Send(Navigate{.direction = Direction::kDown});
  harness.Send(ActivateFocused{});
  ASSERT_EQ(Count<MenuChoice>(harness), 1U);
  EXPECT_EQ(LastOf<MenuChoice>(harness)->item_id, "quality.1080");
  EXPECT_FALSE(harness.Snapshot()->menu.open);
}

TEST(Menu, TogglesStayOpen) {
  Harness harness;
  harness.Send(SetMenu{.root = SampleMenu()});
  harness.Prepare(true);
  harness.Send(Activate{.id = ControlId::kSettings});
  harness.Send(Navigate{.direction = Direction::kDown});
  harness.Send(ActivateFocused{});
  EXPECT_EQ(LastOf<MenuChoice>(harness)->item_id, "captions");
  EXPECT_TRUE(harness.Snapshot()->menu.open);
}

TEST(Menu, PickingASubmenuRowEntersItAndPickingAChoiceNotifiesTheApp) {
  Harness harness;
  harness.Send(SetMenu{.root = SampleMenu()});
  harness.Prepare(true);
  harness.Send(Activate{.id = ControlId::kSettings});
  harness.Send(MenuPick{.index = 0});
  EXPECT_EQ(harness.Snapshot()->menu.path, std::vector<std::uint32_t>{0});
  EXPECT_EQ(harness.Snapshot()->menu.highlighted, 0U);
  harness.Send(MenuPick{.index = 1});
  ASSERT_EQ(Count<MenuChoice>(harness), 1U);
  EXPECT_EQ(LastOf<MenuChoice>(harness)->item_id, "quality.1080");
  EXPECT_FALSE(harness.Snapshot()->menu.open);
}

TEST(Menu, PickingAToggleKeepsTheMenuOpenAndHighlightsTheRow) {
  Harness harness;
  harness.Send(SetMenu{.root = SampleMenu()});
  harness.Prepare(true);
  harness.Send(Activate{.id = ControlId::kSettings});
  harness.Send(MenuPick{.index = 1});
  EXPECT_EQ(LastOf<MenuChoice>(harness)->item_id, "captions");
  EXPECT_TRUE(harness.Snapshot()->menu.open);
  EXPECT_EQ(harness.Snapshot()->menu.highlighted, 1U);
}

TEST(Menu, PickingOutsideTheRowsOrWithTheMenuClosedDoesNothing) {
  Harness harness;
  harness.Send(SetMenu{.root = SampleMenu()});
  harness.Prepare(true);
  harness.Send(MenuPick{.index = 0});
  EXPECT_FALSE(harness.Snapshot()->menu.open);
  EXPECT_EQ(Count<MenuChoice>(harness), 0U);
  harness.Send(Activate{.id = ControlId::kSettings});
  harness.Send(MenuPick{.index = 9});
  EXPECT_TRUE(harness.Snapshot()->menu.open);
  EXPECT_TRUE(harness.Snapshot()->menu.path.empty());
  EXPECT_EQ(Count<MenuChoice>(harness), 0U);
}

std::shared_ptr<const MenuNode> MenuWithAudioFirst() {
  MenuNode root = *SampleMenu();
  MenuNode audio{.id = "audio",
                 .label_key = "menu.audio",
                 .kind = MenuItemKind::kSubmenu,
                 .selected = false,
                 .children = {},
                 .label_args = {}};
  audio.children.push_back(MenuNode{.id = "audio.en",
                                    .label_key = "menu.literal",
                                    .kind = MenuItemKind::kChoice,
                                    .selected = true,
                                    .children = {},
                                    .label_args = {}});
  root.children.insert(root.children.begin(), std::move(audio));
  return std::make_shared<const MenuNode>(std::move(root));
}

TEST(Menu, TheHighlightStaysOnItsItemWhenItemsArriveBeforeIt) {
  Harness harness;
  harness.Send(SetMenu{.root = SampleMenu()});
  harness.Prepare(true);
  harness.Send(Activate{.id = ControlId::kSettings});
  harness.Send(Navigate{.direction = Direction::kUp});
  ASSERT_EQ(harness.Snapshot()->menu.highlighted, 1U);
  harness.Send(SetMenu{.root = MenuWithAudioFirst()});
  EXPECT_TRUE(harness.Snapshot()->menu.open);
  EXPECT_EQ(harness.Snapshot()->menu.highlighted, 2U);
  harness.Send(ActivateFocused{});
  ASSERT_EQ(Count<MenuChoice>(harness), 1U);
  EXPECT_EQ(LastOf<MenuChoice>(harness)->item_id, "captions");
}

TEST(Menu, AnOpenSubmenuStaysOpenWhenItemsArriveBeforeIt) {
  Harness harness;
  harness.Send(SetMenu{.root = SampleMenu()});
  harness.Prepare(true);
  harness.Send(Activate{.id = ControlId::kSettings});
  harness.Send(Navigate{.direction = Direction::kRight});
  harness.Send(Navigate{.direction = Direction::kDown});
  harness.Send(SetMenu{.root = MenuWithAudioFirst()});
  EXPECT_EQ(harness.Snapshot()->menu.path, std::vector<std::uint32_t>{1});
  EXPECT_EQ(harness.Snapshot()->menu.highlighted, 1U);
  harness.Send(ActivateFocused{});
  ASSERT_EQ(Count<MenuChoice>(harness), 1U);
  EXPECT_EQ(LastOf<MenuChoice>(harness)->item_id, "quality.1080");
}

TEST(Menu, AnOpenSubmenuClosesWhenItsItemGoes) {
  Harness harness;
  harness.Send(SetMenu{.root = MenuWithAudioFirst()});
  harness.Prepare(true);
  harness.Send(Activate{.id = ControlId::kSettings});
  harness.Send(Navigate{.direction = Direction::kRight});
  ASSERT_EQ(harness.Snapshot()->menu.path, std::vector<std::uint32_t>{0});
  harness.Send(SetMenu{.root = SampleMenu()});
  EXPECT_FALSE(harness.Snapshot()->menu.open);
}

TEST(Menu, RightToLeftMirrorsSubmenuNavigation) {
  UiConfig config;
  config.rtl = true;
  for (const bool mirror : {false, true}) {
    config.mirror_control_bar = mirror;
    Harness harness(config);
    harness.Send(SetMenu{.root = SampleMenu()});
    harness.Prepare(true);
    harness.Send(Activate{.id = ControlId::kSettings});
    harness.Send(Navigate{.direction = Direction::kLeft});
    EXPECT_EQ(harness.Snapshot()->menu.path.size(), 1U);
    harness.Send(Navigate{.direction = Direction::kRight});
    EXPECT_TRUE(harness.Snapshot()->menu.path.empty());
    EXPECT_TRUE(harness.Snapshot()->menu.open);
    harness.Send(Navigate{.direction = Direction::kRight});
    EXPECT_FALSE(harness.Snapshot()->menu.open);
  }
}

TEST(Menu, ThereIsNoSettingsButtonWithoutAMenu) {
  Harness harness;
  harness.Prepare(true);
  EXPECT_FALSE(Find(*harness.Snapshot(), ControlId::kSettings)->visible);
  harness.Send(OpenMenu{});
  EXPECT_FALSE(harness.Snapshot()->menu.open);
}

TEST(AdMode, ClosesTheMenuAndHidesWhatItReduces) {
  Harness harness;
  harness.Send(SetMenu{.root = SampleMenu()});
  harness.Prepare(true);
  harness.Send(Activate{.id = ControlId::kSettings});
  ASSERT_TRUE(harness.Snapshot()->menu.open);
  harness.Send(AdBreakStarted{.owner = AdInputOwner::kUi, .skippable = true});
  auto snapshot = harness.Snapshot();
  EXPECT_FALSE(snapshot->menu.open);
  EXPECT_TRUE(snapshot->modes.ad_active);
  EXPECT_FALSE(Find(*snapshot, ControlId::kSeekBar)->visible);
  EXPECT_FALSE(Find(*snapshot, ControlId::kSettings)->visible);
  EXPECT_TRUE(Find(*snapshot, ControlId::kSkipAd)->visible);
  EXPECT_FALSE(Find(*snapshot, ControlId::kSkipAd)->enabled);
  EXPECT_EQ(snapshot->announcements.queue.back().key, "announce.ad_started");
  harness.ClearEffects();
  harness.Send(Activate{.id = ControlId::kSeekBar});
  harness.Send(Activate{.id = ControlId::kSettings});
  harness.Send(SeekSteps{.steps = 1});
  harness.Send(SeekToFraction{.fraction = 0.5});
  harness.Send(ScrubBegin{.fraction = 0.5});
  harness.Send(OpenMenu{});
  harness.Send(Activate{.id = ControlId::kSkipAd});
  EXPECT_TRUE(harness.Effects().empty());
  harness.Send(AdSkipAvailable{});
  EXPECT_TRUE(Find(*harness.Snapshot(), ControlId::kSkipAd)->enabled);
  harness.Send(Activate{.id = ControlId::kSkipAd});
  EXPECT_EQ(Count<SkipAdRequested>(harness), 1U);
  harness.Send(AdBreakEnded{});
  snapshot = harness.Snapshot();
  EXPECT_FALSE(snapshot->modes.ad_active);
  EXPECT_TRUE(Find(*snapshot, ControlId::kSeekBar)->visible);
}

TEST(AdMode, FocusMovesToTheSkipControlWhenItBecomesAvailable) {
  Harness harness(TvConfig());
  harness.Prepare(true);
  harness.Send(Navigate{.direction = Direction::kRight});
  ASSERT_EQ(harness.Snapshot()->focus.target, ControlId::kPlayPause);
  harness.Send(AdBreakStarted{.owner = AdInputOwner::kUi, .skippable = true});
  EXPECT_EQ(harness.Snapshot()->focus.target, ControlId::kPlayPause);
  harness.Send(AdSkipAvailable{});
  EXPECT_EQ(harness.Snapshot()->focus.target, ControlId::kSkipAd);
  harness.Send(AdBreakEnded{});
  EXPECT_EQ(harness.Snapshot()->focus.target, ControlId::kPlayPause);
}

void BeginSkippableAd(Harness& harness) {
  harness.Send(AdBreakStarted{.owner = AdInputOwner::kUi, .skippable = true});
}

TEST(AdMode, FocusStaysWhereTheViewerMovedItDuringABreak) {
  Harness harness(TvConfig());
  harness.Prepare(true);
  harness.Send(Navigate{.direction = Direction::kRight});
  BeginSkippableAd(harness);
  harness.Send(AdSkipAvailable{});
  harness.Send(FocusControl{.id = ControlId::kMute});
  ASSERT_EQ(harness.Snapshot()->focus.target, ControlId::kMute);
  harness.Send(AdBreakEnded{});
  EXPECT_EQ(harness.Snapshot()->focus.target, ControlId::kMute);
}

TEST(AdMode, FocusReturnsPastEveryAdOfAPod) {
  Harness harness(TvConfig());
  harness.Prepare(true);
  harness.Send(Navigate{.direction = Direction::kRight});
  BeginSkippableAd(harness);
  harness.Send(AdSkipAvailable{});
  BeginSkippableAd(harness);
  ASSERT_NE(harness.Snapshot()->focus.target, ControlId::kSkipAd);
  harness.Send(AdSkipAvailable{});
  ASSERT_EQ(harness.Snapshot()->focus.target, ControlId::kSkipAd);
  harness.Send(AdBreakEnded{});
  EXPECT_EQ(harness.Snapshot()->focus.target, ControlId::kPlayPause);
}

TEST(AdMode, FocusReturnsToAControlTheBreakHid) {
  Harness harness(TvConfig());
  harness.Prepare(true);
  harness.Send(Navigate{.direction = Direction::kRight});
  harness.Send(FocusControl{.id = ControlId::kSeekBar});
  ASSERT_EQ(harness.Snapshot()->focus.target, ControlId::kSeekBar);
  BeginSkippableAd(harness);
  ASSERT_NE(harness.Snapshot()->focus.target, ControlId::kSeekBar);
  harness.Send(AdSkipAvailable{});
  harness.Send(AdBreakEnded{});
  EXPECT_EQ(harness.Snapshot()->focus.target, ControlId::kSeekBar);
}

TEST(AdMode, FocusReturnsAfterTheViewerTabsToTheSkipControl) {
  Harness harness;
  harness.Prepare(true);
  harness.Send(FocusControl{.id = ControlId::kPlayPause});
  ASSERT_EQ(harness.Snapshot()->focus.target, ControlId::kPlayPause);
  BeginSkippableAd(harness);
  harness.Send(FocusControl{.id = ControlId::kMute});
  harness.Send(AdSkipAvailable{});
  harness.Send(FocusControl{.id = ControlId::kFullscreen});
  harness.Send(FocusControl{.id = ControlId::kSkipAd});
  ASSERT_EQ(harness.Snapshot()->focus.target, ControlId::kSkipAd);
  harness.Send(AdBreakEnded{});
  EXPECT_EQ(harness.Snapshot()->focus.target, ControlId::kFullscreen);
}

TEST(AdMode, HiddenControlsRememberWhereFocusWasBeforeTheBreak) {
  Harness harness(TvConfig());
  harness.Prepare(true);
  harness.Send(Navigate{.direction = Direction::kRight});
  BeginSkippableAd(harness);
  harness.Send(AdSkipAvailable{});
  harness.AdvanceMillis(3000);
  harness.Send(AdBreakEnded{});
  EXPECT_EQ(harness.Snapshot()->focus.restore, ControlId::kPlayPause);
  harness.Send(Navigate{.direction = Direction::kRight});
  EXPECT_EQ(harness.Snapshot()->focus.target, ControlId::kPlayPause);
}

TEST(AdMode, LearnMoreIsOfferedOnlyWhenTheUiOwnsAnAdWithAClickThrough) {
  Harness harness;
  harness.Prepare(true);
  EXPECT_FALSE(Find(*harness.Snapshot(), ControlId::kAdLearnMore)->visible);
  harness.Send(OpenAdClickThrough{});
  harness.Send(Activate{.id = ControlId::kAdLearnMore});
  EXPECT_EQ(Count<AdClickThroughRequested>(harness), 0U);

  harness.Send(
      AdBreakStarted{.owner = AdInputOwner::kUi, .click_through = true});
  const ControlView* learn_more =
      Find(*harness.Snapshot(), ControlId::kAdLearnMore);
  EXPECT_TRUE(learn_more->visible);
  EXPECT_TRUE(learn_more->enabled);
  EXPECT_TRUE(learn_more->focusable);
  EXPECT_EQ(learn_more->slot, Slot::kLeading);
  EXPECT_EQ(learn_more->label_key, "control.ad_learn_more");
  EXPECT_EQ(learn_more->icon_token, "icon.open_external");
  harness.Send(Activate{.id = ControlId::kAdLearnMore});
  EXPECT_EQ(Count<AdClickThroughRequested>(harness), 1U);
  harness.Send(OpenAdClickThrough{});
  EXPECT_EQ(Count<AdClickThroughRequested>(harness), 2U);
  EXPECT_TRUE(harness.Snapshot()->modes.ad_active);

  harness.ClearEffects();
  harness.Send(
      AdBreakStarted{.owner = AdInputOwner::kUi, .click_through = false});
  EXPECT_FALSE(Find(*harness.Snapshot(), ControlId::kAdLearnMore)->visible);
  harness.Send(
      AdBreakStarted{.owner = AdInputOwner::kProvider, .click_through = true});
  EXPECT_FALSE(Find(*harness.Snapshot(), ControlId::kAdLearnMore)->visible);
  harness.Send(OpenAdClickThrough{});
  harness.Send(Activate{.id = ControlId::kAdLearnMore});
  EXPECT_EQ(Count<AdClickThroughRequested>(harness), 0U);

  harness.Send(
      AdBreakStarted{.owner = AdInputOwner::kUi, .click_through = true});
  harness.Send(AdBreakEnded{});
  EXPECT_FALSE(Find(*harness.Snapshot(), ControlId::kAdLearnMore)->visible);
  harness.Send(OpenAdClickThrough{});
  EXPECT_EQ(Count<AdClickThroughRequested>(harness), 0U);
}

TEST(AdMode, LearnMoreSurvivesEveryUpdateWithinTheAd) {
  Harness harness;
  harness.Prepare(true);
  harness.Send(AdBreakStarted{
      .owner = AdInputOwner::kUi, .skippable = true, .click_through = true});
  harness.Send(AdPlaybackStarted{});
  harness.Send(AdCountdownChanged{.remaining_seconds = 3});
  harness.Send(AdBufferingStarted{});
  harness.Send(AdBufferingEnded{});
  harness.Send(AdPlaybackPaused{});
  harness.Send(AdPlaybackResumed{});
  harness.Send(AdSkipAvailable{});
  const auto snapshot = harness.Snapshot();
  EXPECT_TRUE(Find(*snapshot, ControlId::kAdLearnMore)->enabled);
  EXPECT_TRUE(Find(*snapshot, ControlId::kSkipAd)->enabled);
  EXPECT_EQ(snapshot->modes.ad_phase, AdPhase::kPlaying);
  EXPECT_EQ(snapshot->modes.ad_countdown_seconds, 3);
}

TEST(AdMode, KeyboardReachesLearnMoreUnderEveryShortcutSetting) {
  for (const AdKeyboardShortcuts shortcuts :
       {AdKeyboardShortcuts::kNone, AdKeyboardShortcuts::kMediaKeysOnly,
        AdKeyboardShortcuts::kAll}) {
    UiConfig config;
    config.ads_keyboard_shortcuts = shortcuts;
    Harness harness(config);
    harness.Prepare(true);
    harness.Send(
        AdBreakStarted{.owner = AdInputOwner::kUi, .click_through = true});
    harness.ClearEffects();
    for (int presses = 0; presses < 8 && harness.Snapshot()->focus.target !=
                                             ControlId::kAdLearnMore;
         ++presses) {
      harness.Send(KeyboardInput{FocusTraverse{.backward = false}});
    }
    ASSERT_EQ(harness.Snapshot()->focus.target, ControlId::kAdLearnMore);
    harness.Send(KeyboardInput{.intent = *KeyToIntent("Escape")});
    EXPECT_EQ(Count<AdClickThroughRequested>(harness), 0U);
    harness.Send(KeyboardInput{ActivateFocused{}});
    EXPECT_EQ(Count<AdClickThroughRequested>(harness), 1U);
    EXPECT_TRUE(harness.Snapshot()->modes.ad_active);
  }
}

TEST(AdMode, FocusLeavesLearnMoreWhenTheNextAdHasNoClickThrough) {
  Harness harness(TvConfig());
  harness.Prepare(true);
  harness.Send(Navigate{.direction = Direction::kRight});
  harness.Send(AdBreakStarted{.owner = AdInputOwner::kUi,
                              .pod_index = 1,
                              .pod_size = 2,
                              .click_through = true});
  harness.Send(FocusControl{.id = ControlId::kAdLearnMore});
  ASSERT_EQ(harness.Snapshot()->focus.target, ControlId::kAdLearnMore);
  harness.Send(AdBreakStarted{.owner = AdInputOwner::kUi,
                              .pod_index = 2,
                              .pod_size = 2,
                              .click_through = false});
  const auto snapshot = harness.Snapshot();
  ASSERT_TRUE(snapshot->focus.target.has_value());
  EXPECT_NE(snapshot->focus.target, ControlId::kAdLearnMore);
  EXPECT_TRUE(Find(*snapshot, *snapshot->focus.target)->focusable);
  EXPECT_TRUE(CheckInvariants(harness.State(), TvConfig()).empty());
}

TEST(AdMode, HidingLearnMoreByNameRemovesItAndItsIntent) {
  UiConfig config;
  config.hidden_controls = {"ad_learn_more"};
  Harness harness(config);
  harness.Prepare(true);
  harness.Send(
      AdBreakStarted{.owner = AdInputOwner::kUi, .click_through = true});
  EXPECT_EQ(Find(*harness.Snapshot(), ControlId::kAdLearnMore), nullptr);
  harness.Send(OpenAdClickThrough{});
  harness.Send(Activate{.id = ControlId::kAdLearnMore});
  EXPECT_EQ(Count<AdClickThroughRequested>(harness), 0U);
}

TEST(AdMode, ProviderOwnsAdAreaWhileTheBandRemainsInteractive) {
  Harness harness;
  harness.Prepare(true);
  harness.Send(
      AdBreakStarted{.owner = AdInputOwner::kProvider, .skippable = false});
  harness.ClearEffects();
  harness.Send(TogglePlay{});
  harness.Send(ToggleMute{});
  harness.Send(Activate{.id = ControlId::kPlayPause});
  EXPECT_FALSE(harness.Effects().empty());
  const auto snapshot = harness.Snapshot();
  EXPECT_TRUE(Find(*snapshot, ControlId::kPlayPause)->enabled);
  harness.Send(Back{});
  EXPECT_FALSE(ChromeShown(harness));
}

TEST(AdMode, KeyboardShortcutSettingAppliesToEveryValue) {
  const std::array<std::tuple<AdKeyboardShortcuts, bool, bool>, 3> cases{{
      {AdKeyboardShortcuts::kNone, false, false},
      {AdKeyboardShortcuts::kMediaKeysOnly, true, false},
      {AdKeyboardShortcuts::kAll, true, true},
  }};
  for (const auto& [shortcuts, allows_media_keys, allows_all_shortcuts] :
       cases) {
    UiConfig config;
    config.ads_keyboard_shortcuts = shortcuts;
    Harness harness(config);
    harness.Prepare(true);
    harness.Send(AdBreakStarted{.owner = AdInputOwner::kUi});
    harness.ClearEffects();
    harness.Send(KeyboardInput{.intent = *KeyToIntent("Space")});
    EXPECT_EQ(Count<AdPauseRequested>(harness), allows_media_keys);
    harness.ClearEffects();
    harness.Send(KeyboardInput{.intent = *KeyToIntent("m")});
    EXPECT_EQ(Count<PlayerSetMuted>(harness), allows_media_keys);
    harness.ClearEffects();
    harness.Send(KeyboardInput{.intent = *KeyToIntent("f")});
    EXPECT_EQ(Count<RequestPresentation>(harness), allows_all_shortcuts);
    harness.ClearEffects();
    harness.Send(KeyboardInput{.intent = *KeyToIntent("c")});
    EXPECT_EQ(Count<PlayerToggleCaptions>(harness), allows_all_shortcuts);
    harness.ClearEffects();
    harness.Send(KeyboardInput{.intent = *KeyToIntent("ArrowRight")});
    EXPECT_TRUE(harness.Effects().empty());
    harness.ClearEffects();
    harness.Send(KeyboardInput{.intent = *KeyToIntent("Escape")});
    EXPECT_TRUE(harness.Effects().empty());
    EXPECT_TRUE(harness.Snapshot()->modes.ad_active);
  }
}

TEST(AdMode, EscapeOnlyLeavesFullscreenAndNeverLeavesTheAd) {
  Harness harness;
  harness.Prepare(true);
  harness.Send(PresentationChanged{.mode = PresentationMode::kFullscreen});
  harness.Send(AdBreakStarted{.owner = AdInputOwner::kUi});
  harness.ClearEffects();
  harness.Send(KeyboardInput{.intent = *KeyToIntent("Escape")});
  ASSERT_EQ(Count<RequestPresentation>(harness), 1U);
  EXPECT_EQ(LastOf<RequestPresentation>(harness)->mode,
            PresentationMode::kInline);
  EXPECT_TRUE(harness.Snapshot()->modes.ad_active);
}

TEST(AdMode, FocusedSkipControlRemainsKeyboardActivatable) {
  Harness harness;
  harness.Prepare(true);
  harness.Send(AdBreakStarted{.owner = AdInputOwner::kUi, .skippable = true});
  harness.Send(AdSkipAvailable{});
  harness.Send(FocusControl{.id = ControlId::kSkipAd});
  harness.ClearEffects();
  harness.Send(KeyboardInput{.intent = *KeyToIntent("Enter")});
  EXPECT_EQ(Count<SkipAdRequested>(harness), 1U);
}

TEST(AdMode, ProviderOwnedSkipIsNeverVisibleOrActivatable) {
  Harness harness;
  harness.Prepare(true);
  harness.Send(AdBreakStarted{.owner = AdInputOwner::kUi,
                              .skippable = true,
                              .provider_owns_skip = true});
  harness.Send(AdSkipAvailable{});
  EXPECT_FALSE(Find(*harness.Snapshot(), ControlId::kSkipAd)->visible);
  harness.ClearEffects();
  harness.Send(Activate{.id = ControlId::kSkipAd});
  harness.Send(SkipAd{});
  EXPECT_EQ(Count<SkipAdRequested>(harness), 0U);
}

TEST(AdMode, PlaybackEventsMoveThroughTheAdLifecycleStates) {
  Harness harness;
  harness.Send(AdBreakStarted{.owner = AdInputOwner::kUi});
  EXPECT_EQ(harness.Snapshot()->modes.ad_phase, AdPhase::kLoading);
  harness.Send(AdPlaybackStarted{});
  EXPECT_EQ(harness.Snapshot()->modes.ad_phase, AdPhase::kPlaying);
  harness.Send(AdPlaybackPaused{});
  EXPECT_EQ(harness.Snapshot()->modes.ad_phase, AdPhase::kPaused);
  harness.Send(AdBufferingStarted{});
  EXPECT_EQ(harness.Snapshot()->modes.ad_phase, AdPhase::kBuffering);
  harness.Send(AdBufferingEnded{});
  EXPECT_EQ(harness.Snapshot()->modes.ad_phase, AdPhase::kPlaying);
}

TEST(Focus, DirectionsWakeTheChromeAndMoveFocusOnTv) {
  Harness harness(TvConfig());
  harness.Prepare(true);
  harness.AdvanceMillis(3000);
  ASSERT_FALSE(ChromeShown(harness));
  harness.Send(Navigate{.direction = Direction::kRight});
  auto snapshot = harness.Snapshot();
  EXPECT_TRUE(snapshot->modes.chrome_visible);
  EXPECT_EQ(snapshot->focus.target, ControlId::kPlayPause);
  harness.Send(Navigate{.direction = Direction::kRight});
  EXPECT_EQ(harness.Snapshot()->focus.target, ControlId::kMute);
  harness.Send(Navigate{.direction = Direction::kRight});
  EXPECT_EQ(harness.Snapshot()->focus.target, ControlId::kVolume);
  harness.Send(Navigate{.direction = Direction::kRight});
  EXPECT_EQ(harness.Snapshot()->focus.target, ControlId::kFullscreen);
  harness.Send(Navigate{.direction = Direction::kRight});
  EXPECT_EQ(harness.Snapshot()->focus.target, ControlId::kFullscreen);
  harness.Send(Navigate{.direction = Direction::kUp});
  EXPECT_EQ(harness.Snapshot()->focus.target, ControlId::kSeekBar);
  harness.Send(Navigate{.direction = Direction::kDown});
  EXPECT_EQ(harness.Snapshot()->focus.target, ControlId::kPlayPause);
}

TEST(Focus, LiveBarDirectionKeepsTheTargetAndChangesItsPhysicalNeighbour) {
  UiConfig config = TvConfig();
  config.rtl = true;
  Harness harness(config);
  harness.Prepare(true);
  harness.Send(FocusControl{.id = ControlId::kPlayPause});
  harness.Send(Navigate{.direction = Direction::kLeft});
  const auto mirrored = harness.Snapshot();
  ASSERT_EQ(mirrored->focus.target, ControlId::kMute);
  EXPECT_TRUE(mirrored->modes.control_bar_rtl);

  config.mirror_control_bar = false;
  harness.Machine().SetConfig(config);
  const auto menus_only = harness.Snapshot();
  EXPECT_TRUE(menus_only->modes.rtl);
  EXPECT_FALSE(menus_only->modes.control_bar_rtl);
  EXPECT_GT(menus_only->focus.version, mirrored->focus.version);
  EXPECT_EQ(menus_only->focus.target, ControlId::kMute);
  harness.Send(Navigate{.direction = Direction::kLeft});
  EXPECT_EQ(harness.Snapshot()->focus.target, ControlId::kPlayPause);
}

TEST(Seeking, PhysicalArrowsFollowTheBarAndLogicalShortcutsKeepTheirMeaning) {
  for (const bool rtl : {false, true}) {
    for (const bool mirror : {false, true}) {
      UiConfig config;
      config.rtl = rtl;
      config.mirror_control_bar = mirror;
      Harness harness(config);
      harness.Prepare(true);
      const Direction forward =
          rtl && mirror ? Direction::kLeft : Direction::kRight;
      harness.Send(Navigate{.direction = forward});
      ASSERT_NE(LastOf<PlayerSeek>(harness), nullptr);
      EXPECT_EQ(LastOf<PlayerSeek>(harness)->position_us, 5'000'000);
      harness.Send(FocusControl{.id = ControlId::kSeekBar});
      harness.ClearEffects();
      harness.Send(Navigate{.direction = forward});
      ASSERT_NE(LastOf<PlayerSeek>(harness), nullptr);
      EXPECT_EQ(LastOf<PlayerSeek>(harness)->position_us, 10'000'000);
      harness.Send(*KeyToIntent("l"));
      EXPECT_EQ(LastOf<PlayerSeek>(harness)->position_us, 20'000'000);
    }
  }
}

TEST(Focus, SlidersConsumeTheirOwnAxis) {
  Harness harness(TvConfig());
  harness.Prepare(true);
  harness.Send(Navigate{.direction = Direction::kUp});
  harness.Send(Navigate{.direction = Direction::kUp});
  ASSERT_EQ(harness.Snapshot()->focus.target, ControlId::kSeekBar);
  harness.ClearEffects();
  harness.Send(Navigate{.direction = Direction::kRight});
  ASSERT_EQ(Count<PlayerSeek>(harness), 1U);
  EXPECT_EQ(LastOf<PlayerSeek>(harness)->position_us, 5'000'000);
  harness.Send(Navigate{.direction = Direction::kDown});
  harness.Send(Navigate{.direction = Direction::kRight});
  harness.Send(Navigate{.direction = Direction::kRight});
  ASSERT_EQ(harness.Snapshot()->focus.target, ControlId::kVolume);
  harness.ClearEffects();
  harness.Send(Navigate{.direction = Direction::kDown});
  ASSERT_EQ(Count<PlayerSetVolume>(harness), 1U);
  EXPECT_EQ(LastOf<PlayerSetVolume>(harness)->volume, 0.95);
  EXPECT_EQ(harness.Snapshot()->focus.target, ControlId::kVolume);
}

TEST(Focus, ReturnsToTheRestoreTargetWhenTheChromeReappears) {
  Harness harness(TvConfig());
  harness.Prepare(true);
  harness.Send(Navigate{.direction = Direction::kRight});
  harness.Send(Navigate{.direction = Direction::kRight});
  ASSERT_EQ(harness.Snapshot()->focus.target, ControlId::kMute);
  harness.AdvanceMillis(3000);
  auto snapshot = harness.Snapshot();
  EXPECT_FALSE(snapshot->focus.target.has_value());
  EXPECT_EQ(snapshot->focus.restore, ControlId::kMute);
  harness.Send(Navigate{.direction = Direction::kLeft});
  EXPECT_EQ(harness.Snapshot()->focus.target, ControlId::kMute);
}

TEST(Focus, APlatformFocusChangeIsAcceptedOnlyForFocusableControls) {
  Harness harness(TvConfig());
  harness.Prepare(true);
  harness.Send(Navigate{.direction = Direction::kRight});
  harness.Send(FocusControl{.id = ControlId::kFullscreen});
  EXPECT_EQ(harness.Snapshot()->focus.target, ControlId::kFullscreen);
  harness.Send(FocusControl{.id = ControlId::kSkipAd});
  EXPECT_EQ(harness.Snapshot()->focus.target, ControlId::kFullscreen);
}

TEST(Focus, ABecomingHiddenControlPassesFocusToItsNeighbour) {
  Harness harness(TvConfig());
  harness.Send(RegisterControl{.name = "cast",
                               .label_key = "app.cast",
                               .icon_token = "app.icon_cast",
                               .slot = Slot::kTrailing});
  harness.Prepare(true);
  harness.Send(Navigate{.direction = Direction::kRight});
  harness.Send(FocusControl{.id = ControlId::kFirstCustom});
  ASSERT_EQ(harness.Snapshot()->focus.target, ControlId::kFirstCustom);
  harness.Send(UpdateControl{.name = "cast",
                             .visible = false,
                             .enabled = std::nullopt,
                             .pressed = std::nullopt});
  EXPECT_EQ(harness.Snapshot()->focus.target, ControlId::kFullscreen);
}

TEST(CustomControls, ABuiltInNameIsNotRegistered) {
  Harness harness;
  for (const std::string_view name :
       {"seek_bar", "play_pause", "mute", "volume", "settings", "fullscreen",
        "skip_ad", "live", "ad_learn_more"}) {
    EXPECT_TRUE(IsBuiltInControlName(name)) << name;
    harness.Send(RegisterControl{.name = std::string(name),
                                 .label_key = "app.label",
                                 .icon_token = "app.icon",
                                 .slot = Slot::kTrailing});
  }
  EXPECT_FALSE(IsBuiltInControlName("cast"));
  EXPECT_FALSE(IsBuiltInControlName(""));
  harness.Prepare(true);
  const auto snapshot = harness.Snapshot();
  EXPECT_EQ(Find(*snapshot, ControlId::kFirstCustom), nullptr);
  EXPECT_EQ(snapshot->controls.controls.size(), 10U);
}

TEST(CustomControls, RegistrationStopsAtTheLimit) {
  Harness harness;
  for (std::size_t index = 0; index <= kMaxCustomControls; ++index) {
    harness.Send(RegisterControl{.name = "app_" + std::to_string(index),
                                 .label_key = "app.label",
                                 .icon_token = "app.icon",
                                 .slot = Slot::kTrailing});
  }
  harness.Prepare(true);
  const auto snapshot = harness.Snapshot();
  EXPECT_EQ(snapshot->controls.controls.size(), 10U + kMaxCustomControls);
  const auto last = static_cast<ControlId>(
      static_cast<std::uint16_t>(ControlId::kFirstCustom) + kMaxCustomControls -
      1U);
  const ControlView* final_control = Find(*snapshot, last);
  ASSERT_NE(final_control, nullptr);
  EXPECT_EQ(final_control->name,
            "app_" + std::to_string(kMaxCustomControls - 1U));
  const auto beyond = static_cast<ControlId>(
      static_cast<std::uint16_t>(ControlId::kFirstCustom) + kMaxCustomControls);
  EXPECT_EQ(Find(*snapshot, beyond), nullptr);
}

TEST(CustomControls, JoinTheModelAndEmitCustomActions) {
  Harness harness;
  harness.Send(RegisterControl{.name = "cast",
                               .label_key = "app.cast",
                               .icon_token = "app.icon_cast",
                               .slot = Slot::kLeading});
  harness.Send(RegisterControl{.name = "cast",
                               .label_key = "app.other",
                               .icon_token = "x",
                               .slot = Slot::kLeading});
  harness.Prepare(true);
  const auto snapshot = harness.Snapshot();
  const ControlView* cast = Find(*snapshot, ControlId::kFirstCustom);
  ASSERT_NE(cast, nullptr);
  EXPECT_EQ(cast->kind, ControlKind::kCustom);
  EXPECT_EQ(cast->label_key, "app.cast");
  EXPECT_TRUE(cast->focusable);
  EXPECT_EQ(snapshot->controls.controls.size(), 11U);
  harness.Send(Activate{.id = ControlId::kFirstCustom});
  ASSERT_EQ(Count<CustomAction>(harness), 1U);
  EXPECT_EQ(LastOf<CustomAction>(harness)->name, "cast");
  harness.Send(UpdateControl{.name = "cast",
                             .visible = std::nullopt,
                             .enabled = false,
                             .pressed = true});
  const ControlView* updated =
      Find(*harness.Snapshot(), ControlId::kFirstCustom);
  EXPECT_FALSE(updated->enabled);
  EXPECT_EQ(updated->pressed, std::optional<bool>(true));
  harness.Send(Activate{.id = ControlId::kFirstCustom});
  EXPECT_EQ(Count<CustomAction>(harness), 1U);
}

TEST(Settings, HiddenControlsLeaveTheModelAndOrderIsApplied) {
  UiConfig config;
  config.hidden_controls = {"mute"};
  config.control_order = {"volume", "play_pause"};
  Harness harness(config);
  harness.Prepare(true);
  std::vector<std::string> leading;
  for (const ControlView& control : harness.Snapshot()->controls.controls) {
    if (control.slot == Slot::kLeading) {
      leading.push_back(control.name);
    }
  }
  EXPECT_EQ(leading, (std::vector<std::string>{"volume", "play_pause", "live",
                                               "ad_learn_more"}));
  harness.ClearEffects();
  harness.Send(Activate{.id = ControlId::kMute});
  EXPECT_TRUE(harness.Effects().empty());
}

TEST(Keyboard, TheMapIsDataSharedByRenderers) {
  const auto toggle = KeyToIntent("Space");
  ASSERT_TRUE(toggle.has_value());
  EXPECT_TRUE(std::holds_alternative<TogglePlay>(*toggle));
  EXPECT_TRUE(std::holds_alternative<TogglePlay>(*KeyToIntent("k")));
  EXPECT_TRUE(std::holds_alternative<ToggleMute>(*KeyToIntent("m")));
  EXPECT_TRUE(std::holds_alternative<ToggleFullscreen>(*KeyToIntent("f")));
  EXPECT_TRUE(std::holds_alternative<ToggleCaptions>(*KeyToIntent("c")));
  EXPECT_FALSE(KeyToIntent("x").has_value());
  std::set<std::string_view> keys;
  for (const KeyBinding& binding : kKeyboardMap) {
    keys.insert(binding.key);
  }
  EXPECT_EQ(keys.size(), kKeyboardMap.size());
}

TEST(Keyboard, DesktopArrowsSeekAndChangeTheVolume) {
  Harness harness;
  harness.Prepare(true);
  harness.ClearEffects();
  harness.Send(*KeyToIntent("ArrowRight"));
  ASSERT_EQ(Count<PlayerSeek>(harness), 1U);
  EXPECT_EQ(LastOf<PlayerSeek>(harness)->position_us, 5'000'000);
  harness.Send(*KeyToIntent("j"));
  EXPECT_EQ(LastOf<PlayerSeek>(harness)->position_us, 0);
  harness.Send(*KeyToIntent("ArrowDown"));
  ASSERT_EQ(Count<PlayerSetVolume>(harness), 1U);
  EXPECT_EQ(LastOf<PlayerSetVolume>(harness)->volume, 0.95);
  harness.Send(*KeyToIntent("ArrowUp"));
  EXPECT_EQ(LastOf<PlayerSetVolume>(harness)->volume, 1.0);
  harness.Send(*KeyToIntent("Space"));
  EXPECT_EQ(Count<PlayerPause>(harness), 1U);
}

TEST(Keyboard, ToggleCaptionsAsksThePlayerWithoutChangingTheMedia) {
  Harness harness;
  harness.Prepare(true);
  harness.ClearEffects();
  const bool paused = harness.State().media.paused;
  harness.Send(ToggleCaptions{});
  EXPECT_EQ(Count<PlayerToggleCaptions>(harness), 1U);
  EXPECT_EQ(harness.State().media.paused, paused);
  harness.Send(*KeyToIntent("c"));
  EXPECT_EQ(Count<PlayerToggleCaptions>(harness), 2U);
}

TEST(Keyboard, ToggleCaptionsIsIgnoredWhileInPictureInPicture) {
  Harness harness;
  harness.Prepare(true);
  harness.Send(
      PresentationChanged{.mode = PresentationMode::kPictureInPicture});
  harness.ClearEffects();
  harness.Send(ToggleCaptions{});
  EXPECT_EQ(Count<PlayerToggleCaptions>(harness), 0U);
}

TEST(Keyboard, UnmutingByVolumeUnmutes) {
  Harness harness;
  harness.Prepare(true);
  harness.Send(ToggleMute{});
  EXPECT_TRUE(harness.State().media.muted);
  harness.Send(SetVolume{.volume = 0.5});
  EXPECT_FALSE(harness.State().media.muted);
  EXPECT_EQ(LastOf<PlayerSetMuted>(harness)->muted, false);
}

TEST(Presentation, FullscreenIsRequestedAndConfirmedByTheEngine) {
  Harness harness;
  harness.Prepare(true);
  harness.Send(ToggleFullscreen{});
  ASSERT_EQ(Count<RequestPresentation>(harness), 1U);
  EXPECT_EQ(LastOf<RequestPresentation>(harness)->mode,
            PresentationMode::kFullscreen);
  EXPECT_EQ(harness.Snapshot()->modes.presentation, PresentationMode::kInline);
  harness.Send(PresentationChanged{.mode = PresentationMode::kFullscreen});
  const auto snapshot = harness.Snapshot();
  EXPECT_EQ(Find(*snapshot, ControlId::kFullscreen)->pressed,
            std::optional<bool>(true));
  harness.Send(ToggleFullscreen{});
  EXPECT_EQ(LastOf<RequestPresentation>(harness)->mode,
            PresentationMode::kInline);
}

void EnterPictureInPicture(Harness& harness) {
  harness.Send(
      PresentationChanged{.mode = PresentationMode::kPictureInPicture});
}

std::size_t PipRequests(const Harness& harness) {
  std::size_t count = 0;
  for (const SequencedEffect& sequenced : harness.Effects()) {
    const auto* request = std::get_if<RequestPresentation>(&sequenced.effect);
    if (request != nullptr &&
        request->mode == PresentationMode::kPictureInPicture) {
      ++count;
    }
  }
  return count;
}

class PipFromMode : public testing::TestWithParam<PresentationMode> {};

TEST_P(PipFromMode, ExitRestoresTheExactPreviousMode) {
  Harness harness;
  harness.Prepare(true);
  harness.Send(PresentationChanged{.mode = GetParam()});
  EnterPictureInPicture(harness);
  EXPECT_EQ(harness.Snapshot()->modes.pip_restore, GetParam());
  harness.ClearEffects();
  harness.Send(TogglePip{});
  ASSERT_EQ(Count<RequestPresentation>(harness), 1U);
  EXPECT_EQ(LastOf<RequestPresentation>(harness)->mode, GetParam());
  harness.Send(PresentationChanged{.mode = GetParam()});
  EXPECT_EQ(harness.Snapshot()->modes.presentation, GetParam());
  EXPECT_EQ(Count<RequestPresentation>(harness), 1U);
}

TEST_P(PipFromMode, ANativeExitToInlineStillRestoresThePreviousMode) {
  Harness harness;
  harness.Prepare(true);
  harness.Send(PresentationChanged{.mode = GetParam()});
  EnterPictureInPicture(harness);
  harness.ClearEffects();
  harness.Send(PresentationChanged{.mode = PresentationMode::kInline});
  EXPECT_EQ(harness.Snapshot()->modes.presentation, GetParam());
  EXPECT_EQ(Count<RequestPresentation>(harness),
            GetParam() == PresentationMode::kFullscreen ? 1U : 0U);
  EXPECT_TRUE(CheckInvariants(harness.State(), UiConfig{}).empty());
}

INSTANTIATE_TEST_SUITE_P(Modes, PipFromMode,
                         testing::Values(PresentationMode::kInline,
                                         PresentationMode::kFullscreen));

TEST(Pip, EntryIsRequestedAndConfirmedByTheEngine) {
  Harness harness;
  harness.Prepare(true);
  harness.Send(EnterPip{});
  ASSERT_EQ(PipRequests(harness), 1U);
  EXPECT_EQ(harness.Snapshot()->modes.presentation, PresentationMode::kInline);
  EnterPictureInPicture(harness);
  EXPECT_EQ(harness.Snapshot()->modes.presentation,
            PresentationMode::kPictureInPicture);
}

bool PipShown(Harness& harness) {
  const std::shared_ptr<const ViewModel> snapshot = harness.Snapshot();
  const ControlView* pip = Find(*snapshot, ControlId::kPictureInPicture);
  return pip != nullptr && pip->visible;
}

void OfferPictureInPicture(Harness& harness, bool available = true) {
  harness.Send(PresentationAvailabilityChanged{
      .mode = PresentationMode::kPictureInPicture, .available = available});
}

TEST(PipControl, ShowsOnlyWhileTheHostSaysItIsAvailable) {
  Harness harness;
  harness.Prepare(true);
  EXPECT_FALSE(PipShown(harness));
  OfferPictureInPicture(harness);
  EXPECT_TRUE(PipShown(harness));
  const std::shared_ptr<const ViewModel> snapshot = harness.Snapshot();
  const ControlView* pip = Find(*snapshot, ControlId::kPictureInPicture);
  ASSERT_NE(pip, nullptr);
  EXPECT_EQ(pip->name, "pip");
  EXPECT_EQ(pip->label_key, "control.pip");
  EXPECT_EQ(pip->icon_token, "icon.pip");
  EXPECT_EQ(pip->slot, Slot::kTrailing);
  EXPECT_TRUE(pip->enabled);
  EXPECT_TRUE(pip->focusable);
  EXPECT_EQ(pip->pressed, false);
  OfferPictureInPicture(harness, false);
  EXPECT_FALSE(PipShown(harness));
}

TEST(PipControl, StaysHiddenWhenTheSettingIsOff) {
  UiConfig config;
  config.pip_enabled = false;
  Harness harness(config);
  harness.Prepare(true);
  OfferPictureInPicture(harness);
  EXPECT_FALSE(PipShown(harness));
  harness.SetConfig(UiConfig{});
  OfferPictureInPicture(harness);
  EXPECT_TRUE(PipShown(harness));
}

TEST(PipControl, ActivatingRequestsPictureInPicture) {
  Harness harness;
  harness.Prepare(true);
  OfferPictureInPicture(harness);
  harness.ClearEffects();
  harness.Send(Activate{.id = ControlId::kPictureInPicture});
  ASSERT_EQ(PipRequests(harness), 1U);
  EnterPictureInPicture(harness);
  EXPECT_EQ(harness.Snapshot()->modes.presentation,
            PresentationMode::kPictureInPicture);
}

TEST(PipControl, ActivatingDoesNothingWhileTheControlIsHidden) {
  Harness harness;
  harness.Prepare(true);
  harness.ClearEffects();
  harness.Send(Activate{.id = ControlId::kPictureInPicture});
  EXPECT_EQ(PipRequests(harness), 0U);
}

TEST(PipControl, IsDisabledBeforePlaybackIsAvailable) {
  Harness harness;
  OfferPictureInPicture(harness);
  const std::shared_ptr<const ViewModel> snapshot = harness.Snapshot();
  const ControlView* pip = Find(*snapshot, ControlId::kPictureInPicture);
  ASSERT_NE(pip, nullptr);
  EXPECT_FALSE(pip->enabled);
  harness.Send(Activate{.id = ControlId::kPictureInPicture});
  EXPECT_EQ(PipRequests(harness), 0U);
}

TEST(PipControl, HidesDuringAnAdBreak) {
  Harness harness;
  harness.Prepare(true);
  OfferPictureInPicture(harness);
  harness.Send(AdBreakStarted{.owner = AdInputOwner::kUi, .skippable = false});
  EXPECT_FALSE(PipShown(harness));
  harness.Send(AdBreakEnded{});
  EXPECT_TRUE(PipShown(harness));
}

TEST(PipControl, AvailabilityOutlivesTheSource) {
  Harness harness;
  OfferPictureInPicture(harness);
  harness.Send(SourceCleared{});
  harness.Send(LoadStarted{});
  harness.Prepare(true);
  EXPECT_TRUE(PipShown(harness));
}

bool FullscreenShown(Harness& harness) {
  const std::shared_ptr<const ViewModel> snapshot = harness.Snapshot();
  const ControlView* fullscreen = Find(*snapshot, ControlId::kFullscreen);
  return fullscreen != nullptr && fullscreen->visible && fullscreen->enabled;
}

void OfferFullscreen(Harness& harness, bool available) {
  harness.Send(PresentationAvailabilityChanged{
      .mode = PresentationMode::kFullscreen, .available = available});
}

TEST(FullscreenControl, ShowsUntilTheHostSaysFullscreenIsUnavailable) {
  Harness harness;
  harness.Prepare(true);
  EXPECT_TRUE(FullscreenShown(harness));
  OfferFullscreen(harness, false);
  EXPECT_FALSE(FullscreenShown(harness));
  harness.ClearEffects();
  harness.Send(Activate{.id = ControlId::kFullscreen});
  EXPECT_EQ(Count<RequestPresentation>(harness), 0U);
  OfferFullscreen(harness, true);
  EXPECT_TRUE(FullscreenShown(harness));
}

TEST(FullscreenControl, StaysWhileInFullscreenSoItCanBeLeft) {
  Harness harness;
  harness.Prepare(true);
  harness.Send(PresentationChanged{.mode = PresentationMode::kFullscreen});
  OfferFullscreen(harness, false);
  EXPECT_TRUE(FullscreenShown(harness));
  harness.ClearEffects();
  harness.Send(Activate{.id = ControlId::kFullscreen});
  ASSERT_EQ(Count<RequestPresentation>(harness), 1U);
  EXPECT_EQ(LastOf<RequestPresentation>(harness)->mode,
            PresentationMode::kInline);
  harness.Send(PresentationChanged{.mode = PresentationMode::kInline});
  EXPECT_FALSE(FullscreenShown(harness));
}

TEST(PresentationAvailability, OneModeDoesNotChangeTheOther) {
  Harness harness;
  harness.Prepare(true);
  OfferFullscreen(harness, false);
  EXPECT_FALSE(PipShown(harness));
  OfferPictureInPicture(harness);
  EXPECT_FALSE(FullscreenShown(harness));
  EXPECT_TRUE(PipShown(harness));
  harness.Send(PresentationAvailabilityChanged{
      .mode = PresentationMode::kInline, .available = false});
  EXPECT_FALSE(FullscreenShown(harness));
  EXPECT_TRUE(PipShown(harness));
}

TEST(Pip, NothingIsRequestedWithoutPlayback) {
  Harness harness;
  harness.Send(EnterPip{});
  harness.Send(TogglePip{});
  EXPECT_EQ(PipRequests(harness), 0U);
  EXPECT_FALSE(Is<pip_request::Held>(harness.State().pip_request));
}

TEST(Pip, SuspendsAndRestoresChromeMenuAndFocus) {
  Harness harness;
  harness.Send(SetMenu{.root = SampleMenu()});
  harness.Prepare(true);
  harness.Send(FocusControl{.id = ControlId::kMute});
  harness.Send(Activate{.id = ControlId::kSettings});
  ASSERT_TRUE(MenuIsOpen(harness.State()));
  EnterPictureInPicture(harness);
  auto snapshot = harness.Snapshot();
  EXPECT_FALSE(snapshot->modes.chrome_visible);
  EXPECT_TRUE(snapshot->modes.suspended);
  EXPECT_FALSE(snapshot->menu.open);
  EXPECT_FALSE(snapshot->focus.target.has_value());
  for (const ControlView& control : snapshot->controls.controls) {
    EXPECT_FALSE(control.visible);
    EXPECT_FALSE(control.focusable);
  }
  harness.Send(PresentationChanged{.mode = PresentationMode::kInline});
  snapshot = harness.Snapshot();
  EXPECT_TRUE(snapshot->modes.chrome_visible);
  EXPECT_FALSE(snapshot->modes.suspended);
  EXPECT_TRUE(snapshot->menu.open);
  EXPECT_EQ(snapshot->focus.target, std::optional<ControlId>(ControlId::kMute));
}

TEST(Pip, UiInputIsDroppedWhileSuspended) {
  Harness harness;
  harness.Send(SetMenu{.root = SampleMenu()});
  harness.Prepare(true);
  EnterPictureInPicture(harness);
  harness.ClearEffects();
  harness.Send(OpenMenu{});
  harness.Send(ShowControls{});
  harness.Send(ToggleControls{});
  harness.Send(FocusChrome{});
  harness.Send(ScrubBegin{.fraction = 0.5});
  harness.Send(ToggleFullscreen{});
  harness.Send(Activate{.id = ControlId::kMute});
  EXPECT_TRUE(harness.Effects().empty());
  EXPECT_FALSE(harness.Snapshot()->modes.chrome_visible);
  EXPECT_FALSE(harness.Snapshot()->menu.open);
  harness.Send(TogglePlay{});
  EXPECT_EQ(Count<PlayerPause>(harness), 1U);
}

TEST(Pip, CaptionMirroringFollowsTheSetting) {
  UiConfig config;
  config.pip_mirror_captions = false;
  Harness harness(config);
  harness.Prepare(true);
  EnterPictureInPicture(harness);
  harness.Send(PresentationChanged{.mode = PresentationMode::kInline});
  EXPECT_EQ(Count<SetCaptionMirroring>(harness), 0U);

  Harness mirrored;
  mirrored.Prepare(true);
  EnterPictureInPicture(mirrored);
  ASSERT_EQ(Count<SetCaptionMirroring>(mirrored), 1U);
  EXPECT_TRUE(LastOf<SetCaptionMirroring>(mirrored)->enabled);
  mirrored.Send(PresentationChanged{.mode = PresentationMode::kInline});
  ASSERT_EQ(Count<SetCaptionMirroring>(mirrored), 2U);
  EXPECT_FALSE(LastOf<SetCaptionMirroring>(mirrored)->enabled);
}

TEST(Pip, ARequestInAnAdBreakIsHeldAndEnteredWhenTheBreakEnds) {
  Harness harness;
  harness.Prepare(true);
  harness.Send(AdBreakStarted{.owner = AdInputOwner::kUi, .skippable = false});
  harness.Send(EnterPip{});
  EXPECT_EQ(PipRequests(harness), 0U);
  EXPECT_TRUE(harness.Snapshot()->modes.pip_held);
  harness.Send(AdBreakEnded{});
  EXPECT_EQ(PipRequests(harness), 1U);
  EXPECT_FALSE(harness.Snapshot()->modes.pip_held);
}

TEST(Pip, AHeldRequestSurvivesAProviderOwnedBreak) {
  Harness harness;
  harness.Prepare(true);
  harness.Send(
      AdBreakStarted{.owner = AdInputOwner::kProvider, .skippable = false});
  harness.Send(EnterPip{});
  EXPECT_TRUE(harness.Snapshot()->modes.pip_held);
  harness.Send(AdBreakEnded{});
  EXPECT_EQ(PipRequests(harness), 1U);
}

TEST(Pip, ACancelledHeldRequestIsDropped) {
  for (const Intent& cancel :
       {Intent{CancelPip{}}, Intent{ExitPip{}}, Intent{TogglePip{}}}) {
    Harness harness;
    harness.Prepare(true);
    harness.Send(
        AdBreakStarted{.owner = AdInputOwner::kUi, .skippable = false});
    harness.Send(EnterPip{});
    harness.Send(cancel);
    EXPECT_FALSE(harness.Snapshot()->modes.pip_held);
    harness.Send(AdBreakEnded{});
    EXPECT_EQ(PipRequests(harness), 0U);
  }
}

TEST(Pip, AHeldRequestIsDroppedWhenPlaybackFails) {
  Harness harness;
  harness.Prepare(true);
  harness.Send(AdBreakStarted{.owner = AdInputOwner::kUi, .skippable = false});
  harness.Send(EnterPip{});
  harness.Send(PlaybackFailed{.code = base::ErrorCode::kNetworkTimeout});
  EXPECT_FALSE(harness.Snapshot()->modes.pip_held);
  harness.Send(AdBreakEnded{});
  EXPECT_EQ(PipRequests(harness), 0U);
}

TEST(Pip, BackgroundingEntersOnlyWhenAutoEnterIsOnAndMediaPlays) {
  Harness off;
  off.Prepare(true);
  off.Send(AppBackgrounded{});
  EXPECT_EQ(PipRequests(off), 0U);

  UiConfig config;
  config.pip_auto_enter = true;
  Harness paused(config);
  paused.Prepare(false);
  paused.Send(AppBackgrounded{});
  EXPECT_EQ(PipRequests(paused), 0U);

  Harness on(config);
  on.Prepare(true);
  on.Send(AppBackgrounded{});
  EXPECT_EQ(PipRequests(on), 1U);
}

TEST(Pip, AnAutomaticHeldRequestIsDroppedOnForegroundButAManualOneIsNot) {
  UiConfig config;
  config.pip_auto_enter = true;
  Harness automatic(config);
  automatic.Prepare(true);
  automatic.Send(
      AdBreakStarted{.owner = AdInputOwner::kUi, .skippable = false});
  automatic.Send(AppBackgrounded{});
  EXPECT_TRUE(automatic.Snapshot()->modes.pip_held);
  automatic.Send(AppForegrounded{});
  EXPECT_FALSE(automatic.Snapshot()->modes.pip_held);

  Harness manual(config);
  manual.Prepare(true);
  manual.Send(AdBreakStarted{.owner = AdInputOwner::kUi, .skippable = false});
  manual.Send(AppBackgrounded{});
  manual.Send(EnterPip{});
  manual.Send(AppForegrounded{});
  EXPECT_TRUE(manual.Snapshot()->modes.pip_held);
  manual.Send(AdBreakEnded{});
  EXPECT_EQ(PipRequests(manual), 1U);
}

TEST(Pip, ARequestIsNeverMadeWhileInAnAdBreak) {
  UiConfig config;
  config.pip_auto_enter = true;
  Harness harness(config);
  harness.Prepare(true);
  harness.Send(AdBreakStarted{.owner = AdInputOwner::kUi, .skippable = true});
  harness.Send(EnterPip{});
  harness.Send(TogglePip{});
  harness.Send(TogglePip{});
  harness.Send(AppBackgrounded{});
  EXPECT_EQ(PipRequests(harness), 0U);
}

TEST(Invariants, HoldForTheInitialState) {
  EXPECT_TRUE(CheckInvariants(InitialState(), UiConfig{}).empty());
}

}
}
