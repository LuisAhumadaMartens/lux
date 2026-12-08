#include "umbra/ui/driver.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "absl/time/time.h"
#include "fake_ui_player.h"
#include "gtest/gtest.h"
#include "umbra/base/error_catalogue.h"
#include "umbra/base/test_support/fake_tick_clock.h"
#include "umbra/base/time_ticks.h"
#include "umbra/ui/effect.h"
#include "umbra/ui/input.h"
#include "umbra/ui/reduce.h"
#include "umbra/ui/state.h"
#include "umbra/ui/types.h"
#include "umbra/ui/ui_player.h"
#include "umbra/ui/view_model.h"

namespace umbra::ui {
namespace {

class UiDriverTest : public testing::Test {
 protected:
  struct Task {
    Micros due_us = 0;
    std::function<void()> run;
  };

  UiDriver::Options Options() {
    UiDriver::Options options;
    options.post_delayed_task = [this](std::function<void()> task,
                                       Micros delay_us) {
      tasks_.push_back({.due_us = Now() + delay_us, .run = std::move(task)});
    };
    options.request_frame = [this] { ++frames_requested_; };
    return options;
  }

  void Create() { Create(Options()); }
  void Create(UiDriver::Options options) {
    driver_ = std::make_unique<UiDriver>(clock_, player_, std::move(options));
  }

  [[nodiscard]] Micros Now() const {
    return absl::ToInt64Microseconds(clock_.NowTicks().SinceOrigin());
  }

  void AdvanceMillis(int millis) {
    const Micros target = Now() + (static_cast<Micros>(millis) * 1000);
    for (;;) {
      const auto due = std::ranges::min_element(
          tasks_, [](const Task& lhs, const Task& rhs) {
            return lhs.due_us < rhs.due_us;
          });
      if (due == tasks_.end() || due->due_us > target) {
        break;
      }
      const Task task = std::move(*due);
      tasks_.erase(due);
      clock_.SetNowTicks(base::TimeTicks::FromSinceOrigin(
          absl::Microseconds(std::max(task.due_us, Now()))));
      task.run();
    }
    clock_.SetNowTicks(
        base::TimeTicks::FromSinceOrigin(absl::Microseconds(target)));
  }

  void Load() {
    player_.sample.has_source = true;
    player_.sample.duration_known = true;
    player_.sample.duration_us = 600'000'000;
    player_.Emit(PlayerSignal::kLoadStart);
    player_.sample.can_play = true;
    player_.Emit(PlayerSignal::kCanPlay);
  }

  void StartPlaying() {
    Load();
    driver_->Dispatch(Intent{TogglePlay{}});
    player_.sample.paused = false;
    player_.Emit(PlayerSignal::kPlaying);
  }

  [[nodiscard]] PlaybackPhase Phase() {
    return driver_->TakeSnapshot()->modes.phase;
  }

  [[nodiscard]] std::vector<Effect> DrainHostEffects() {
    std::vector<Effect> effects;
    while (const SequencedEffect* effect = driver_->PeekHostEffect()) {
      effects.push_back(effect->effect);
      driver_->PopHostEffect();
    }
    return effects;
  }

  void TwoAudioThreeQualities() {
    player_.tracks.audio = {
        {.id = "en", .label = "English", .language = "en", .selected = true},
        {.id = "es", .label = "", .language = "es", .selected = false}};
    player_.tracks.quality = {
        {.id = "low", .label = "", .height = 360, .bitrate_bps = 800'000},
        {.id = "mid", .label = "", .height = 720, .bitrate_bps = 2'500'000},
        {.id = "high", .label = "", .height = 1080, .bitrate_bps = 6'000'000}};
  }

  void ThreeTextTracks() {
    player_.tracks.text = {{.id = "en",
                            .label = "English",
                            .language = "en",
                            .kind = TextOptionKind::kSubtitles,
                            .showing = false},
                           {.id = "fr",
                            .label = "",
                            .language = "fr",
                            .kind = TextOptionKind::kCaptions,
                            .showing = false},
                           {.id = "de",
                            .label = "",
                            .language = "de",
                            .kind = TextOptionKind::kSubtitles,
                            .showing = false}};
  }

  void PickMenuItem(std::uint32_t submenu, std::uint32_t item) {
    driver_->Dispatch(Intent{Activate{.id = ControlId::kSettings}});
    driver_->Dispatch(Intent{MenuPick{.index = submenu}});
    driver_->Dispatch(Intent{MenuPick{.index = item}});
  }

  base::FakeTickClock clock_;
  FakeUiPlayer player_;
  std::vector<Task> tasks_;
  int frames_requested_ = 0;
  std::unique_ptr<UiDriver> driver_;
};

TEST_F(UiDriverTest, AttachesToAnIdlePlayer) {
  Create();
  EXPECT_TRUE(player_.Observed());
  EXPECT_EQ(Phase(), PlaybackPhase::kIdle);
  EXPECT_TRUE(player_.calls.empty());
}

TEST_F(UiDriverTest, AttachReproducesALoadedPausedPlayer) {
  player_.sample.has_source = true;
  player_.sample.can_play = true;
  player_.sample.duration_known = true;
  player_.sample.duration_us = 90'000'000;
  player_.sample.position_us = 30'000'000;
  player_.sample.volume = 0.4;
  player_.sample.muted = true;
  player_.sample.buffered = {{.start_us = 0, .end_us = 45'000'000}};
  Create();
  const auto snapshot = driver_->TakeSnapshot();
  EXPECT_EQ(snapshot->modes.phase, PlaybackPhase::kPaused);
  EXPECT_EQ(snapshot->seek_bar.duration_us, 90'000'000);
  EXPECT_TRUE(snapshot->seek_bar.duration_known);
  EXPECT_EQ(snapshot->seek_bar.playhead.position_us, 30'000'000);
  ASSERT_EQ(snapshot->seek_bar.buffered.size(), 1U);
  EXPECT_EQ(snapshot->seek_bar.buffered.front().end_us, 45'000'000);
  EXPECT_DOUBLE_EQ(driver_->State().media.volume, 0.4);
  EXPECT_TRUE(driver_->State().media.muted);
  EXPECT_TRUE(player_.calls.empty());
}

TEST_F(UiDriverTest, AttachReproducesAPlayingPlayer) {
  player_.sample.has_source = true;
  player_.sample.can_play = true;
  player_.sample.paused = false;
  player_.sample.duration_known = true;
  player_.sample.duration_us = 90'000'000;
  Create();
  EXPECT_EQ(Phase(), PlaybackPhase::kPlaying);
  EXPECT_FALSE(driver_->State().media.paused);
}

TEST_F(UiDriverTest, AttachReproducesALoadingPlayer) {
  player_.sample.has_source = true;
  Create();
  EXPECT_EQ(Phase(), PlaybackPhase::kLoading);
}

TEST_F(UiDriverTest, AttachReproducesAnEndedPlayer) {
  player_.sample.has_source = true;
  player_.sample.can_play = true;
  player_.sample.ended = true;
  player_.sample.duration_known = true;
  player_.sample.duration_us = 90'000'000;
  player_.sample.position_us = 90'000'000;
  Create();
  EXPECT_EQ(Phase(), PlaybackPhase::kEnded);
}

TEST_F(UiDriverTest, AttachReproducesAFailedPlayer) {
  player_.sample.has_source = true;
  player_.sample.error = base::ErrorCode::kPlayerInternal;
  Create();
  const auto snapshot = driver_->TakeSnapshot();
  EXPECT_EQ(snapshot->modes.phase, PlaybackPhase::kError);
  ASSERT_TRUE(snapshot->modes.error.has_value());
  EXPECT_EQ(snapshot->modes.error->code, base::ErrorCode::kPlayerInternal);
}

TEST_F(UiDriverTest, LiveDurationIsReportedAsLive) {
  player_.sample.has_source = true;
  player_.sample.duration_known = true;
  player_.sample.live = true;
  player_.sample.seekable =
      TimeRange{.start_us = 10'000'000, .end_us = 70'000'000};
  Create();
  const auto snapshot = driver_->TakeSnapshot();
  EXPECT_TRUE(snapshot->seek_bar.live);
  EXPECT_EQ(snapshot->seek_bar.window_start_us, 10'000'000);
  EXPECT_EQ(snapshot->seek_bar.window_end_us, 70'000'000);
}

TEST_F(UiDriverTest, PlayerSignalsMoveThePlaybackPhase) {
  Create();
  player_.sample.has_source = true;
  player_.Emit(PlayerSignal::kLoadStart);
  EXPECT_EQ(Phase(), PlaybackPhase::kLoading);
  player_.sample.duration_known = true;
  player_.sample.duration_us = 60'000'000;
  player_.Emit(PlayerSignal::kDurationChange);
  EXPECT_EQ(driver_->TakeSnapshot()->seek_bar.duration_us, 60'000'000);
  player_.sample.can_play = true;
  player_.Emit(PlayerSignal::kCanPlay);
  EXPECT_EQ(Phase(), PlaybackPhase::kPaused);
  player_.sample.paused = false;
  player_.Emit(PlayerSignal::kPlaying);
  EXPECT_EQ(Phase(), PlaybackPhase::kPlaying);
  player_.Emit(PlayerSignal::kWaiting);
  EXPECT_EQ(Phase(), PlaybackPhase::kBuffering);
  player_.Emit(PlayerSignal::kPlaying);
  EXPECT_EQ(Phase(), PlaybackPhase::kPlaying);
  player_.sample.paused = true;
  player_.Emit(PlayerSignal::kPause);
  EXPECT_EQ(Phase(), PlaybackPhase::kPaused);
  player_.sample.ended = true;
  player_.Emit(PlayerSignal::kEnded);
  EXPECT_EQ(Phase(), PlaybackPhase::kEnded);
  player_.sample = PlayerSample{};
  player_.Emit(PlayerSignal::kEmptied);
  EXPECT_EQ(Phase(), PlaybackPhase::kIdle);
}

TEST_F(UiDriverTest, ErrorSignalCarriesTheCatalogueCode) {
  Create();
  Load();
  player_.sample.error = base::ErrorCode::kPlayerInternal;
  player_.Emit(PlayerSignal::kError);
  const auto snapshot = driver_->TakeSnapshot();
  EXPECT_EQ(snapshot->modes.phase, PlaybackPhase::kError);
  ASSERT_TRUE(snapshot->modes.error.has_value());
  EXPECT_EQ(snapshot->modes.error->code, base::ErrorCode::kPlayerInternal);
}

TEST_F(UiDriverTest, SeekSignalsHoldAndThenMoveThePlayhead) {
  Create();
  Load();
  player_.sample.seeking = true;
  player_.Emit(PlayerSignal::kSeeking);
  EXPECT_TRUE(driver_->State().media.seeking);
  player_.sample.position_us = 5'000'000;
  player_.Emit(PlayerSignal::kTimeUpdate);
  EXPECT_EQ(driver_->State().media.playhead.position_us, 0);
  player_.sample.seeking = false;
  player_.sample.position_us = 120'000'000;
  player_.Emit(PlayerSignal::kSeeked);
  EXPECT_FALSE(driver_->State().media.seeking);
  EXPECT_EQ(driver_->State().media.playhead.position_us, 120'000'000);
}

TEST_F(UiDriverTest, TimeUpdateCorrectsThePlayheadAndRefreshesRanges) {
  Create();
  StartPlaying();
  AdvanceMillis(1000);
  player_.sample.position_us = 42'000'000;
  player_.sample.buffered = {{.start_us = 0, .end_us = 80'000'000}};
  player_.Emit(PlayerSignal::kTimeUpdate);
  const auto snapshot = driver_->TakeSnapshot();
  EXPECT_EQ(snapshot->seek_bar.playhead.position_us, 42'000'000);
  EXPECT_EQ(snapshot->seek_bar.playhead.anchor_us, Now());
  ASSERT_EQ(snapshot->seek_bar.buffered.size(), 1U);
  EXPECT_EQ(snapshot->seek_bar.buffered.front().end_us, 80'000'000);
}

TEST_F(UiDriverTest, UnchangedRangesPublishNothing) {
  Create();
  Load();
  player_.sample.buffered = {{.start_us = 0, .end_us = 80'000'000}};
  player_.Emit(PlayerSignal::kProgress);
  const std::uint64_t version = driver_->TakeSnapshot()->seek_bar.version;
  const int frames = frames_requested_;
  player_.Emit(PlayerSignal::kProgress);
  EXPECT_EQ(driver_->TakeSnapshot()->seek_bar.version, version);
  EXPECT_EQ(frames_requested_, frames);
}

TEST_F(UiDriverTest, VolumeAndRateSignalsReachTheMachine) {
  Create();
  Load();
  player_.sample.volume = 0.25;
  player_.sample.muted = true;
  player_.Emit(PlayerSignal::kVolumeChange);
  EXPECT_DOUBLE_EQ(driver_->State().media.volume, 0.25);
  EXPECT_TRUE(driver_->State().media.muted);
  player_.sample.rate = 1.5;
  player_.Emit(PlayerSignal::kRateChange);
  EXPECT_DOUBLE_EQ(driver_->State().media.rate, 1.5);
}

TEST_F(UiDriverTest, PlayerEffectsAreAppliedInOrderBeforeDispatchReturns) {
  Create();
  Load();
  driver_->Dispatch(Intent{TogglePlay{}});
  ASSERT_EQ(player_.calls.size(), 1U);
  EXPECT_EQ(player_.calls.back(), "play");
  player_.sample.paused = false;
  player_.Emit(PlayerSignal::kPlaying);
  driver_->Dispatch(Intent{TogglePlay{}});
  EXPECT_EQ(player_.calls.back(), "pause");
  driver_->Dispatch(Intent{SeekToFraction{.fraction = 0.5}});
  EXPECT_EQ(player_.calls.back(), "seek:300000000");
  driver_->Dispatch(Intent{ScrubBegin{.fraction = 0.25}});
  EXPECT_EQ(player_.calls.back(), "fast_seek:150000000");
  driver_->Dispatch(Intent{ScrubCancel{}});
  driver_->Dispatch(Intent{ToggleMute{}});
  EXPECT_EQ(player_.calls.back(), "muted:true");
  driver_->Dispatch(Intent{SetVolume{.volume = 0.5}});
  EXPECT_NE(std::ranges::find(player_.calls, "volume:0.500000"),
            player_.calls.end());
  EXPECT_EQ(driver_->PeekHostEffect(), nullptr);
}

TEST_F(UiDriverTest, ASignalRaisedInsideAnEffectRunsAfterTheCurrentStep) {
  Create();
  Load();
  player_.start_inside_play = true;
  driver_->Dispatch(Intent{TogglePlay{}});
  EXPECT_EQ(player_.calls, std::vector<std::string>{"play"});
  EXPECT_EQ(Phase(), PlaybackPhase::kPlaying);
  EXPECT_FALSE(driver_->State().media.paused);
}

TEST_F(UiDriverTest, ARejectedPlayReturnsThePlayButtonToPaused) {
  Create();
  Load();
  player_.reject_play = true;
  driver_->Dispatch(Intent{TogglePlay{}});
  EXPECT_TRUE(driver_->State().media.paused);
  EXPECT_EQ(Phase(), PlaybackPhase::kPaused);
}

TEST_F(UiDriverTest, TimersRunOnTheInjectedRunnerAndTheMachineClock) {
  Create();
  StartPlaying();
  driver_->Dispatch(Intent{PointerActivity{}});
  EXPECT_TRUE(driver_->TakeSnapshot()->modes.chrome_visible);
  AdvanceMillis(2999);
  EXPECT_TRUE(driver_->TakeSnapshot()->modes.chrome_visible);
  AdvanceMillis(1);
  EXPECT_FALSE(driver_->TakeSnapshot()->modes.chrome_visible);
}

TEST_F(UiDriverTest, TheSpinnerAppearsAfterItsDelay) {
  Create();
  player_.sample.has_source = true;
  player_.Emit(PlayerSignal::kLoadStart);
  EXPECT_FALSE(driver_->TakeSnapshot()->modes.spinner);
  AdvanceMillis(500);
  EXPECT_TRUE(driver_->TakeSnapshot()->modes.spinner);
}

TEST_F(UiDriverTest, TimersPostedBeforeDestructionAreIgnored) {
  Create();
  StartPlaying();
  driver_->Dispatch(Intent{PointerActivity{}});
  ASSERT_FALSE(tasks_.empty());
  driver_.reset();
  EXPECT_FALSE(player_.Observed());
  AdvanceMillis(10'000);
  EXPECT_TRUE(tasks_.empty());
}

TEST_F(UiDriverTest, TheDefaultSeekModeChoosesPreciseOrFastSeeks) {
  Create();
  StartPlaying();
  player_.calls.clear();
  driver_->Dispatch(Intent{SeekSteps{.steps = 1}});
  ASSERT_EQ(player_.calls.size(), 1U);
  EXPECT_EQ(player_.calls.back().rfind("seek:", 0), 0U);
  driver_->SetDefaultSeekMode(DefaultSeekMode::kFast);
  driver_->Dispatch(Intent{SeekSteps{.steps = 1}});
  ASSERT_EQ(player_.calls.size(), 2U);
  EXPECT_EQ(player_.calls.back().rfind("fast_seek:", 0), 0U);
  driver_->SetDefaultSeekMode(DefaultSeekMode::kAccurate);
  driver_->Dispatch(Intent{SeekSteps{.steps = -1}});
  ASSERT_EQ(player_.calls.size(), 3U);
  EXPECT_EQ(player_.calls.back().rfind("seek:", 0), 0U);
}

TEST_F(UiDriverTest,
       ARunningAutoHideKeepsItsDeadlineAndTheNextArmUsesTheNewDelay) {
  Create();
  StartPlaying();
  driver_->Dispatch(Intent{PointerActivity{}});
  AdvanceMillis(2000);
  UiConfig config = driver_->Config();
  config.auto_hide_ms = 1000;
  driver_->SetConfig(config);
  AdvanceMillis(999);
  EXPECT_TRUE(driver_->TakeSnapshot()->modes.chrome_visible);
  AdvanceMillis(1);
  EXPECT_FALSE(driver_->TakeSnapshot()->modes.chrome_visible);
  driver_->Dispatch(Intent{PointerActivity{}});
  AdvanceMillis(999);
  EXPECT_TRUE(driver_->TakeSnapshot()->modes.chrome_visible);
  AdvanceMillis(1);
  EXPECT_FALSE(driver_->TakeSnapshot()->modes.chrome_visible);
}

TEST_F(UiDriverTest, HidingAControlRemovesItAndMovesFocusByTheExistingRule) {
  Create();
  StartPlaying();
  driver_->Dispatch(Intent{FocusControl{.id = ControlId::kMute}});
  ASSERT_TRUE(Is<focus::On>(driver_->State().focus));
  const auto before = driver_->TakeSnapshot();
  const auto has_mute = [](const ViewModel& model) {
    return std::ranges::any_of(
        model.controls.controls,
        [](const ControlView& view) { return view.name == "mute"; });
  };
  ASSERT_TRUE(has_mute(*before));
  UiConfig config = driver_->Config();
  config.hidden_controls = {"mute"};
  driver_->SetConfig(config);
  const auto after = driver_->TakeSnapshot();
  EXPECT_FALSE(has_mute(*after));
  EXPECT_GT(after->controls.version, before->controls.version);
  const auto* on = std::get_if<focus::On>(&driver_->State().focus);
  ASSERT_NE(on, nullptr);
  EXPECT_NE(on->target, ControlId::kMute);
  EXPECT_TRUE(CheckInvariants(driver_->State(), driver_->Config()).empty());
}

TEST_F(UiDriverTest, ConfigurationChangesRequestAFrameOnlyWhenTheViewChanges) {
  Create();
  StartPlaying();
  static_cast<void>(driver_->TakeSnapshot());
  const int frames = frames_requested_;
  driver_->SetConfig(driver_->Config());
  EXPECT_EQ(frames_requested_, frames);
  UiConfig config = driver_->Config();
  config.auto_hide_ms = 100;
  driver_->SetConfig(config);
  EXPECT_EQ(frames_requested_, frames);
  config.hidden_controls = {"fullscreen"};
  driver_->SetConfig(config);
  EXPECT_EQ(frames_requested_, frames + 1);
}

TEST_F(UiDriverTest, ChangingTheDefaultSeekModeThroughTheConfigurationApplies) {
  Create();
  StartPlaying();
  player_.calls.clear();
  UiConfig config = driver_->Config();
  config.default_seek_mode = DefaultSeekMode::kFast;
  driver_->SetConfig(config);
  driver_->Dispatch(Intent{SeekSteps{.steps = 1}});
  ASSERT_EQ(player_.calls.size(), 1U);
  EXPECT_EQ(player_.calls.back().rfind("fast_seek:", 0), 0U);
}

TEST_F(UiDriverTest, ThePlayerIsObservedExactlyWhileADriverExists) {
  EXPECT_FALSE(player_.Observed());
  Create();
  EXPECT_TRUE(player_.Observed());
  driver_.reset();
  EXPECT_FALSE(player_.Observed());
  player_.Emit(PlayerSignal::kPlaying);
  Create();
  EXPECT_TRUE(player_.Observed());
  EXPECT_EQ(Phase(), PlaybackPhase::kIdle);
}

TEST_F(UiDriverTest, HostEffectsAreQueuedBeforeDispatchReturns) {
  Create();
  Load();
  driver_->Dispatch(Intent{ToggleFullscreen{}});
  const SequencedEffect* effect = driver_->PeekHostEffect();
  ASSERT_NE(effect, nullptr);
  const auto* request = std::get_if<RequestPresentation>(&effect->effect);
  ASSERT_NE(request, nullptr);
  EXPECT_EQ(request->mode, PresentationMode::kFullscreen);
  EXPECT_EQ(driver_->TakeSnapshot()->modes.presentation,
            PresentationMode::kInline);
  driver_->PopHostEffect();
  EXPECT_EQ(driver_->PeekHostEffect(), nullptr);
}

TEST_F(UiDriverTest, PresentationChangesOnlyWhenTheHostConfirms) {
  Create();
  Load();
  driver_->Dispatch(Intent{ToggleFullscreen{}});
  EXPECT_EQ(driver_->TakeSnapshot()->modes.presentation,
            PresentationMode::kInline);
  driver_->NotifyPresentation(PresentationMode::kFullscreen);
  EXPECT_EQ(driver_->TakeSnapshot()->modes.presentation,
            PresentationMode::kFullscreen);
  static_cast<void>(DrainHostEffects());
  driver_->Dispatch(Intent{ToggleFullscreen{}});
  const std::vector<Effect> effects = DrainHostEffects();
  ASSERT_EQ(effects.size(), 1U);
  EXPECT_EQ(std::get<RequestPresentation>(effects.front()).mode,
            PresentationMode::kInline);
  driver_->NotifyPresentation(PresentationMode::kInline);
  EXPECT_EQ(driver_->TakeSnapshot()->modes.presentation,
            PresentationMode::kInline);
}

TEST_F(UiDriverTest, PictureInPictureMirrorsCaptionsThroughTheHost) {
  Create();
  StartPlaying();
  driver_->Dispatch(Intent{EnterPip{}});
  std::vector<Effect> effects = DrainHostEffects();
  ASSERT_EQ(effects.size(), 1U);
  EXPECT_EQ(std::get<RequestPresentation>(effects.front()).mode,
            PresentationMode::kPictureInPicture);
  driver_->NotifyPresentation(PresentationMode::kPictureInPicture);
  effects = DrainHostEffects();
  ASSERT_EQ(effects.size(), 1U);
  EXPECT_TRUE(std::get<SetCaptionMirroring>(effects.front()).enabled);
  const auto snapshot = driver_->TakeSnapshot();
  EXPECT_TRUE(snapshot->modes.suspended);
  EXPECT_TRUE(snapshot->modes.captions_mirrored);
}

TEST_F(UiDriverTest, TheHostEffectQueueDropsTheOldestBeyondItsCapacity) {
  UiDriver::Options options = Options();
  options.host_effect_capacity = 2;
  Create(std::move(options));
  Load();
  driver_->Dispatch(Intent{ToggleFullscreen{}});
  const std::uint64_t first = driver_->PeekHostEffect()->sequence;
  driver_->Dispatch(Intent{ToggleFullscreen{}});
  driver_->Dispatch(Intent{ToggleFullscreen{}});
  EXPECT_EQ(driver_->DroppedHostEffects(), 1U);
  ASSERT_NE(driver_->PeekHostEffect(), nullptr);
  EXPECT_GT(driver_->PeekHostEffect()->sequence, first);
  EXPECT_EQ(DrainHostEffects().size(), 2U);
}

TEST_F(UiDriverTest, KeysUseTheSharedKeyboardMap) {
  Create();
  Load();
  EXPECT_TRUE(driver_->DispatchKey("k"));
  EXPECT_EQ(player_.calls, std::vector<std::string>{"play"});
  EXPECT_TRUE(driver_->DispatchKey("f"));
  EXPECT_NE(driver_->PeekHostEffect(), nullptr);
  EXPECT_FALSE(driver_->DispatchKey("F13"));
  EXPECT_FALSE(driver_->DispatchKey(""));
}

TEST_F(UiDriverTest, OneFrameIsRequestedUntilTheSnapshotIsTaken) {
  Create();
  static_cast<void>(driver_->TakeSnapshot());
  frames_requested_ = 0;
  Load();
  driver_->Dispatch(Intent{TogglePlay{}});
  EXPECT_EQ(frames_requested_, 1);
  static_cast<void>(driver_->TakeSnapshot());
  driver_->Dispatch(Intent{TogglePlay{}});
  EXPECT_EQ(frames_requested_, 2);
}

TEST_F(UiDriverTest, TheMenuListsAudioAndQualityFromThePlayer) {
  TwoAudioThreeQualities();
  Create();
  Load();
  const auto snapshot = driver_->TakeSnapshot();
  ASSERT_NE(snapshot->menu.root, nullptr);
  ASSERT_EQ(snapshot->menu.root->children.size(), 3U);
  EXPECT_EQ(snapshot->menu.root->children[0].id, "audio");
  EXPECT_EQ(snapshot->menu.root->children[1].id, "quality");
  EXPECT_EQ(snapshot->menu.root->children[1].children.size(), 4U);
  EXPECT_TRUE(snapshot->menu.root->children[1].children[0].selected);
}

TEST_F(UiDriverTest, TrackSignalsRebuildTheMenu) {
  Create();
  Load();
  EXPECT_EQ(driver_->TakeSnapshot()->menu.root->children.size(), 1U);
  TwoAudioThreeQualities();
  player_.Emit(PlayerSignal::kTracksChanged);
  EXPECT_EQ(driver_->TakeSnapshot()->menu.root->children.size(), 3U);
}

TEST_F(UiDriverTest, TextTrackSignalsAddAndRemoveTheCaptionsMenu) {
  Create();
  Load();
  ThreeTextTracks();
  player_.Emit(PlayerSignal::kTracksChanged);
  const auto with = driver_->TakeSnapshot();
  ASSERT_EQ(with->menu.root->children.size(), 2U);
  EXPECT_EQ(with->menu.root->children[0].id, "captions");
  player_.tracks.text.clear();
  player_.Emit(PlayerSignal::kTracksChanged);
  const auto without = driver_->TakeSnapshot();
  ASSERT_EQ(without->menu.root->children.size(), 1U);
  EXPECT_EQ(without->menu.root->children[0].id, "speed");
}

TEST_F(UiDriverTest, ACaptionChoiceShowsTheTrackAndOffHidesIt) {
  ThreeTextTracks();
  Create();
  Load();
  PickMenuItem(0, 2);
  EXPECT_EQ(player_.calls.back(), "text:fr");
  auto snapshot = driver_->TakeSnapshot();
  const MenuNode& captions = snapshot->menu.root->children[0];
  EXPECT_FALSE(captions.children[0].selected);
  EXPECT_FALSE(captions.children[1].selected);
  EXPECT_TRUE(captions.children[2].selected);
  EXPECT_EQ(driver_->PeekHostEffect(), nullptr);
  PickMenuItem(0, 0);
  EXPECT_EQ(player_.calls.back(), "text:off");
  snapshot = driver_->TakeSnapshot();
  EXPECT_TRUE(snapshot->menu.root->children[0].children[0].selected);
  EXPECT_FALSE(snapshot->menu.root->children[0].children[2].selected);
}

TEST_F(UiDriverTest, ASpeedChoiceSetsTheRateAndMovesTheSelection) {
  Create();
  Load();
  PickMenuItem(0, 4);
  EXPECT_EQ(player_.calls.back(), "rate:1.500000");
  auto snapshot = driver_->TakeSnapshot();
  const MenuNode& speed = snapshot->menu.root->children[0];
  EXPECT_FALSE(speed.children[2].selected);
  EXPECT_TRUE(speed.children[4].selected);
  EXPECT_EQ(driver_->PeekHostEffect(), nullptr);
}

TEST_F(UiDriverTest, ARateChangeFromOutsideMovesTheSpeedSelection) {
  Create();
  Load();
  player_.tracks.rate = 2;
  player_.sample.rate = 2;
  player_.Emit(PlayerSignal::kRateChange);
  const auto snapshot = driver_->TakeSnapshot();
  const MenuNode& speed = snapshot->menu.root->children[0];
  EXPECT_FALSE(speed.children[2].selected);
  EXPECT_TRUE(speed.children[5].selected);
}

TEST_F(UiDriverTest, ToggleCaptionsShowsTheFirstTrackAndThenHidesIt) {
  ThreeTextTracks();
  Create();
  Load();
  driver_->Dispatch(Intent{ToggleCaptions{}});
  EXPECT_EQ(player_.calls.back(), "text:en");
  EXPECT_TRUE(player_.tracks.text[0].showing);
  EXPECT_TRUE(
      driver_->TakeSnapshot()->menu.root->children[0].children[1].selected);
  driver_->Dispatch(Intent{ToggleCaptions{}});
  EXPECT_EQ(player_.calls.back(), "text:off");
  EXPECT_FALSE(player_.tracks.text[0].showing);
  EXPECT_TRUE(
      driver_->TakeSnapshot()->menu.root->children[0].children[0].selected);
}

TEST_F(UiDriverTest, ToggleCaptionsRestoresTheLastShownTrack) {
  ThreeTextTracks();
  Create();
  Load();
  PickMenuItem(0, 2);
  driver_->Dispatch(Intent{ToggleCaptions{}});
  EXPECT_EQ(player_.calls.back(), "text:off");
  driver_->Dispatch(Intent{ToggleCaptions{}});
  EXPECT_EQ(player_.calls.back(), "text:fr");
  EXPECT_TRUE(player_.tracks.text[1].showing);
}

TEST_F(UiDriverTest, ToggleCaptionsFollowsATrackShownByTheApplication) {
  ThreeTextTracks();
  Create();
  Load();
  player_.tracks.text[2].showing = true;
  player_.Emit(PlayerSignal::kTracksChanged);
  driver_->Dispatch(Intent{ToggleCaptions{}});
  EXPECT_EQ(player_.calls.back(), "text:off");
  driver_->Dispatch(Intent{ToggleCaptions{}});
  EXPECT_EQ(player_.calls.back(), "text:de");
}

TEST_F(UiDriverTest, ToggleCaptionsForgetsTheLastTrackOnANewLoad) {
  ThreeTextTracks();
  Create();
  Load();
  PickMenuItem(0, 2);
  driver_->Dispatch(Intent{ToggleCaptions{}});
  player_.Emit(PlayerSignal::kLoadStart);
  driver_->Dispatch(Intent{ToggleCaptions{}});
  EXPECT_EQ(player_.calls.back(), "text:en");
}

TEST_F(UiDriverTest, ToggleCaptionsWithoutTextTracksDoesNothing) {
  Create();
  Load();
  const std::size_t calls = player_.calls.size();
  driver_->Dispatch(Intent{ToggleCaptions{}});
  EXPECT_EQ(player_.calls.size(), calls);
  EXPECT_EQ(driver_->PeekHostEffect(), nullptr);
}

TEST_F(UiDriverTest, TheCKeyTogglesCaptions) {
  ThreeTextTracks();
  Create();
  Load();
  EXPECT_TRUE(driver_->DispatchKey("c"));
  EXPECT_EQ(player_.calls.back(), "text:en");
  EXPECT_TRUE(driver_->DispatchKey("c"));
  EXPECT_EQ(player_.calls.back(), "text:off");
}

TEST_F(UiDriverTest, AnAudioChoiceSelectsTheTrackAndRefreshesTheMenu) {
  TwoAudioThreeQualities();
  Create();
  Load();
  PickMenuItem(0, 1);
  EXPECT_EQ(player_.calls.back(), "audio:es");
  const auto snapshot = driver_->TakeSnapshot();
  EXPECT_FALSE(snapshot->menu.root->children[0].children[0].selected);
  EXPECT_TRUE(snapshot->menu.root->children[0].children[1].selected);
  EXPECT_EQ(driver_->PeekHostEffect(), nullptr);
}

TEST_F(UiDriverTest, AQualityChoiceStaysManualUntilAutomaticOrANewLoad) {
  TwoAudioThreeQualities();
  Create();
  Load();
  PickMenuItem(1, 3);
  EXPECT_EQ(player_.calls.back(), "quality:high");
  auto snapshot = driver_->TakeSnapshot();
  EXPECT_FALSE(snapshot->menu.root->children[1].children[0].selected);
  EXPECT_TRUE(snapshot->menu.root->children[1].children[3].selected);
  PickMenuItem(1, 0);
  EXPECT_EQ(player_.calls.back(), "quality:auto");
  EXPECT_TRUE(
      driver_->TakeSnapshot()->menu.root->children[1].children[0].selected);
  PickMenuItem(1, 2);
  EXPECT_TRUE(
      driver_->TakeSnapshot()->menu.root->children[1].children[2].selected);
  player_.Emit(PlayerSignal::kLoadStart);
  EXPECT_TRUE(
      driver_->TakeSnapshot()->menu.root->children[1].children[0].selected);
}

TEST_F(UiDriverTest, ARefusedQualityChoiceLeavesAutomaticSelected) {
  TwoAudioThreeQualities();
  Create();
  Load();
  player_.accept_selection = false;
  PickMenuItem(1, 3);
  EXPECT_EQ(player_.calls.back(), "quality:high");
  EXPECT_TRUE(
      driver_->TakeSnapshot()->menu.root->children[1].children[0].selected);
}

TEST_F(UiDriverTest, ForeignInputsReachTheMachineUnchanged) {
  Create();
  Load();
  driver_->Dispatch(EngineEvent{AdBreakStarted{.owner = AdInputOwner::kUi,
                                               .skippable = true,
                                               .provider_owns_skip = false,
                                               .countdown_seconds = 5,
                                               .pod_index = 1,
                                               .pod_size = 2}});
  EXPECT_TRUE(driver_->TakeSnapshot()->modes.ad_active);
  driver_->Dispatch(EngineEvent{AdSkipAvailable{}});
  driver_->Dispatch(Intent{SkipAd{}});
  const std::vector<Effect> effects = DrainHostEffects();
  ASSERT_FALSE(effects.empty());
  EXPECT_TRUE(std::holds_alternative<SkipAdRequested>(effects.back()));
}

TEST(HostEffectTest, SplitsEffectsBetweenThePlayerAndTheHost) {
  EXPECT_FALSE(IsHostEffect(PlayerPlay{}));
  EXPECT_FALSE(IsHostEffect(PlayerPause{}));
  EXPECT_FALSE(IsHostEffect(PlayerSeek{}));
  EXPECT_FALSE(IsHostEffect(PlayerSetVolume{}));
  EXPECT_FALSE(IsHostEffect(PlayerSetMuted{}));
  EXPECT_FALSE(IsHostEffect(PlayerToggleCaptions{}));
  EXPECT_FALSE(IsHostEffect(StartTimer{}));
  EXPECT_TRUE(IsHostEffect(RequestPresentation{}));
  EXPECT_TRUE(IsHostEffect(BackToApp{}));
  EXPECT_TRUE(IsHostEffect(CustomAction{}));
  EXPECT_TRUE(IsHostEffect(MenuChoice{}));
  EXPECT_TRUE(IsHostEffect(SkipAdRequested{}));
  EXPECT_TRUE(IsHostEffect(SetCaptionMirroring{}));
}

}
}
