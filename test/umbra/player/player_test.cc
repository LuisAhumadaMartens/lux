#include "umbra/player/player.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "fake_sample_source.h"
#include "fake_subtitle_charset_converter.h"
#include "fixture_source.h"
#include "gtest/gtest.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/decoder_types.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/http_transport.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"
#include "player_fixture.h"
#include "umbra/base/error_catalogue.h"
#include "umbra/base/error_detail.h"
#include "umbra/base/task_runner.h"
#include "umbra/base/test_support/test_task_environment.h"
#include "umbra/observability/category.h"
#include "umbra/observability/metrics.h"
#include "umbra/observability/trace.h"
#include "umbra/pipeline/live_timeline.h"
#include "umbra/player/ad_breaks.h"
#include "umbra/player/events.h"
#include "umbra/player/media_error.h"
#include "umbra/player/media_state.h"
#include "umbra/player/observability.h"
#include "umbra/player/play_result.h"
#include "umbra/player/player_access.h"
#include "umbra/player/port_access.h"
#include "umbra/player/settings_access.h"
#include "umbra/player/statistics.h"
#include "umbra/player/text_track.h"
#include "umbra/player/text_track_routing.h"
#include "umbra/player/tracks.h"
#include "umbra/player/video_fill.h"
#include "umbra/settings/platform.h"
#include "umbra/settings/settings_keys.h"
#include "umbra/settings/store.h"

#ifdef LUX_PLAYER_DESKTOP_E2E
#include "penumbra/desktop/desktop_port.h"
#endif

namespace umbra::player {
namespace {

using penumbra::PlayerState;
using test::PlayerFixture;

#if defined(__linux__) || defined(__APPLE__)
constexpr bool kTlsPostQuantumApplies = true;
#else
constexpr bool kTlsPostQuantumApplies = false;
#endif

#if defined(__linux__) || defined(__APPLE__) || defined(__EMSCRIPTEN__)
constexpr bool kReducedMotionSettingApplies = true;
#else
constexpr bool kReducedMotionSettingApplies = false;
#endif

class PlayerTest : public PlayerFixture {};

TEST_F(PlayerTest, PostControlTaskRunsOnTheControlSequenceAfterItsDelay) {
  Create();
  ASSERT_NE(player_, nullptr);
  int runs = 0;
  bool on_sequence = false;
  Do([this, &runs, &on_sequence] {
    ASSERT_TRUE(internal::PostControlTask(
        *player_,
        [this, &runs, &on_sequence] {
          ++runs;
          on_sequence = internal::RunsOnControlSequence(*player_);
        },
        absl::Milliseconds(250)));
  });
  EXPECT_EQ(runs, 0);
  env_.FastForwardBy(absl::Milliseconds(249));
  EXPECT_EQ(runs, 0);
  env_.FastForwardBy(absl::Milliseconds(1));
  EXPECT_EQ(runs, 1);
  EXPECT_TRUE(on_sequence);
}

TEST_F(PlayerTest, InitialStateMatchesTheHtmlDefaults) {
  Create();
  ASSERT_NE(player_, nullptr);
  EXPECT_EQ(player_->src(), "");
  EXPECT_EQ(player_->network_state(), NetworkState::kEmpty);
  EXPECT_EQ(player_->ready_state(), ReadyState::kHaveNothing);
  EXPECT_TRUE(player_->paused());
  EXPECT_FALSE(player_->ended());
  EXPECT_FALSE(player_->seeking());
  EXPECT_FALSE(player_->autoplay());
  EXPECT_FALSE(player_->loop());
  EXPECT_EQ(player_->preload(), Preload::kMetadata);
  EXPECT_EQ(player_->playback_rate(), 1.0);
  EXPECT_EQ(player_->default_playback_rate(), 1.0);
  EXPECT_TRUE(player_->preserves_pitch());
  EXPECT_EQ(player_->volume(), 1.0);
  EXPECT_FALSE(player_->muted());
  EXPECT_EQ(player_->buffered().length(), 0U);
  EXPECT_EQ(player_->seekable().length(), 0U);
  EXPECT_FALSE(player_->error().has_value());
  double time = -1.0;
  Do([&] { time = player_->current_time(); });
  EXPECT_EQ(time, 0.0);
}

TEST_F(PlayerTest, DecoderBlocklistOverridesApplyOnNextLoad) {
  Create();
  Do([&] {
    ASSERT_FALSE(player_->settings()
                     .Set("decode.blocklist.extra_decoders",
                          std::vector<std::string>{"hardware.a:h264"})
                     .has_value());
    ASSERT_FALSE(player_->settings()
                     .Set("decode.blocklist.ignored_entries",
                          std::vector<std::string>{"old-driver"})
                     .has_value());
  });
  SetSrc("https://example.test/a.mp4");
  Do([&] {
    ASSERT_FALSE(player_->settings()
                     .Set("decode.blocklist.extra_decoders",
                          std::vector<std::string>{"hardware.b"})
                     .has_value());
    ASSERT_FALSE(
        player_->settings()
            .Set("decode.blocklist.ignored_entries", std::vector<std::string>{})
            .has_value());
  });
  Open();
  ASSERT_NE(Fake(), nullptr);
  EXPECT_EQ(Fake()->GetDecoderSettings().blocklist_extra_decoders,
            (std::vector<std::string>{"hardware.a:h264"}));
  EXPECT_EQ(Fake()->GetDecoderSettings().blocklist_ignored_entries,
            (std::vector<std::string>{"old-driver"}));

  SetSrc("https://example.test/b.mp4");
  Open();
  ASSERT_NE(Fake(), nullptr);
  EXPECT_EQ(Fake()->GetDecoderSettings().blocklist_extra_decoders,
            (std::vector<std::string>{"hardware.b"}));
  EXPECT_TRUE(Fake()->GetDecoderSettings().blocklist_ignored_entries.empty());
}

TEST_F(PlayerTest, HardwarePreferenceAppliesOnNextLoad) {
  Create();
  SetSrc("https://example.test/a.mp4");
  Open();
  ASSERT_NE(Fake(), nullptr);
  EXPECT_EQ(Fake()->GetDecoderSettings().prefer_hardware,
            penumbra::HardwarePreference::kAuto);

  Do([&] {
    ASSERT_FALSE(player_->settings()
                     .Set("decode.prefer_hardware", std::string("always"))
                     .has_value());
  });
  EXPECT_EQ(Fake()->GetDecoderSettings().prefer_hardware,
            penumbra::HardwarePreference::kAuto);

  SetSrc("https://example.test/b.mp4");
  Open();
  ASSERT_NE(Fake(), nullptr);
  EXPECT_EQ(Fake()->GetDecoderSettings().prefer_hardware,
            penumbra::HardwarePreference::kAlways);

  Do([&] {
    ASSERT_FALSE(player_->settings()
                     .Set("decode.prefer_hardware", std::string("never"))
                     .has_value());
  });
  SetSrc("https://example.test/c.mp4");
  Open();
  ASSERT_NE(Fake(), nullptr);
  EXPECT_EQ(Fake()->GetDecoderSettings().prefer_hardware,
            penumbra::HardwarePreference::kNever);
}

TEST_F(PlayerTest, SyncSettingsApplyOnNextLoad) {
  Create();
  SetSrc("https://example.test/a.mp4");
  Open();
  ASSERT_NE(Fake(), nullptr);
  EXPECT_EQ(Fake()->GetSyncSettings().frame_drop_lateness_percent, 100);
  EXPECT_EQ(Fake()->GetSyncSettings().audio_offset_ms, 0);

  Do([&] {
    ASSERT_FALSE(
        player_->settings()
            .Set("playback.sync.frame_drop_lateness_percent", std::int64_t{250})
            .has_value());
    ASSERT_FALSE(player_->settings()
                     .Set("playback.sync.audio_offset_ms", std::int64_t{-80})
                     .has_value());
  });
  EXPECT_EQ(Fake()->GetSyncSettings().audio_offset_ms, 0);
  SetSrc("https://example.test/b.mp4");
  Open();
  ASSERT_NE(Fake(), nullptr);
  EXPECT_EQ(Fake()->GetSyncSettings().frame_drop_lateness_percent, 250);
  EXPECT_EQ(Fake()->GetSyncSettings().audio_offset_ms, -80);
}

TEST_F(PlayerTest, DisplayRateMatchingAppliesAtLoadAndWhilePlaying) {
  Create();
  Do([&] {
    ASSERT_FALSE(player_->settings()
                     .Set("playback.display.rate_match", std::string("off"))
                     .has_value());
  });
  SetSrc("https://example.test/a.mp4");
  Open();
  ASSERT_NE(Fake(), nullptr);
  EXPECT_EQ(Fake()->Config().display.rate_match,
            penumbra::DisplayRateMatch::kOff);
  EXPECT_TRUE(Fake()->DisplayUpdates().empty());

  Do([&] {
    ASSERT_FALSE(player_->settings()
                     .Set("playback.display.rate_match", std::string("always"))
                     .has_value());
  });
  ASSERT_EQ(Fake()->DisplayUpdates().size(), 1U);
  EXPECT_EQ(Fake()->DisplayUpdates().back().rate_match,
            penumbra::DisplayRateMatch::kAlways);

  SetSrc("https://example.test/b.mp4");
  Open();
  ASSERT_NE(Fake(), nullptr);
  EXPECT_EQ(Fake()->Config().display.rate_match,
            penumbra::DisplayRateMatch::kAlways);
  EXPECT_TRUE(Fake()->DisplayUpdates().empty());
}

TEST_F(PlayerTest, TheEnqueueAheadSettingAppliesAtTheNextLoad) {
  Create();
  SetSrc("https://example.test/a.mp4");
  Open();
  ASSERT_NE(Fake(), nullptr);
  EXPECT_EQ(Fake()->Config().enqueue_ahead,
            std::optional(penumbra::TimeDelta::FromMilliseconds(500)));

  Do([&] {
    ASSERT_FALSE(player_->settings()
                     .Set("playback.enqueue_ahead_ms", std::int64_t{2000})
                     .has_value());
  });
  EXPECT_EQ(Fake()->Config().enqueue_ahead,
            std::optional(penumbra::TimeDelta::FromMilliseconds(500)));

  SetSrc("https://example.test/b.mp4");
  Open();
  ASSERT_NE(Fake(), nullptr);
  EXPECT_EQ(Fake()->Config().enqueue_ahead,
            std::optional(penumbra::TimeDelta::FromMilliseconds(2000)));
}

TEST_F(PlayerTest, HdrDisplaySettingsApplyAtTheNextLoad) {
  Create();
  SetSrc("https://example.test/a.mp4");
  Open();
  ASSERT_NE(Fake(), nullptr);
  EXPECT_EQ(Fake()->Config().display.hdr_output,
            penumbra::HdrOutputMode::kAuto);
  EXPECT_EQ(Fake()->Config().display.tone_mapping,
            penumbra::ToneMappingAlgorithm::kBt2390);

  Do([&] {
    ASSERT_FALSE(player_->settings()
                     .Set("video.hdr.mode", std::string("sdr"))
                     .has_value());
    ASSERT_FALSE(player_->settings()
                     .Set("video.tone_mapping.algorithm", std::string("clip"))
                     .has_value());
    ASSERT_FALSE(player_->settings()
                     .Set("playback.display.rate_match", std::string("off"))
                     .has_value());
  });
  ASSERT_EQ(Fake()->DisplayUpdates().size(), 1U);
  EXPECT_EQ(Fake()->DisplayUpdates().back().rate_match,
            penumbra::DisplayRateMatch::kOff);
  EXPECT_EQ(Fake()->DisplayUpdates().back().hdr_output,
            penumbra::HdrOutputMode::kAuto);
  EXPECT_EQ(Fake()->DisplayUpdates().back().tone_mapping,
            penumbra::ToneMappingAlgorithm::kBt2390);

  SetSrc("https://example.test/b.mp4");
  Open();
  ASSERT_NE(Fake(), nullptr);
  EXPECT_EQ(Fake()->Config().display.hdr_output, penumbra::HdrOutputMode::kSdr);
  EXPECT_EQ(Fake()->Config().display.tone_mapping,
            penumbra::ToneMappingAlgorithm::kClip);
  EXPECT_EQ(Fake()->Config().display.rate_match,
            penumbra::DisplayRateMatch::kOff);
}

TEST_F(PlayerTest, VideoFitAppliesAtLoadAndWhilePlaying) {
  Create();
  Do([&] {
    ASSERT_FALSE(player_->settings()
                     .Set("ui.video.fit", std::string("cover"))
                     .has_value());
  });
  SetSrc("https://example.test/a.mp4");
  Open();
  ASSERT_NE(Fake(), nullptr);
  EXPECT_EQ(Fake()->Config().display.fit, penumbra::VideoFit::kCover);
  EXPECT_TRUE(Fake()->DisplayUpdates().empty());

  Do([&] {
    ASSERT_FALSE(player_->settings()
                     .Set("ui.video.fit", std::string("stretch"))
                     .has_value());
  });
  ASSERT_EQ(Fake()->DisplayUpdates().size(), 1U);
  EXPECT_EQ(Fake()->DisplayUpdates().back().fit, penumbra::VideoFit::kStretch);
  EXPECT_EQ(Fake()->DisplayUpdates().back().tone_mapping,
            penumbra::ToneMappingAlgorithm::kBt2390);

  SetSrc("https://example.test/b.mp4");
  Open();
  ASSERT_NE(Fake(), nullptr);
  EXPECT_EQ(Fake()->Config().display.fit, penumbra::VideoFit::kStretch);
}

TEST_F(PlayerTest, VideoFillAppliesAtLoadAndWhilePlaying) {
  Create();
  Do([&] {
    ASSERT_FALSE(player_->settings()
                     .Set("ui.video.fill.color", std::string("#336699"))
                     .has_value());
  });
  SetSrc("https://example.test/a.mp4");
  Open();
  ASSERT_NE(Fake(), nullptr);
  EXPECT_EQ(Fake()->Config().display.fill.mode,
            penumbra::VideoFillMode::kSolid);
  EXPECT_EQ(Fake()->Config().display.fill.colour,
            (penumbra::VideoColour{
                .red = 0x33, .green = 0x66, .blue = 0x99, .alpha = 255}));
  EXPECT_TRUE(Fake()->DisplayUpdates().empty());

  Do([&] {
    ASSERT_FALSE(player_->settings()
                     .Set("ui.video.fill.color", std::string("#ff000080"))
                     .has_value());
    ASSERT_FALSE(player_->settings()
                     .Set("ui.video.fill.mode", std::string("ambient"))
                     .has_value());
  });
  ASSERT_EQ(Fake()->DisplayUpdates().size(), 1U);
  EXPECT_EQ(Fake()->DisplayUpdates().back().fill.mode,
            penumbra::VideoFillMode::kAmbient);
  EXPECT_EQ(Fake()->DisplayUpdates().back().fill.colour,
            (penumbra::VideoColour{
                .red = 255, .green = 0, .blue = 0, .alpha = 0x80}));
  EXPECT_EQ(Fake()->DisplayUpdates().back().fit, penumbra::VideoFit::kContain);
}

TEST_F(PlayerTest, ATokenFillFollowsTheColourTokensTheThemeShares) {
  Create();
  SetSrc("https://example.test/a.mp4");
  Open();
  ASSERT_NE(Fake(), nullptr);
  EXPECT_EQ(Fake()->Config().display.fill.colour, penumbra::VideoColour{});

  const penumbra::VideoColour teal{
      .red = 0, .green = 128, .blue = 128, .alpha = 255};
  Do([&] {
    internal::SetThemePaint(
        *player_,
        {.colours = {{"player.video.backdrop", teal}}, .ambient_filters = {}});
  });
  ASSERT_EQ(Fake()->DisplayUpdates().size(), 1U);
  EXPECT_EQ(Fake()->DisplayUpdates().back().fill.colour, teal);

  Do([&] {
    ASSERT_FALSE(player_->settings()
                     .Set("ui.video.fill.color", std::string("{color.other}"))
                     .has_value());
  });
  ASSERT_EQ(Fake()->DisplayUpdates().size(), 2U);
  EXPECT_EQ(Fake()->DisplayUpdates().back().fill.colour,
            penumbra::VideoColour{});
}

TEST_F(PlayerTest, AnAmbientFillGivesWayToReducedDecoration) {
  Create();
  Do([&] {
    ASSERT_FALSE(player_->settings()
                     .Set("ui.video.fill.mode", std::string("ambient"))
                     .has_value());
  });
  SetSrc("https://example.test/a.mp4");
  Open();
  ASSERT_NE(Fake(), nullptr);
  EXPECT_EQ(Fake()->Config().display.fill.mode,
            penumbra::VideoFillMode::kAmbient);

  Do([&] { internal::SetDecorationReduced(*player_, true); });
  ASSERT_EQ(Fake()->DisplayUpdates().size(), 1U);
  EXPECT_EQ(Fake()->DisplayUpdates().back().fill.mode,
            penumbra::VideoFillMode::kSolid);

  Do([&] { internal::SetDecorationReduced(*player_, false); });
  ASSERT_EQ(Fake()->DisplayUpdates().size(), 2U);
  EXPECT_EQ(Fake()->DisplayUpdates().back().fill.mode,
            penumbra::VideoFillMode::kAmbient);

  if (!kReducedMotionSettingApplies) {
    GTEST_SKIP() << "ui.motion.reduce applies on Linux, macOS and the web";
  }
  Do([&] {
    ASSERT_FALSE(player_->settings()
                     .Set("ui.motion.reduce", std::string("always"))
                     .has_value());
  });
  ASSERT_EQ(Fake()->DisplayUpdates().size(), 3U);
  EXPECT_EQ(Fake()->DisplayUpdates().back().fill.mode,
            penumbra::VideoFillMode::kSolid);
}

TEST_F(PlayerTest, AnAmbientFillFollowsTheNamedFilterStack) {
  Create();
  SetSrc("https://example.test/a.mp4");
  Open();
  ASSERT_NE(Fake(), nullptr);
  penumbra::VideoFilterStack stack;
  stack.blur_percent = 6.0F;
  Do([&] {
    internal::SetThemePaint(
        *player_, {.colours = {}, .ambient_filters = {{"ambient", stack}}});
    ASSERT_FALSE(player_->settings()
                     .Set("ui.video.fill.mode", std::string("ambient"))
                     .has_value());
    ASSERT_FALSE(player_->settings()
                     .Set("ui.video.fill.filter", std::string("ambient"))
                     .has_value());
  });
  ASSERT_FALSE(Fake()->DisplayUpdates().empty());
  EXPECT_EQ(Fake()->DisplayUpdates().back().fill.mode,
            penumbra::VideoFillMode::kAmbient);
  EXPECT_EQ(Fake()->DisplayUpdates().back().fill.filter, stack);

  Do([&] {
    ASSERT_FALSE(player_->settings()
                     .Set("ui.video.fill.filter", std::string("missing"))
                     .has_value());
  });
  EXPECT_EQ(Fake()->DisplayUpdates().back().fill.mode,
            penumbra::VideoFillMode::kSolid);
}

TEST_F(PlayerTest, TheLowMemoryProfileKeepsTheFillSolid) {
  Create();
  Do([&] {
    ASSERT_FALSE(player_->settings()
                     .Set("perf.profile", std::string("low_memory"))
                     .has_value());
    ASSERT_FALSE(player_->settings()
                     .Set("ui.video.fill.mode", std::string("ambient"))
                     .has_value());
  });
  SetSrc("https://example.test/a.mp4");
  Open();
  ASSERT_NE(Fake(), nullptr);
  EXPECT_EQ(Fake()->Config().display.fill.mode,
            penumbra::VideoFillMode::kSolid);
}

TEST_F(PlayerTest, FramesTheRendererDroppedReachTheStatistics) {
  Create();
  SetSrc("https://example.test/a.mp4");
  Open();
  Preroll();
  StartPlayback();
  PortState(PlayerState::kPresenting);
  StatisticsSnapshot snapshot;
  Do([&] { snapshot = player_->Statistics(); });
  ASSERT_TRUE(snapshot.dropped_frames.value.has_value());
  EXPECT_EQ(*snapshot.dropped_frames.value, 0U);
  Do([this] { Fake()->SetDroppedFrames(7); });
  env_.FastForwardBy(absl::Milliseconds(250));
  Do([&] { snapshot = player_->Statistics(); });
  ASSERT_TRUE(snapshot.dropped_frames.value.has_value());
  EXPECT_EQ(*snapshot.dropped_frames.value, 7U);
  Do([this] { Fake()->SetDroppedFrames(9); });
  env_.FastForwardBy(absl::Milliseconds(250));
  Do([&] { snapshot = player_->Statistics(); });
  EXPECT_EQ(*snapshot.dropped_frames.value, 9U);
}

TEST_F(PlayerTest, EveryNewlyDroppedFrameIsReportedAsLateVideo) {
  Create();
  SetSrc("https://example.test/a.mp4");
  Open();
  Preroll();
  StartPlayback();
  PortState(PlayerState::kPresenting);
  const auto reports = [this] {
    std::uint64_t count = 0;
    Do([&] {
      count = internal::ReadPlaybackPressure(*player_).late_video_reports;
    });
    return count;
  };
  EXPECT_EQ(reports(), 0U);
  Do([this] { Fake()->SetDroppedFrames(7); });
  env_.FastForwardBy(absl::Milliseconds(250));
  EXPECT_EQ(reports(), 1U);
  env_.FastForwardBy(absl::Milliseconds(250));
  EXPECT_EQ(reports(), 1U);
  Do([this] { Fake()->SetDroppedFrames(9); });
  env_.FastForwardBy(absl::Milliseconds(250));
  EXPECT_EQ(reports(), 2U);
}

TEST_F(PlayerTest, MemoryPressureConstrainsMemoryUntilItClears) {
  Create();
  SetSrc("https://example.test/a.mp4");
  Open();
  const auto constrained = [this] {
    bool value = false;
    Do([&] {
      value = internal::ReadPlaybackPressure(*player_).memory_constrained;
    });
    return value;
  };
  EXPECT_FALSE(constrained());
  for (const auto pressure : {penumbra::MemoryPressure::kModerate,
                              penumbra::MemoryPressure::kCritical}) {
    Do([&] { ASSERT_TRUE(port_.SignalMemoryPressure(pressure).ok()); });
    env_.FastForwardBy(absl::Milliseconds(1));
    EXPECT_TRUE(constrained());
    Do([&] {
      ASSERT_TRUE(
          port_.SignalMemoryPressure(penumbra::MemoryPressure::kNormal).ok());
    });
    env_.FastForwardBy(absl::Milliseconds(1));
    EXPECT_FALSE(constrained());
  }
}

TEST_F(PlayerTest, StatisticsAreIndependentAcrossPlayerInstances) {
  Create();
  settings::Store preview_settings(settings::GetRegistry(),
                                   settings::Platform::kLinux);
  std::unique_ptr<Player> preview;
  Do([&] { preview = CreateWithSettings(preview_settings); });
  ASSERT_NE(preview, nullptr);

  Do([&] {
    internal::PlayerAccess::ReportMetric(*player_,
                                         observability::PlaybackStart{400});
    internal::PlayerAccess::ReportMetric(*preview,
                                         observability::PlaybackStart{900});
  });

  StatisticsSnapshot main_snapshot;
  StatisticsSnapshot preview_snapshot;
  Do([&] {
    main_snapshot = player_->Statistics();
    preview_snapshot = preview->Statistics();
  });
  ASSERT_TRUE(main_snapshot.average_initial_startup_time_s.value);
  ASSERT_TRUE(preview_snapshot.average_initial_startup_time_s.value);
  EXPECT_DOUBLE_EQ(*main_snapshot.average_initial_startup_time_s.value, 0.4);
  EXPECT_DOUBLE_EQ(*preview_snapshot.average_initial_startup_time_s.value, 0.9);
  Do([&] { preview.reset(); });
}

TEST_F(PlayerTest, QoeSettingDisablesOnlyTheOwningPlayersStatistics) {
  Create();
  settings::Store preview_settings(settings::GetRegistry(),
                                   settings::Platform::kLinux);
  std::unique_ptr<Player> preview;
  Do([&] { preview = CreateWithSettings(preview_settings); });
  ASSERT_NE(preview, nullptr);
  ASSERT_TRUE(
      preview_settings.Set(settings::Layer::kUser, settings::kQoeEnabled, false)
          .ok());

  Do([&] {
    internal::PlayerAccess::ReportMetric(*player_,
                                         observability::PlaybackStart{500});
    internal::PlayerAccess::ReportMetric(*preview,
                                         observability::PlaybackStart{700});
  });

  StatisticsSnapshot main_snapshot;
  StatisticsSnapshot preview_snapshot;
  Do([&] {
    main_snapshot = player_->Statistics();
    preview_snapshot = preview->Statistics();
  });
  ASSERT_TRUE(main_snapshot.average_initial_startup_time_s.value);
  EXPECT_DOUBLE_EQ(*main_snapshot.average_initial_startup_time_s.value, 0.5);
  EXPECT_FALSE(preview_snapshot.average_initial_startup_time_s.value);
  Do([&] { preview.reset(); });
}

TEST_F(PlayerTest, AddTextTrackAddsAnAppGeneratedTrack) {
  Create();
  auto track =
      player_->AddTextTrack(TextTrackKind::kSubtitles, "English", "en");
  ASSERT_NE(track, nullptr);
  EXPECT_EQ(track->label(), "English");
  EXPECT_EQ(track->language(), "en");
  EXPECT_EQ(player_->text_tracks().length(), 1U);
  EXPECT_EQ(player_->text_tracks().item(0), track);
}

TEST_F(PlayerTest, TextTrackListEventsUseThePlayerEventQueue) {
  Create();
  size_t added = 0;
  size_t removed = 0;
  size_t changed = 0;
  Subscription add_listener;
  Subscription remove_listener;
  Subscription change_listener;
  Do([&] {
    add_listener = player_->AddEventListener<TextTrackAddEvent>(
        [&](const TextTrackAddEvent&) { ++added; });
    remove_listener = player_->AddEventListener<TextTrackRemoveEvent>(
        [&](const TextTrackRemoveEvent&) { ++removed; });
    change_listener = player_->AddEventListener<TextTracksChangeEvent>(
        [&](const TextTracksChangeEvent&) { ++changed; });
    static_cast<void>(
        player_->AddTextTrack(TextTrackKind::kSubtitles, "en", "en"));
  });
  EXPECT_EQ(added, 0U);
  EXPECT_EQ(changed, 0U);
  Dispatch();
  EXPECT_EQ(added, 1U);
  EXPECT_EQ(changed, 1U);
  const std::string id = player_->text_tracks().item(0)->id();
  Do([&] { EXPECT_TRUE(player_->text_tracks().Remove(id)); });
  Dispatch();
  EXPECT_EQ(removed, 1U);
  EXPECT_EQ(changed, 2U);
}

TEST_F(PlayerTest, TrackListsExposeTypedInfoAndDispatchListEvents) {
  Create();
  std::vector<std::string> events;
  std::vector<std::string> added_audio_ids;
  size_t audio_changes = 0;
  size_t video_changes = 0;
  Subscription audio_add;
  Subscription audio_remove;
  Subscription video_add;
  Subscription audio_change;
  Subscription video_change;
  Do([&] {
    audio_add = player_->AddEventListener<AudioTrackAddEvent>(
        [&](const AudioTrackAddEvent& event) {
          events.emplace_back(AudioTrackAddEvent::kName);
          added_audio_ids.push_back(event.track_id);
        });
    audio_remove = player_->AddEventListener<AudioTrackRemoveEvent>(
        [&](const AudioTrackRemoveEvent& event) {
          events.emplace_back(AudioTrackRemoveEvent::kName);
          added_audio_ids.push_back(event.track_id);
        });
    video_add = player_->AddEventListener<VideoTrackAddEvent>(
        [&](const VideoTrackAddEvent&) {
          events.emplace_back(VideoTrackAddEvent::kName);
        });
    audio_change = player_->AddEventListener<AudioTracksChangeEvent>(
        [&](const AudioTracksChangeEvent&) { ++audio_changes; });
    video_change = player_->AddEventListener<VideoTracksChangeEvent>(
        [&](const VideoTracksChangeEvent&) { ++video_changes; });
  });

  SetSrc("https://example.test/manifest.mpd");
  Open();
  Dispatch();

  const std::vector<AudioTrack> audio = player_->audio_tracks();
  const std::vector<VideoTrack> video = player_->video_tracks();
  ASSERT_EQ(audio.size(), 2U);
  EXPECT_EQ(audio[0].id, "audio-en");
  EXPECT_EQ(audio[0].kind, AudioTrackKind::kMain);
  EXPECT_EQ(audio[0].label, "English");
  EXPECT_EQ(audio[0].language, "en");
  EXPECT_TRUE(audio[0].enabled);
  EXPECT_FALSE(audio[1].enabled);
  ASSERT_EQ(video.size(), 2U);
  EXPECT_EQ(video[1].height, 720);
  EXPECT_EQ(video[1].bitrate_bps, 1500000);
  EXPECT_TRUE(video[0].selected);
  EXPECT_EQ(added_audio_ids,
            (std::vector<std::string>{"audio-en", "audio-es"}));
  EXPECT_EQ(audio_changes, 1U);
  EXPECT_EQ(video_changes, 1U);
  EXPECT_EQ(events.size(), 4U);

  SetSrc("https://example.test/next.mpd");
  source_->description.audio_tracks.pop_back();
  Open();
  Dispatch();
  EXPECT_EQ(player_->audio_tracks().size(), 1U);
  EXPECT_EQ(added_audio_ids.back(), "audio-es");
  EXPECT_EQ(events.back(), "removetrack");
}

TEST_F(PlayerTest, SourceTrackListUpdatesAfterOpenReplaceThePublishedTracks) {
  Create();
  std::vector<std::string> added;
  std::vector<std::string> removed;
  size_t audio_changes = 0;
  size_t video_changes = 0;
  Subscription audio_add;
  Subscription audio_remove;
  Subscription video_add;
  Subscription video_remove;
  Subscription audio_change;
  Subscription video_change;
  SetSrc("https://example.test/manifest.mpd");
  Open();
  Dispatch();
  Do([&] {
    audio_add = player_->AddEventListener<AudioTrackAddEvent>(
        [&](const AudioTrackAddEvent& event) {
          added.push_back(event.track_id);
        });
    audio_remove = player_->AddEventListener<AudioTrackRemoveEvent>(
        [&](const AudioTrackRemoveEvent& event) {
          removed.push_back(event.track_id);
        });
    video_add = player_->AddEventListener<VideoTrackAddEvent>(
        [&](const VideoTrackAddEvent& event) {
          added.push_back(event.track_id);
        });
    video_remove = player_->AddEventListener<VideoTrackRemoveEvent>(
        [&](const VideoTrackRemoveEvent& event) {
          removed.push_back(event.track_id);
        });
    audio_change = player_->AddEventListener<AudioTracksChangeEvent>(
        [&](const AudioTracksChangeEvent&) { ++audio_changes; });
    video_change = player_->AddEventListener<VideoTracksChangeEvent>(
        [&](const VideoTracksChangeEvent&) { ++video_changes; });
  });

  source_->description.audio_tracks = {{.id = "audio-next",
                                        .kind = AudioTrackKind::kMain,
                                        .label = "English",
                                        .language = "en",
                                        .enabled = true}};
  source_->description.video_tracks = {{.id = "video-next",
                                        .kind = VideoTrackKind::kMain,
                                        .label = "",
                                        .language = "",
                                        .selected = true,
                                        .height = 1080,
                                        .bitrate_bps = 4000000,
                                        .codec = "hvc1.1.6.L120.90"}};
  Do([&] {
    source_->sink->OnTracksChanged(source_->description.audio_tracks,
                                   source_->description.video_tracks);
  });
  Dispatch();

  const std::vector<AudioTrack> audio = player_->audio_tracks();
  const std::vector<VideoTrack> video = player_->video_tracks();
  ASSERT_EQ(audio.size(), 1U);
  EXPECT_EQ(audio.front().id, "audio-next");
  EXPECT_TRUE(audio.front().enabled);
  ASSERT_EQ(video.size(), 1U);
  EXPECT_EQ(video.front().id, "video-next");
  EXPECT_EQ(video.front().height, 1080);
  EXPECT_TRUE(video.front().selected);
  EXPECT_EQ(added, (std::vector<std::string>{"audio-next", "video-next"}));
  EXPECT_EQ(removed.size(), 4U);
  EXPECT_EQ(audio_changes, 1U);
  EXPECT_EQ(video_changes, 1U);
}

TEST_F(PlayerTest, TrackSelectionQueuesOneChangeAndQualityCanBeCleared) {
  Create();
  SetSrc("https://example.test/manifest.mpd");
  Open();
  Dispatch();
  size_t audio_changes = 0;
  size_t video_changes = 0;
  Subscription audio_change;
  Subscription video_change;
  Do([&] {
    audio_change = player_->AddEventListener<AudioTracksChangeEvent>(
        [&](const AudioTracksChangeEvent&) { ++audio_changes; });
    video_change = player_->AddEventListener<VideoTracksChangeEvent>(
        [&](const VideoTracksChangeEvent&) { ++video_changes; });
    EXPECT_TRUE(player_->SelectAudioTrack("audio-es"));
    EXPECT_TRUE(player_->SelectVideoTrack("video-high"));
  });
  EXPECT_EQ(source_->audio_selections, (std::vector<std::string>{"audio-es"}));
  EXPECT_EQ(source_->video_selections,
            (std::vector<std::string>{"video-high"}));
  Dispatch();
  EXPECT_EQ(audio_changes, 1U);
  EXPECT_EQ(video_changes, 1U);
  EXPECT_TRUE(player_->audio_tracks()[1].enabled);
  EXPECT_TRUE(player_->video_tracks()[1].selected);

  Do([&] { EXPECT_TRUE(player_->ClearVideoTrackSelection()); });
  EXPECT_EQ(source_->video_selection_clears, 1U);
  Dispatch();
  EXPECT_EQ(video_changes, 2U);
  EXPECT_TRUE(player_->video_tracks()[0].selected);
}

TEST_F(PlayerTest, TrackChangesAreDeliveredOncePerChangeOnDispatchSequence) {
  Create();
  SetSrc("https://example.test/manifest.mpd");
  Open();
  Dispatch();

  size_t audio_changes = 0;
  size_t video_changes = 0;
  Subscription audio_change;
  Subscription video_change;
  Do([&] {
    audio_change = player_->AddEventListener<AudioTracksChangeEvent>(
        [&](const AudioTracksChangeEvent&) {
          EXPECT_TRUE(sequence_runner_->RunsTasksInCurrentSequence());
          ++audio_changes;
        });
    video_change = player_->AddEventListener<VideoTracksChangeEvent>(
        [&](const VideoTracksChangeEvent&) {
          EXPECT_TRUE(sequence_runner_->RunsTasksInCurrentSequence());
          ++video_changes;
        });
    EXPECT_TRUE(player_->SelectAudioTrack("audio-en"));
    EXPECT_TRUE(player_->SelectVideoTrack("video-low"));
    EXPECT_FALSE(player_->SelectAudioTrack("missing"));
    EXPECT_FALSE(player_->SelectVideoTrack("missing"));
    EXPECT_TRUE(player_->SelectAudioTrack("audio-es"));
    EXPECT_TRUE(player_->SelectAudioTrack("audio-es"));
    EXPECT_TRUE(player_->SelectAudioTrack("audio-en"));
    EXPECT_TRUE(player_->SelectVideoTrack("video-high"));
    EXPECT_TRUE(player_->SelectVideoTrack("video-high"));
    EXPECT_TRUE(player_->SelectVideoTrack("video-low"));
    EXPECT_EQ(audio_changes, 0U);
    EXPECT_EQ(video_changes, 0U);
  });
  Dispatch();
  EXPECT_EQ(audio_changes, 2U);
  EXPECT_EQ(video_changes, 2U);
  Dispatch();
  EXPECT_EQ(audio_changes, 2U);
  EXPECT_EQ(video_changes, 2U);
}

TEST_F(PlayerTest, QualitySelectionCanBeClearedAfterSourceReplacement) {
  Create();
  SetSrc("https://example.test/first.mpd");
  Open();
  Dispatch();

  SetSrc("https://example.test/second.mpd");
  source_->description.video_tracks[0].id = "second-low";
  source_->description.video_tracks[1].id = "second-high";
  Open();
  Dispatch();

  size_t changes = 0;
  Subscription subscription;
  Do([&] {
    subscription = player_->AddEventListener<VideoTracksChangeEvent>(
        [&](const VideoTracksChangeEvent&) { ++changes; });
    EXPECT_TRUE(player_->SelectVideoTrack("second-high"));
    EXPECT_TRUE(player_->ClearVideoTrackSelection());
  });
  Dispatch();
  EXPECT_EQ(source_->video_selection_clears, 1U);
  EXPECT_TRUE(player_->video_tracks()[0].selected);
  EXPECT_FALSE(player_->video_tracks()[1].selected);
  EXPECT_EQ(changes, 2U);
}

TEST_F(PlayerTest, ClearingQualityReflectsTheSourcesAutomaticChoice) {
  Create();
  SetSrc("https://example.test/manifest.mpd");
  source_->description.video_tracks[0].selected = false;
  source_->description.video_tracks[1].selected = true;
  Open();
  Dispatch();

  size_t changes = 0;
  Subscription subscription;
  Do([&] {
    subscription = player_->AddEventListener<VideoTracksChangeEvent>(
        [&](const VideoTracksChangeEvent&) { ++changes; });
    EXPECT_TRUE(player_->SelectVideoTrack("video-high"));
    EXPECT_TRUE(player_->ClearVideoTrackSelection());
  });
  Dispatch();
  EXPECT_TRUE(player_->video_tracks()[0].selected);
  EXPECT_FALSE(player_->video_tracks()[1].selected);
  EXPECT_EQ(changes, 1U);
}

TEST_F(PlayerTest, AdaptiveAudioSwitchKeepsTheVideoPipelineRunning) {
  Create();
  SetSrc("https://example.test/two-language.mpd");
  Open();
  Dispatch();
  ASSERT_EQ(player_->audio_tracks().size(), 2U);
  ASSERT_EQ(player_->video_tracks().size(), 2U);
  const auto count_video_samples = [this] {
    return static_cast<size_t>(std::ranges::count_if(
        Fake()->Samples(), [](const penumbra::EncodedSample& sample) {
          return sample.track_id == test::kVideoTrack;
        }));
  };
  Grant(test::kVideoTrack, 1);
  const size_t before = count_video_samples();
  ASSERT_GT(before, 0U);
  const size_t flushes = Fake()->FlushCalls();
  const penumbra::SeekTicket ticket = Fake()->Ticket();
  Do([&] { EXPECT_TRUE(player_->SelectAudioTrack("audio-es")); });
  Grant(test::kVideoTrack, 1);
  EXPECT_GT(count_video_samples(), before);
  EXPECT_EQ(Fake()->FlushCalls(), flushes);
  EXPECT_EQ(Fake()->Ticket(), ticket);
  EXPECT_TRUE(player_->audio_tracks()[1].enabled);
}

TEST_F(PlayerTest, StartDateAndDateAtAreAbsentBeforeTheSourceOpens) {
  Create();
  Do([&] {
    EXPECT_FALSE(player_->GetStartDate().has_value());
    EXPECT_FALSE(player_->DateAt(0.0).has_value());
  });
  SetSrc("https://example.test/live.m3u8");
  source_->timeline_start = absl::FromUnixMillis(1'704'067'200'375);
  Do([&] {
    EXPECT_FALSE(player_->GetStartDate().has_value());
    EXPECT_FALSE(player_->DateAt(0.0).has_value());
  });
}

TEST_F(PlayerTest, StartDateAndDateAtFollowTheSourceTimeline) {
  Create();
  SetSrc("https://example.test/live.m3u8");
  source_->timeline_start = absl::FromUnixMillis(1'704'067'200'375);
  Open();
  Do([&] {
    const auto start = player_->GetStartDate();
    ASSERT_TRUE(start.has_value());
    EXPECT_EQ(std::chrono::duration_cast<std::chrono::milliseconds>(
                  start->time_since_epoch())
                  .count(),
              1'704'067'200'375);
    const auto later = player_->DateAt(2.625);
    ASSERT_TRUE(later.has_value());
    EXPECT_EQ(std::chrono::duration_cast<std::chrono::milliseconds>(
                  later->time_since_epoch())
                  .count(),
              1'704'067'203'000);
  });
}

TEST_F(PlayerTest, StartDateIsAbsentWithoutWallClockMapping) {
  Create();
  SetSrc("https://example.test/a.mp4");
  Open();
  Do([&] {
    EXPECT_FALSE(player_->GetStartDate().has_value());
    EXPECT_FALSE(player_->DateAt(1.0).has_value());
  });
}

TEST_F(PlayerTest, DateAtRejectsInvalidPositions) {
  Create();
  SetSrc("https://example.test/live.m3u8");
  source_->timeline_start = absl::FromUnixMillis(1'704'067'200'000);
  Open();
  Do([&] {
    EXPECT_FALSE(
        player_->DateAt(std::numeric_limits<double>::quiet_NaN()).has_value());
    EXPECT_FALSE(
        player_->DateAt(std::numeric_limits<double>::infinity()).has_value());
    EXPECT_FALSE(
        player_->DateAt(-std::numeric_limits<double>::infinity()).has_value());
    EXPECT_FALSE(player_->DateAt(-0.0000001).has_value());
    EXPECT_FALSE(
        player_->DateAt(std::numeric_limits<double>::max()).has_value());
  });
}

TEST_F(PlayerTest, DatesOutsideTheSystemClockRangeAreAbsent) {
  using TimePoint = std::chrono::system_clock::time_point;
  Create();
  SetSrc("https://example.test/live.m3u8");
  Open();
  Do([&] {
    source_->timeline_start =
        absl::FromChrono(TimePoint::min()) - absl::Seconds(1);
    EXPECT_FALSE(player_->GetStartDate().has_value());
    source_->timeline_start = absl::FromChrono(TimePoint::max());
    EXPECT_EQ(player_->GetStartDate(), TimePoint::max());
    EXPECT_FALSE(player_->DateAt(1.0).has_value());
  });
}

TEST_F(PlayerTest, AddTextTrackFromUrlLoadsAndParsesItsPayload) {
  Create();
  auto track = player_->AddTextTrackFromUrl(
      "https://example.test/subtitle.data", "English", "en");
  ASSERT_NE(track, nullptr);
  env_.RunUntilIdle();
  ASSERT_EQ(track->cues().size(), 1U);
  EXPECT_EQ(track->cues().front().runs.front().text, "A subtitle");
  EXPECT_EQ(player_->text_tracks().item(0), track);
}

TEST_F(PlayerTest, GivesThePortsSubtitleCharsetConverterToTextTracks) {
  const auto converter =
      std::make_shared<const test::HiraganaSubtitleCharsetConverter>();
  port_.SetSubtitleCharsetConverter(converter);
  text_track_payload_ = "1\n00:00:01,000 --> 00:00:02,000\n\x82\xa0\x82\xa2\n";
  Create();
  auto track = player_->AddTextTrackFromUrl("https://example.test/subtitle.srt",
                                            "Japanese", "ja");
  ASSERT_NE(track, nullptr);
  env_.RunUntilIdle();
  EXPECT_EQ(track->TextEncoding(), "shift_jis");
  ASSERT_EQ(track->cues().size(), 1U);
  EXPECT_EQ(track->cues().front().runs.front().text, "あい");
  EXPECT_GT(converter->CallCount(), 0U);
  SetSrc("https://example.test/a.m3u8");
  ASSERT_EQ(resolved_text_options_.size(), 1U);
  EXPECT_EQ(resolved_text_options_[0].charset_converter, converter);
}

TEST_F(PlayerTest, LeavesTextTracksWithoutAConverterWhenThePortHasNone) {
  text_track_payload_ = "1\n00:00:01,000 --> 00:00:02,000\n\x82\xa0\x82\xa2\n";
  Create();
  auto track = player_->AddTextTrackFromUrl("https://example.test/subtitle.srt",
                                            "Japanese", "ja");
  ASSERT_NE(track, nullptr);
  env_.RunUntilIdle();
  EXPECT_EQ(track->TextEncoding(), "windows-1252");
  EXPECT_FALSE(track->SetEncodingOverride("shift_jis"));
  SetSrc("https://example.test/a.m3u8");
  ASSERT_EQ(resolved_text_options_.size(), 1U);
  EXPECT_EQ(resolved_text_options_[0].charset_converter, nullptr);
}

pipeline::LiveTimeline LiveWindow(int64_t start_s, int64_t edge_s) {
  return {.window_start = penumbra::MediaTime::FromSeconds(start_s),
          .edge = penumbra::MediaTime::FromSeconds(edge_s),
          .target_latency = penumbra::TimeDelta::FromSeconds(6),
          .min_latency = penumbra::TimeDelta::FromSeconds(3),
          .max_latency = penumbra::TimeDelta::FromSeconds(12),
          .min_rate = 0.97,
          .max_rate = 1.03,
          .edge_step = penumbra::TimeDelta::FromSeconds(2),
          .segment_duration = penumbra::TimeDelta::FromSeconds(2),
          .clock_position = std::nullopt};
}

void DescribeLive(pipeline::test::SourceControl& source) {
  source.description.duration = penumbra::MediaTime::Infinite();
  source.description.live = LiveWindow(0, 20);
  source.description.start_position = penumbra::MediaTime::FromSeconds(14);
  source.first_sample_ms = 14000;
}

TEST_F(PlayerTest, SeekToLiveCancelsAPendingAdSnapback) {
  Create();
  SetSrc("https://example.test/live.m3u8");
  DescribeLive(*source_);
  Open();
  Dispatch();
  Do([&] {
    ASSERT_TRUE(player_->SetStitchedAdBreaks(
        {{.id = "a", .start = 5.0, .duration = 2.0}}));
    EXPECT_TRUE(player_->set_current_time(2.0));
  });
  Dispatch();
  Do([&] {
    EXPECT_TRUE(player_->set_current_time(10.0));
    EXPECT_DOUBLE_EQ(player_->current_time(), 5.0);
    EXPECT_TRUE(player_->SeekToLive());
  });
  Do([&] { Fake()->SetMediaTime(penumbra::MediaTime::FromSeconds(15)); });
  Grant(test::kVideoTrack);
  Grant(test::kAudioTrack);
  PortState(penumbra::PlayerState::kReady);
  PortState(penumbra::PlayerState::kPresenting);
  Dispatch();
  ASSERT_FALSE(Fake()->Seeks().empty());
  EXPECT_EQ(Fake()->Seeks().back(), penumbra::MediaTime::FromSeconds(14));
}

TEST_F(PlayerTest, LiveAttributesFollowTheSourceTimeline) {
  Create();
  size_t changes = 0;
  Subscription listener;
  Do([&] {
    listener = player_->AddEventListener<LiveEdgeChangeEvent>(
        [&](const LiveEdgeChangeEvent&) { ++changes; });
  });
  SetSrc("https://example.test/live.m3u8");
  DescribeLive(*source_);
  Open();
  Dispatch();
  EXPECT_EQ(changes, 1U);
  Do([&] {
    EXPECT_TRUE(player_->is_at_live_edge());
    EXPECT_DOUBLE_EQ(player_->current_time(), 14.0);
    EXPECT_TRUE(std::isinf(player_->duration()));
    const TimeRanges seekable = player_->seekable();
    ASSERT_EQ(seekable.length(), 1U);
    EXPECT_DOUBLE_EQ(seekable.start(0), 0.0);
    EXPECT_DOUBLE_EQ(seekable.end(0), 20.0);
    ASSERT_TRUE(player_->live_latency().has_value());
    EXPECT_DOUBLE_EQ(*player_->live_latency(), 6.0);
    ASSERT_TRUE(player_->target_latency().has_value());
    EXPECT_DOUBLE_EQ(*player_->target_latency(), 6.0);

    EXPECT_TRUE(player_->set_current_time(2.0));
    EXPECT_FALSE(player_->is_at_live_edge());
    EXPECT_DOUBLE_EQ(*player_->live_latency(), 18.0);
    EXPECT_DOUBLE_EQ(*player_->target_latency(), 6.0);

    EXPECT_TRUE(player_->SeekToLive());
    EXPECT_TRUE(player_->is_at_live_edge());
    EXPECT_DOUBLE_EQ(player_->current_time(), 14.0);
  });
  Dispatch();
  EXPECT_EQ(changes, 3U);
  ASSERT_GE(Fake()->Seeks().size(), 2U);
  EXPECT_EQ(Fake()->Seeks().back(), penumbra::MediaTime::FromSeconds(14));
}

TEST_F(PlayerTest, LiveAttributesAreAbsentForOnDemandMedia) {
  Create();
  size_t changes = 0;
  Subscription listener;
  Do([&] {
    listener = player_->AddEventListener<LiveEdgeChangeEvent>(
        [&](const LiveEdgeChangeEvent&) { ++changes; });
    EXPECT_FALSE(player_->SeekToLive());
    EXPECT_FALSE(player_->is_at_live_edge());
    EXPECT_FALSE(player_->live_latency().has_value());
    EXPECT_FALSE(player_->target_latency().has_value());
  });
  SetSrc("https://example.test/a.mp4");
  Open();
  Dispatch();
  Do([&] {
    EXPECT_FALSE(player_->SeekToLive());
    EXPECT_FALSE(player_->is_at_live_edge());
    EXPECT_FALSE(player_->live_latency().has_value());
    EXPECT_FALSE(player_->target_latency().has_value());
  });
  EXPECT_EQ(changes, 0U);
  EXPECT_TRUE(Fake()->Seeks().empty());
}

TEST_F(PlayerTest, StitchedAdBreaksMapContentTimeAndTheCurrentBreak) {
  Create();
  SetSrc("https://example.test/stitched.m3u8", 60000);
  Open();
  Do([&] {
    EXPECT_TRUE(player_->SetStitchedAdBreaks(
        {{.id = "mid", .start = 30.0, .duration = 15.0},
         {.id = "pre", .start = 0.0, .duration = 10.0}}));
    EXPECT_EQ(player_->ad_breaks(),
              (std::vector<AdBreakInfo>{AdBreakInfo{.id = "pre",
                                                    .start = 0.0,
                                                    .end = 10.0,
                                                    .content_start = 0.0,
                                                    .content_resume = 0.0},
                                        AdBreakInfo{.id = "mid",
                                                    .start = 30.0,
                                                    .end = 45.0,
                                                    .content_start = 20.0,
                                                    .content_resume = 20.0}}));

    EXPECT_TRUE(player_->set_current_time(5.0));
    EXPECT_DOUBLE_EQ(player_->current_time(), 5.0);
    EXPECT_DOUBLE_EQ(player_->content_time(), 0.0);
    const std::optional<AdBreakInfo> pre = player_->current_ad_break();
    ASSERT_TRUE(pre.has_value());
    EXPECT_EQ(pre->id, "pre");
    EXPECT_DOUBLE_EQ(player_->current_ad_break_time(), 5.0);

    EXPECT_TRUE(player_->set_current_time(40.0));
    EXPECT_DOUBLE_EQ(player_->current_time(), 40.0);
    EXPECT_DOUBLE_EQ(player_->content_time(), 20.0);
    const std::optional<AdBreakInfo> mid = player_->current_ad_break();
    ASSERT_TRUE(mid.has_value());
    EXPECT_EQ(mid->id, "mid");
    EXPECT_DOUBLE_EQ(player_->current_ad_break_time(), 10.0);

    EXPECT_TRUE(player_->set_current_time(50.0));
    EXPECT_DOUBLE_EQ(player_->current_time(), 50.0);
    EXPECT_DOUBLE_EQ(player_->content_time(), 25.0);
    EXPECT_FALSE(player_->current_ad_break().has_value());
    EXPECT_TRUE(std::isnan(player_->current_ad_break_time()));
    EXPECT_DOUBLE_EQ(player_->duration(), 60.0);
  });
}

TEST_F(PlayerTest, ContentTimeEqualsCurrentTimeWithoutAdBreaks) {
  Create();
  Do([&] {
    EXPECT_DOUBLE_EQ(player_->content_time(), player_->current_time());
    EXPECT_TRUE(player_->ad_breaks().empty());
    EXPECT_FALSE(player_->current_ad_break().has_value());
    EXPECT_TRUE(std::isnan(player_->current_ad_break_time()));
  });
  SetSrc("https://example.test/a.mp4");
  Open();
  Do([&] {
    EXPECT_TRUE(player_->set_current_time(2.0));
    EXPECT_DOUBLE_EQ(player_->content_time(), 2.0);
    EXPECT_TRUE(player_->ad_breaks().empty());
    EXPECT_FALSE(player_->current_ad_break().has_value());
  });
}

TEST_F(PlayerTest, InvalidStitchedAdBreaksAreRejectedAndKeepTheOldOnes) {
  Create();
  SetSrc("https://example.test/stitched.m3u8", 60000);
  Open();
  Do([&] {
    ASSERT_TRUE(player_->SetStitchedAdBreaks(
        {{.id = "pre", .start = 0.0, .duration = 10.0}}));
    EXPECT_FALSE(player_->SetStitchedAdBreaks(
        {{.id = "a", .start = 5.0, .duration = 10.0},
         {.id = "b", .start = 10.0, .duration = 10.0}}));
    EXPECT_FALSE(player_->SetStitchedAdBreaks(
        {{.id = "negative", .start = -1.0, .duration = 10.0}}));
    EXPECT_FALSE(player_->SetStitchedAdBreaks(
        {{.id = "nan",
          .start = std::numeric_limits<double>::quiet_NaN(),
          .duration = 10.0}}));
    EXPECT_FALSE(player_->SetStitchedAdBreaks(
        {{.id = "endless",
          .start = 0.0,
          .duration = std::numeric_limits<double>::infinity()}}));
    ASSERT_EQ(player_->ad_breaks().size(), 1U);
    EXPECT_EQ(player_->ad_breaks().front().id, "pre");
    EXPECT_TRUE(player_->SetStitchedAdBreaks({}));
    EXPECT_TRUE(player_->ad_breaks().empty());
  });
}

TEST_F(PlayerTest, LoadingANewSourceClearsStitchedAdBreaks) {
  Create();
  SetSrc("https://example.test/stitched.m3u8", 60000);
  Open();
  Do([&] {
    ASSERT_TRUE(player_->SetStitchedAdBreaks(
        {{.id = "pre", .start = 0.0, .duration = 10.0}}));
  });
  SetSrc("https://example.test/a.mp4");
  Open();
  Do([&] { EXPECT_TRUE(player_->ad_breaks().empty()); });
}

class FixedOffsetMapping final : public AdTimeMapping {
 public:
  bool has_mapping = true;

  [[nodiscard]] bool HasMapping() const override { return has_mapping; }

  [[nodiscard]] double ContentTimeForStreamTime(
      double stream_time) const override {
    if (stream_time < 100.0) {
      return stream_time;
    }
    if (stream_time < 130.0) {
      return 100.0;
    }
    return stream_time - 30.0;
  }

  [[nodiscard]] double StreamTimeForContentTime(
      double content_time) const override {
    return content_time < 100.0 ? content_time : content_time + 30.0;
  }

  [[nodiscard]] std::optional<AdBreakInfo> PreviousBreakForStreamTime(
      double stream_time) const override {
    if (stream_time < 100.0) {
      return std::nullopt;
    }
    return AdBreakInfo{.id = "provider",
                       .start = 100.0,
                       .end = 130.0,
                       .content_start = 100.0,
                       .content_resume = 100.0};
  }
};

class BrokenBreakMapping final : public AdTimeMapping {
 public:
  [[nodiscard]] bool HasMapping() const override { return true; }
  [[nodiscard]] double ContentTimeForStreamTime(
      [[maybe_unused]] double stream_time) const override {
    return std::numeric_limits<double>::quiet_NaN();
  }
  [[nodiscard]] double StreamTimeForContentTime(
      double content_time) const override {
    return content_time;
  }
  [[nodiscard]] std::optional<AdBreakInfo> PreviousBreakForStreamTime(
      [[maybe_unused]] double stream_time) const override {
    return AdBreakInfo{.id = "broken",
                       .start = 20.0,
                       .end = std::numeric_limits<double>::infinity()};
  }
};

TEST_F(PlayerTest, ProviderAdTimeMappingWinsOverStitchedBreaks) {
  Create();
  SetSrc("https://example.test/stitched.m3u8", 200000);
  Open();
  auto mapping = std::make_shared<FixedOffsetMapping>();
  Do([&] {
    ASSERT_FALSE(player_->settings()
                     .Set("ads.seek.play_skipped_breaks", std::string("none"))
                     .has_value());
    ASSERT_TRUE(player_->SetStitchedAdBreaks(
        {{.id = "table", .start = 10.0, .duration = 5.0}}));
    player_->SetAdTimeMapping(mapping);

    EXPECT_TRUE(player_->set_current_time(12.0));
    EXPECT_DOUBLE_EQ(player_->content_time(), 12.0);
    EXPECT_FALSE(player_->current_ad_break().has_value());

    EXPECT_TRUE(player_->set_current_time(110.0));
    EXPECT_DOUBLE_EQ(player_->current_time(), 110.0);
    EXPECT_DOUBLE_EQ(player_->content_time(), 100.0);
    const std::optional<AdBreakInfo> provider = player_->current_ad_break();
    ASSERT_TRUE(provider.has_value());
    EXPECT_EQ(provider->id, "provider");
    EXPECT_DOUBLE_EQ(player_->current_ad_break_time(), 10.0);

    EXPECT_TRUE(player_->set_current_time(150.0));
    EXPECT_DOUBLE_EQ(player_->content_time(), 120.0);
    EXPECT_FALSE(player_->current_ad_break().has_value());

    ASSERT_EQ(player_->ad_breaks().size(), 1U);
    EXPECT_EQ(player_->ad_breaks().front().id, "table");
  });
}

TEST_F(PlayerTest, StitchedBreaksAnswerUntilTheProviderHasAMapping) {
  Create();
  SetSrc("https://example.test/stitched.m3u8", 200000);
  Open();
  auto mapping = std::make_shared<FixedOffsetMapping>();
  mapping->has_mapping = false;
  Do([&] {
    ASSERT_FALSE(player_->settings()
                     .Set("ads.seek.play_skipped_breaks", std::string("none"))
                     .has_value());
    ASSERT_TRUE(player_->SetStitchedAdBreaks(
        {{.id = "table", .start = 10.0, .duration = 5.0}}));
    player_->SetAdTimeMapping(mapping);
    EXPECT_TRUE(player_->set_current_time(12.0));
    EXPECT_DOUBLE_EQ(player_->content_time(), 10.0);
    ASSERT_TRUE(player_->current_ad_break().has_value());
    EXPECT_EQ(player_->current_ad_break()->id, "table");

    mapping->has_mapping = true;
    EXPECT_DOUBLE_EQ(player_->content_time(), 12.0);
    EXPECT_FALSE(player_->current_ad_break().has_value());

    player_->SetAdTimeMapping(nullptr);
    EXPECT_DOUBLE_EQ(player_->content_time(), 10.0);
    ASSERT_TRUE(player_->current_ad_break().has_value());
    EXPECT_EQ(player_->current_ad_break()->id, "table");
  });
}

TEST_F(PlayerTest, ProviderAdTimeMappingWithoutStitchedBreaks) {
  Create();
  SetSrc("https://example.test/stitched.m3u8", 200000);
  Open();
  Do([&] {
    ASSERT_FALSE(player_->settings()
                     .Set("ads.seek.play_skipped_breaks", std::string("none"))
                     .has_value());
    player_->SetAdTimeMapping(std::make_shared<FixedOffsetMapping>());
    EXPECT_TRUE(player_->set_current_time(140.0));
    EXPECT_DOUBLE_EQ(player_->content_time(), 110.0);
    EXPECT_TRUE(player_->ad_breaks().empty());
  });
}

TEST_F(PlayerTest, InvalidProviderBreaksAndTimesAreIgnored) {
  Create();
  SetSrc("https://example.test/stitched.m3u8", 200000);
  Open();
  Do([&] {
    player_->SetAdTimeMapping(std::make_shared<BrokenBreakMapping>());
    EXPECT_TRUE(player_->set_current_time(30.0));
    EXPECT_TRUE(std::isnan(player_->content_time()));
    EXPECT_FALSE(player_->current_ad_break().has_value());
    EXPECT_TRUE(std::isnan(player_->current_ad_break_time()));
  });
}

TEST_F(PlayerTest, LoadingANewSourceClearsTheAdTimeMapping) {
  Create();
  SetSrc("https://example.test/stitched.m3u8", 200000);
  Open();
  Do([&] {
    player_->SetAdTimeMapping(std::make_shared<FixedOffsetMapping>());
  });
  SetSrc("https://example.test/a.mp4", 200000);
  Open();
  Do([&] {
    EXPECT_TRUE(player_->set_current_time(140.0));
    EXPECT_DOUBLE_EQ(player_->content_time(), 140.0);
    EXPECT_FALSE(player_->current_ad_break().has_value());
  });
}

TEST_F(PlayerTest, StitchedLiveContentTimeIsTheCurrentTime) {
  Create();
  SetSrc("https://example.test/live.m3u8");
  DescribeLive(*source_);
  Open();
  Do([&] {
    ASSERT_TRUE(player_->SetStitchedAdBreaks(
        {{.id = "live", .start = 10.0, .duration = 6.0}}));
    EXPECT_DOUBLE_EQ(player_->current_time(), 14.0);
    EXPECT_DOUBLE_EQ(player_->content_time(), 14.0);
    const std::optional<AdBreakInfo> live = player_->current_ad_break();
    ASSERT_TRUE(live.has_value());
    EXPECT_EQ(live->id, "live");
    EXPECT_DOUBLE_EQ(live->content_start, 10.0);
    EXPECT_DOUBLE_EQ(player_->current_ad_break_time(), 4.0);
  });
}

TEST_F(PlayerTest, LiveSettingsApplyOnNextLoad) {
  Create();
  SetSrc("https://example.test/live.m3u8");
  DescribeLive(*source_);
  Open();
  Do([&] {
    ASSERT_EQ(player_->seekable().length(), 1U);
    EXPECT_DOUBLE_EQ(player_->seekable().start(0), 0.0);
    ASSERT_FALSE(
        player_->settings().Set("live.dvr.enabled", false).has_value());
    ASSERT_FALSE(player_->settings()
                     .Set("live.seek_to_live_threshold_ms", std::int64_t{1000})
                     .has_value());
    EXPECT_DOUBLE_EQ(player_->seekable().start(0), 0.0);
  });
  SetSrc("https://example.test/live.m3u8");
  DescribeLive(*source_);
  Open();
  Do([&] {
    ASSERT_EQ(player_->seekable().length(), 1U);
    EXPECT_DOUBLE_EQ(player_->seekable().start(0), 11.0);
    EXPECT_DOUBLE_EQ(player_->seekable().end(0), 20.0);
    EXPECT_TRUE(player_->set_current_time(0.0));
    EXPECT_DOUBLE_EQ(player_->current_time(), 11.0);
    EXPECT_TRUE(player_->is_at_live_edge());
  });
}

TEST_F(PlayerTest,
       FallingBehindTheLiveWindowWarnsAndFollowsTheRecoverySetting) {
  Create();
  std::vector<base::ErrorDetail> warnings;
  Subscription listener;
  Do([&] {
    listener = player_->AddEventListener<WarningEvent>(
        [&](const WarningEvent& event) { warnings.push_back(event.detail); });
    ASSERT_FALSE(
        player_->settings()
            .Set("live.behind_window.recovery", std::string("seek_to_live"))
            .has_value());
  });
  SetSrc("https://example.test/live.m3u8");
  DescribeLive(*source_);
  Open();
  ASSERT_EQ(Fake()->Seeks().size(), 1U);
  const penumbra::MediaTime join = Fake()->Seeks().front();
  Preroll();
  StartPlayback();
  PortState(PlayerState::kPresenting);
  Do([this] {
    Fake()->SetMediaTime(penumbra::MediaTime::FromSeconds(14));
    player_->Pause();
    source_->sink->OnLiveTimelineChanged(LiveWindow(40, 60));
  });
  Dispatch();
  EXPECT_TRUE(warnings.empty());
  EXPECT_EQ(Fake()->Seeks(), std::vector<penumbra::MediaTime>{join});
  Do([&] { EXPECT_FALSE(player_->is_at_live_edge()); });

  StartPlayback();
  Dispatch();
  ASSERT_EQ(warnings.size(), 1U);
  EXPECT_EQ(warnings.front().code, base::ErrorCode::kLiveBehindWindow);
  EXPECT_EQ(warnings.front().context.at("policy"), "seek_to_live");
  ASSERT_EQ(Fake()->Seeks().size(), 2U);
  EXPECT_EQ(Fake()->Seeks().back(), penumbra::MediaTime::FromSeconds(54));
  Do([&] {
    EXPECT_TRUE(player_->is_at_live_edge());
    EXPECT_DOUBLE_EQ(player_->current_time(), 54.0);
    EXPECT_FALSE(player_->error().has_value());
  });
}

TEST_F(PlayerTest, DurationIsNanBeforeMetadata) {
  Create();
  EXPECT_TRUE(std::isnan(player_->duration()));
  SetSrc("https://example.test/a.mp4");
  EXPECT_TRUE(std::isnan(player_->duration()));
  Open();
  EXPECT_EQ(player_->duration(), 3.0);
}

TEST_F(PlayerTest, DurationIsInfinityWhenTheStreamIsUnbounded) {
  Create();
  SetSrc("https://example.test/live.m3u8");
  source_->description.duration = penumbra::MediaTime::Infinite();
  Open();
  EXPECT_TRUE(std::isinf(player_->duration()));
  EXPECT_GT(player_->duration(), 0.0);
  EXPECT_EQ(player_->seekable().length(), 0U);
}

TEST_F(PlayerTest, SettingSrcRunsTheLoadAlgorithm) {
  Create();
  SetSrc("https://example.test/a.mp4");
  EXPECT_EQ(player_->src(), "https://example.test/a.mp4");
  EXPECT_EQ(resolved_,
            (std::vector<std::string>{"https://example.test/a.mp4"}));
  EXPECT_EQ(player_->network_state(), NetworkState::kLoading);
  Do([this] { player_->Load(); });
  EXPECT_EQ(resolved_.size(), 2U);
}

TEST_F(PlayerTest, ReplacingTheSourceBeforeSelectionResolvesOnlyTheLastUrl) {
  Create();
  source_ = std::make_shared<pipeline::test::SourceControl>();
  Do([this] {
    player_->set_src("https://example.test/first.mp4");
    player_->set_src("https://example.test/second.mp4");
    EXPECT_TRUE(resolved_.empty());
    EXPECT_EQ(player_->network_state(), NetworkState::kNoSource);
  });
  EXPECT_EQ(resolved_,
            (std::vector<std::string>{"https://example.test/second.mp4"}));
  EXPECT_TRUE(source_->opened);
}

TEST_F(PlayerTest, DestroyingThePlayerCancelsPendingSelection) {
  Create();
  Do([this] {
    player_->set_src("https://example.test/media.mp4");
    player_.reset();
  });
  EXPECT_TRUE(resolved_.empty());
  EXPECT_EQ(notifications_, 0U);
}

TEST_F(PlayerTest, PlayBeforeSelectionOpensTheSourceWithPreloadNone) {
  Create();
  source_ = std::make_shared<pipeline::test::SourceControl>();
  Do([this] {
    player_->set_preload(Preload::kNone);
    player_->set_src("https://example.test/media.mp4");
    player_->Play([](const PlayResult&) {});
    EXPECT_FALSE(source_->opened);
  });
  EXPECT_TRUE(source_->opened);
  EXPECT_EQ(player_->network_state(), NetworkState::kLoading);
}

TEST_F(PlayerTest, AudioPreferencesArePassedToTheAdaptiveSourceOnLoad) {
  Create();
  Do([this] {
    ASSERT_FALSE(player_->settings()
                     .Set("tracks.audio.preferred_languages",
                          std::vector<std::string>{"es-MX", "en"})
                     .has_value());
    ASSERT_FALSE(player_->settings()
                     .Set("tracks.audio.prefer_descriptions", true)
                     .has_value());
  });
  SetSrc("https://example.test/a.m3u8");
  EXPECT_EQ(resolved_audio_languages_,
            (std::vector<std::string>{"es-MX", "en"}));
  EXPECT_TRUE(resolved_prefer_descriptions_);
}

TEST_F(PlayerTest, EmptyLanguageSettingFallsBackToThePlatformLocale) {
  Create();
  port_.SetAudioPreferences({.preferred_languages = {"es-419", "en-GB"},
                             .prefers_audio_descriptions = false});
  SetSrc("https://example.test/a.m3u8");
  EXPECT_EQ(resolved_audio_languages_,
            (std::vector<std::string>{"es-419", "en-GB"}));
  EXPECT_FALSE(resolved_prefer_descriptions_);
}

TEST_F(PlayerTest, ExplicitLanguageSettingOverridesThePlatformLocale) {
  Create();
  port_.SetAudioPreferences(
      {.preferred_languages = {"es-419"}, .prefers_audio_descriptions = false});
  Do([this] {
    ASSERT_FALSE(player_->settings()
                     .Set("tracks.audio.preferred_languages",
                          std::vector<std::string>{"fr"})
                     .has_value());
  });
  SetSrc("https://example.test/a.m3u8");
  EXPECT_EQ(resolved_audio_languages_, (std::vector<std::string>{"fr"}));
}

TEST_F(PlayerTest, PlatformAudioDescriptionPreferenceCombinesWithTheSetting) {
  Create();
  port_.SetAudioPreferences(
      {.preferred_languages = {}, .prefers_audio_descriptions = true});
  SetSrc("https://example.test/a.m3u8");
  EXPECT_TRUE(resolved_prefer_descriptions_);
  EXPECT_TRUE(resolved_audio_languages_.empty());
}

TEST_F(PlayerTest, AudioDescriptionSettingHoldsWithoutAPlatformPreference) {
  Create();
  Do([this] {
    ASSERT_FALSE(player_->settings()
                     .Set("tracks.audio.prefer_descriptions", true)
                     .has_value());
  });
  SetSrc("https://example.test/a.m3u8");
  EXPECT_TRUE(resolved_prefer_descriptions_);
}

TEST_F(PlayerTest, LoadPassesCmcdOptionsToResolver) {
  Create();
  SetSrc("https://example.test/a.m3u8");
  ASSERT_EQ(resolved_cmcd_.size(), 1U);
  EXPECT_FALSE(resolved_cmcd_[0].enabled);
  Do([this] {
    ASSERT_FALSE(player_->settings().Set("network.cmcd.enabled", true));
    ASSERT_FALSE(
        player_->settings().Set("network.cmcd.mode", std::string("query")));
    player_->Load();
  });
  ASSERT_EQ(resolved_cmcd_.size(), 2U);
  EXPECT_FALSE(resolved_cmcd_[0].enabled);
  EXPECT_TRUE(resolved_cmcd_[1].enabled);
  EXPECT_TRUE(resolved_cmcd_[1].query);
  Do([this] {
    ASSERT_FALSE(player_->settings().Set("network.cmcd.enabled", false));
    player_->Load();
  });
  ASSERT_EQ(resolved_cmcd_.size(), 3U);
  EXPECT_FALSE(resolved_cmcd_[2].enabled);
}

TEST_F(PlayerTest, AppliesLiveCeaDefaultsOnlyForExplicitUserOptIn) {
  Create();
  SetSrc("https://example.test/a.m3u8");
  ASSERT_EQ(resolved_text_options_.size(), 1U);
  const std::shared_ptr<internal::CeaCaptionSelection> selection =
      resolved_text_options_[0].cea_selection;
  ASSERT_NE(selection, nullptr);
  std::shared_ptr<TextTrack> cc1;
  std::shared_ptr<TextTrack> cc3;
  std::shared_ptr<TextTrack> service2;
  Do([&] {
    cc1 = player_->AddTextTrack(TextTrackKind::kCaptions, "CC1", "");
    cc3 = player_->AddTextTrack(TextTrackKind::kCaptions, "CC3", "");
    service2 = player_->AddTextTrack(TextTrackKind::kCaptions, "SERVICE2", "");
    selection->AddCandidate(false, 1, cc1);
    selection->AddCandidate(false, 3, cc3);
    selection->AddCandidate(true, 2, service2);
    ASSERT_FALSE(player_->settings().Set("text.enabled", true));
  });
  EXPECT_EQ(cc1->mode(), TextTrackMode::kDisabled);

  Do([&] { ASSERT_FALSE(player_->settings().SetUser("text.enabled", true)); });
  EXPECT_EQ(cc1->mode(), TextTrackMode::kShowing);

  Do([&] {
    ASSERT_FALSE(player_->settings().Set("text.cea608.default_channel",
                                         std::string("cc3")));
  });
  EXPECT_EQ(cc1->mode(), TextTrackMode::kDisabled);
  EXPECT_EQ(service2->mode(), TextTrackMode::kShowing);
  EXPECT_EQ(cc3->mode(), TextTrackMode::kDisabled);

  Do([&] {
    ASSERT_FALSE(player_->settings().Set("text.cea708.prefer_over_608", false));
  });
  EXPECT_EQ(service2->mode(), TextTrackMode::kDisabled);
  EXPECT_EQ(cc3->mode(), TextTrackMode::kShowing);

  Do([&] {
    ASSERT_FALSE(
        player_->settings().Set("text.auto_select", std::string("none")));
  });
  EXPECT_EQ(cc3->mode(), TextTrackMode::kDisabled);

  Do([&] {
    ASSERT_FALSE(
        player_->settings().Set("text.auto_select", std::string("forced")));
  });
  EXPECT_EQ(cc3->mode(), TextTrackMode::kShowing);
  Do([&] { ASSERT_FALSE(player_->settings().ResetUser("text.enabled")); });
  EXPECT_EQ(cc3->mode(), TextTrackMode::kDisabled);
  EXPECT_EQ(resolved_text_options_.size(), 1U);
}

TEST_F(PlayerTest, LoadPassesCmcdContentIdToResolver) {
  Create();
  SetSrc("https://example.test/a.m3u8");
  ASSERT_EQ(resolved_cmcd_.size(), 1U);
  EXPECT_TRUE(resolved_cmcd_[0].content_id.empty());
  Do([this] {
    ASSERT_FALSE(player_->settings().Set("network.cmcd.content_id",
                                         std::string("episode-1")));
    player_->Load();
  });
  ASSERT_EQ(resolved_cmcd_.size(), 2U);
  EXPECT_EQ(resolved_cmcd_[1].content_id, "episode-1");
}

TEST_F(PlayerTest, MpdLimitIsCapturedAtLoad) {
  Create();
  source_ = std::make_shared<pipeline::test::SourceControl>();
  Do([this] {
    ASSERT_FALSE(
        player_->settings().Set("dash.mpd.max_bytes", std::int64_t{65536}));
    player_->set_src("https://example.test/manifest.mpd");
    ASSERT_FALSE(
        player_->settings().Set("dash.mpd.max_bytes", std::int64_t{131072}));
  });
  ASSERT_EQ(resolved_mpd_limits_.size(), 1U);
  EXPECT_EQ(resolved_mpd_limits_[0], 65536U);
  Do([this] { player_->Load(); });
  ASSERT_EQ(resolved_mpd_limits_.size(), 2U);
  EXPECT_EQ(resolved_mpd_limits_[1], 131072U);
}

TEST_F(PlayerTest, LoadWithoutSrcSelectsNoResource) {
  Create();
  Do([this] { player_->Load(); });
  EXPECT_TRUE(resolved_.empty());
  EXPECT_EQ(player_->network_state(), NetworkState::kEmpty);
  EXPECT_FALSE(player_->error().has_value());
}

TEST_F(PlayerTest, AnEmptySrcFailsAsUnsupported) {
  Create();
  SetSrc("");
  EXPECT_TRUE(resolved_.empty());
  ASSERT_TRUE(player_->error().has_value());
  EXPECT_EQ(player_->error()->code(), MediaErrorCode::kSrcNotSupported);
  EXPECT_EQ(player_->network_state(), NetworkState::kNoSource);
}

TEST_F(PlayerTest, LoadClearsTheError) {
  Create();
  SetSrc("");
  ASSERT_TRUE(player_->error().has_value());
  SetSrc("https://example.test/a.mp4");
  EXPECT_FALSE(player_->error().has_value());
}

TEST_F(PlayerTest, CurrentTimeSetBeforeMetadataIsTheDefaultStartPosition) {
  Create();
  SetSrc("https://example.test/a.mp4");
  double time = -1.0;
  Do([&] { EXPECT_TRUE(player_->set_current_time(1.5)); });
  Do([&] { time = player_->current_time(); });
  EXPECT_EQ(time, 1.5);
  EXPECT_EQ(player_->ready_state(), ReadyState::kHaveNothing);
  Open();
  EXPECT_TRUE(player_->seeking());
  Do([&] { time = player_->current_time(); });
  EXPECT_EQ(time, 1.5);
}

TEST_F(PlayerTest, CurrentTimeRejectsNonFiniteValues) {
  Create();
  Do([this] {
    EXPECT_FALSE(player_->set_current_time(std::nan("")));
    EXPECT_FALSE(
        player_->set_current_time(std::numeric_limits<double>::infinity()));
    EXPECT_FALSE(player_->FastSeek(std::nan("")));
  });
}

TEST_F(PlayerTest, SeekingUpdatesPositionAndSeekingAtOnce) {
  Create();
  SetSrc("https://example.test/a.mp4");
  Open();
  Preroll();
  double time = 0.0;
  Do([&] { EXPECT_TRUE(player_->set_current_time(2.0)); });
  EXPECT_TRUE(player_->seeking());
  Do([&] { time = player_->current_time(); });
  EXPECT_EQ(time, 2.0);
}

TEST_F(PlayerTest, FastSeekSeeksLikeTheCurrentTimeSetter) {
  Create();
  SetSrc("https://example.test/a.mp4");
  Open();
  Preroll();
  double time = 0.0;
  Do([&] { EXPECT_TRUE(player_->FastSeek(1.0)); });
  EXPECT_TRUE(player_->seeking());
  Do([&] { time = player_->current_time(); });
  EXPECT_EQ(time, 1.0);
}

TEST_F(PlayerTest, FastSeekUsesTheConfiguredKeyframeSnapPolicy) {
  options_.fast_seek_snap = FastSeekSnap::kNearest;
  Create();
  SetSrc("https://example.test/a.mp4");
  Open();
  Preroll();
  source_->keyframe_interval_ms = 1000;
  Do([&] { EXPECT_TRUE(player_->FastSeek(1.6)); });
  EXPECT_EQ(Fake()->Seeks().back(), penumbra::MediaTime::FromSeconds(2));
}

TEST_F(PlayerTest, FastSeekFollowsLiveChangesToTheSnapSetting) {
  Create();
  ASSERT_NE(player_, nullptr);
  SetSrc("https://example.test/a.mp4");
  Open();
  Preroll();
  source_->keyframe_interval_ms = 1000;
  Do([&] { EXPECT_TRUE(player_->FastSeek(1.6)); });
  EXPECT_EQ(Fake()->Seeks().back(), penumbra::MediaTime::FromSeconds(1));
  Do([this] {
    ASSERT_FALSE(player_->settings().Set("playback.seek.fast_mode_snap",
                                         std::string("nearest")));
  });
  Do([&] { EXPECT_TRUE(player_->FastSeek(1.6)); });
  EXPECT_EQ(Fake()->Seeks().back(), penumbra::MediaTime::FromSeconds(2));
  Do([this] {
    ASSERT_FALSE(player_->settings().Set("playback.seek.fast_mode_snap",
                                         std::string("previous")));
  });
  Do([&] { EXPECT_TRUE(player_->FastSeek(1.6)); });
  EXPECT_EQ(Fake()->Seeks().back(), penumbra::MediaTime::FromSeconds(1));
}

TEST_F(PlayerTest, TheSnapSettingOverridesTheConstructionDefault) {
  options_.fast_seek_snap = FastSeekSnap::kNearest;
  Create();
  ASSERT_NE(player_, nullptr);
  SetSrc("https://example.test/a.mp4");
  Open();
  Preroll();
  source_->keyframe_interval_ms = 1000;
  Do([&] {
    const auto value = player_->settings().Get("playback.seek.fast_mode_snap");
    ASSERT_TRUE(value.has_value());
    EXPECT_EQ(std::get<std::string>(*value), "nearest");
    EXPECT_TRUE(player_->FastSeek(1.6));
  });
  EXPECT_EQ(Fake()->Seeks().back(), penumbra::MediaTime::FromSeconds(2));
  Do([this] {
    ASSERT_FALSE(player_->settings().Set("playback.seek.fast_mode_snap",
                                         std::string("previous")));
    EXPECT_TRUE(player_->FastSeek(1.6));
  });
  EXPECT_EQ(Fake()->Seeks().back(), penumbra::MediaTime::FromSeconds(1));
}

TEST_F(PlayerTest, ASnapSettingChangeAppliesToAFastSeekInTheSameTask) {
  Create();
  ASSERT_NE(player_, nullptr);
  SetSrc("https://example.test/a.mp4");
  Open();
  Preroll();
  source_->keyframe_interval_ms = 1000;
  Do([this] {
    ASSERT_FALSE(player_->settings().Set("playback.seek.fast_mode_snap",
                                         std::string("nearest")));
    EXPECT_TRUE(player_->FastSeek(1.6));
  });
  EXPECT_EQ(Fake()->Seeks().back(), penumbra::MediaTime::FromSeconds(2));
  Do([this] {
    ASSERT_FALSE(player_->settings().Set("playback.seek.fast_mode_snap",
                                         std::string("previous")));
    EXPECT_TRUE(player_->FastSeek(1.6));
  });
  EXPECT_EQ(Fake()->Seeks().back(), penumbra::MediaTime::FromSeconds(1));
}

TEST_F(PlayerTest, BufferedFollowsTheSamplesUmbraHolds) {
  Create();
  SetSrc("https://example.test/a.mp4");
  source_->Hold();
  EXPECT_EQ(player_->buffered().length(), 0U);
  Open();
  EXPECT_EQ(player_->buffered().length(), 0U);
  DeliverBatch(test::kVideoTrack, 3);
  DeliverBatch(test::kAudioTrack, 3);
  const TimeRanges ranges = player_->buffered();
  ASSERT_EQ(ranges.length(), 1U);
  EXPECT_EQ(ranges.start(0), 0.0);
  EXPECT_NEAR(ranges.end(0), 0.3, 1e-9);
  EXPECT_TRUE(std::isnan(ranges.start(1)));
}

TEST_F(PlayerTest, BufferedStartsAtTheSeekTarget) {
  Create();
  SetSrc("https://example.test/a.mp4");
  Open();
  Preroll();
  source_->Hold();
  Do([&] { EXPECT_TRUE(player_->set_current_time(1.0)); });
  DeliverBatch(test::kVideoTrack, 3);
  DeliverBatch(test::kAudioTrack, 3);
  const TimeRanges ranges = player_->buffered();
  ASSERT_EQ(ranges.length(), 1U);
  EXPECT_EQ(ranges.start(0), 1.0);
  EXPECT_NEAR(ranges.end(0), 1.3, 1e-9);
}

TEST_F(PlayerTest, SeekableCoversTheKnownDuration) {
  Create();
  SetSrc("https://example.test/a.mp4");
  EXPECT_EQ(player_->seekable().length(), 0U);
  Open();
  const TimeRanges ranges = player_->seekable();
  ASSERT_EQ(ranges.length(), 1U);
  EXPECT_EQ(ranges.start(0), 0.0);
  EXPECT_EQ(ranges.end(0), 3.0);
}

TEST_F(PlayerTest, PlayFailsWithNotSupportedWhenTheSourceCannotBeOpened) {
  Create();
  SetSrc("");
  StartPlayback();
  EXPECT_TRUE(results_.empty());
  Dispatch();
  ASSERT_EQ(results_.size(), 1U);
  EXPECT_EQ(results_[0].code, PlayResultCode::kNotSupported);
  ASSERT_TRUE(results_[0].detail.has_value());
  EXPECT_EQ(results_[0].detail->code, base::ErrorCode::kCodecUnsupported);
}

TEST_F(PlayerTest, PlayFailsWithNotSupportedAfterAnOpenFailure) {
  Create();
  SetSrc("https://example.test/a.mp4");
  Do([this] {
    source_->FailOpen(test::DetailFor(base::ErrorCode::kNetworkRequestFailed));
  });
  StartPlayback();
  Dispatch();
  ASSERT_EQ(results_.size(), 1U);
  EXPECT_EQ(results_[0].code, PlayResultCode::kNotSupported);
  ASSERT_TRUE(results_[0].detail.has_value());
  EXPECT_EQ(results_[0].detail->code, base::ErrorCode::kNetworkRequestFailed);
}

TEST_F(PlayerTest, PlayCallbackRunsOnceFromDispatchEvents) {
  Create();
  SetSrc("https://example.test/a.mp4");
  Open();
  Preroll();
  StartPlayback();
  EXPECT_FALSE(player_->paused());
  EXPECT_TRUE(results_.empty());
  Dispatch();
  ASSERT_EQ(results_.size(), 1U);
  EXPECT_EQ(results_[0].code, PlayResultCode::kOk);
  EXPECT_FALSE(results_[0].detail.has_value());
  Dispatch();
  EXPECT_EQ(results_.size(), 1U);
}

TEST_F(PlayerTest, PauseAbortsAPendingPlay) {
  Create();
  SetSrc("https://example.test/a.mp4");
  Open();
  StartPlayback();
  Do([this] { player_->Pause(); });
  EXPECT_TRUE(player_->paused());
  Dispatch();
  ASSERT_EQ(results_.size(), 1U);
  EXPECT_EQ(results_[0].code, PlayResultCode::kAbort);
}

TEST_F(PlayerTest, LoadAbortsAPendingPlay) {
  Create();
  SetSrc("https://example.test/a.mp4");
  Open();
  StartPlayback();
  Do([this] { player_->Load(); });
  Dispatch();
  ASSERT_EQ(results_.size(), 1U);
  EXPECT_EQ(results_[0].code, PlayResultCode::kAbort);
}

TEST_F(PlayerTest, PlayIsRefusedWhenPlatformPolicyForbidsIt) {
  allow_playback_ = false;
  Create();
  SetSrc("https://example.test/a.mp4");
  Open();
  StartPlayback();
  EXPECT_TRUE(player_->paused());
  Dispatch();
  ASSERT_EQ(results_.size(), 1U);
  EXPECT_EQ(results_[0].code, PlayResultCode::kNotAllowed);
}

TEST_F(PlayerTest, PlayCallbackIsDestroyedWithoutRunningWhenThePlayerGoes) {
  Create();
  SetSrc("https://example.test/a.mp4");
  Open();
  StartPlayback();
  Destroy();
  EXPECT_TRUE(results_.empty());
}

TEST_F(PlayerTest, DestroyingThePlayerFromACallbackDropsTheRestOfTheQueue) {
  Create();
  SetSrc("https://example.test/a.mp4");
  Open();
  int calls = 0;
  Do([&] {
    player_->Play([&](const PlayResult&) {
      ++calls;
      player_.reset();
    });
    player_->Play([&](const PlayResult&) { ++calls; });
  });
  Preroll();
  Do([&] {
    if (player_ != nullptr) {
      player_->DispatchEvents();
    }
  });
  EXPECT_EQ(calls, 1);
  EXPECT_EQ(player_, nullptr);
}

TEST_F(PlayerTest, EventsAvailableHookRunsWhenTheQueueBecomesNonEmpty) {
  Create();
  EXPECT_EQ(notifications_, 0U);
  SetSrc("https://example.test/a.mp4");
  EXPECT_EQ(notifications_, 1U);
  Open();
  EXPECT_EQ(notifications_, 1U);
  Dispatch();
  Preroll();
  EXPECT_EQ(notifications_, 2U);
}

TEST_F(PlayerTest, PlaybackRateAcceptsNonNegativeFiniteValues) {
  Create();
  SetSrc("https://example.test/a.mp4");
  Do([this] {
    EXPECT_TRUE(player_->set_playback_rate(2.0));
    EXPECT_FALSE(player_->set_playback_rate(-1.0));
    EXPECT_FALSE(player_->set_playback_rate(std::nan("")));
  });
  EXPECT_EQ(player_->playback_rate(), 2.0);
}

TEST_F(PlayerTest, DefaultPlaybackRateAppliesOnTheNextLoad) {
  Create();
  Do([this] {
    EXPECT_TRUE(player_->set_default_playback_rate(0.5));
    EXPECT_FALSE(player_->set_default_playback_rate(-0.5));
  });
  EXPECT_EQ(player_->default_playback_rate(), 0.5);
  EXPECT_EQ(player_->playback_rate(), 1.0);
  SetSrc("https://example.test/a.mp4");
  EXPECT_EQ(player_->playback_rate(), 0.5);
}

TEST_F(PlayerTest, VolumeIsLimitedToTheUnitInterval) {
  Create();
  Do([this] {
    EXPECT_TRUE(player_->set_volume(0.25));
    EXPECT_FALSE(player_->set_volume(1.5));
    EXPECT_FALSE(player_->set_volume(-0.1));
    EXPECT_FALSE(player_->set_volume(std::nan("")));
  });
  EXPECT_EQ(player_->volume(), 0.25);
}

TEST_F(PlayerTest, MutedKeepsTheVolume) {
  Create();
  Do([this] {
    player_->set_muted(true);
    EXPECT_TRUE(player_->set_volume(0.5));
  });
  EXPECT_TRUE(player_->muted());
  EXPECT_EQ(player_->volume(), 0.5);
  Do([this] { player_->set_muted(false); });
  EXPECT_FALSE(player_->muted());
}

TEST_F(PlayerTest, FlagsAndHintsRoundTrip) {
  Create();
  Do([this] {
    player_->set_autoplay(true);
    player_->set_loop(true);
    player_->set_preload(Preload::kAuto);
    player_->set_preserves_pitch(false);
  });
  EXPECT_TRUE(player_->autoplay());
  EXPECT_TRUE(player_->loop());
  EXPECT_EQ(player_->preload(), Preload::kAuto);
  EXPECT_FALSE(player_->preserves_pitch());
}

TEST_F(PlayerTest, AutoplayStartsPlaybackWhenEnoughDataIsBuffered) {
  Create();
  Do([this] { player_->set_autoplay(true); });
  SetSrc("https://example.test/a.mp4");
  Open();
  Preroll(4);
  EXPECT_FALSE(player_->paused());
  EXPECT_EQ(player_->ready_state(), ReadyState::kHaveEnoughData);
}

TEST_F(PlayerTest, ReadyStateRisesWithTheBufferedData) {
  Create();
  SetSrc("https://example.test/a.mp4");
  EXPECT_EQ(player_->ready_state(), ReadyState::kHaveNothing);
  Open();
  EXPECT_EQ(player_->ready_state(), ReadyState::kHaveMetadata);
  Preroll();
  EXPECT_GE(player_->ready_state(), ReadyState::kHaveFutureData);
}

TEST_F(PlayerTest, IntegratorSettingChangesBufferingBehaviour) {
  Create();
  ASSERT_NE(player_, nullptr);
  Do([this] {
    EXPECT_FALSE(player_->settings()
                     .Set("buffer.start_threshold_ms", std::int64_t{10000})
                     .has_value());
  });
  SetSrc("https://example.test/a.mp4", 60000);
  source_->Hold();
  Open();
  DeliverQueued();
  PortState(penumbra::PlayerState::kReady);
  EXPECT_LT(player_->ready_state(), ReadyState::kHaveFutureData);
}

TEST_F(PlayerTest, UserSettingControlsBufferingOverLaterIntegratorSetting) {
  Create();
  ASSERT_NE(player_, nullptr);
  Do([this] {
    ASSERT_TRUE(internal::SettingsAccess::SetUserFromString(
                    player_->settings(), "buffer.start_threshold_ms", "10000")
                    .ok());
    ASSERT_FALSE(player_->settings()
                     .Set("buffer.start_threshold_ms", std::int64_t{0})
                     .has_value());
  });
  SetSrc("https://example.test/a.mp4", 60000);
  source_->Hold();
  Open();
  DeliverQueued();
  PortState(penumbra::PlayerState::kReady);
  EXPECT_LT(player_->ready_state(), ReadyState::kHaveFutureData);
}

TEST_F(PlayerTest, TypedUserCaptionPreferencesAreExplicitAndValidated) {
  Create();
  ASSERT_NE(player_, nullptr);
  Do([this] {
    auto& settings = player_->settings();
    ASSERT_FALSE(settings.Set("text.font_size_percent", std::int64_t{150}));
    EXPECT_FALSE(internal::SettingsAccess::Snapshot(settings).IsExplicitlySet(
        settings::kTextFontSizePercent));
    ASSERT_FALSE(settings.SetUser("text.font_size_percent", std::int64_t{100}));
    auto snapshot = internal::SettingsAccess::Snapshot(settings);
    EXPECT_TRUE(snapshot.IsExplicitlySet(settings::kTextFontSizePercent));
    EXPECT_EQ(snapshot.Get(settings::kTextFontSizePercent), 100);
    ASSERT_FALSE(settings.Set("text.font_size_percent", std::int64_t{200}));
    EXPECT_EQ(settings.Get("text.font_size_percent"),
              SettingValue(std::int64_t{100}));
    EXPECT_TRUE(settings.SetUser("text.font_size_percent", std::int64_t{0}));
    EXPECT_TRUE(settings.SetUser("text.font_size_percent", std::string("100")));
    EXPECT_TRUE(settings.SetUser("missing.key", true));
    snapshot = internal::SettingsAccess::Snapshot(settings);
    EXPECT_TRUE(snapshot.IsExplicitlySet(settings::kTextFontSizePercent));
    EXPECT_EQ(snapshot.Get(settings::kTextFontSizePercent), 100);
  });
}

TEST_F(PlayerTest, TypedUserSettingUpdatesPlaybackConfiguration) {
  Create();
  ASSERT_NE(player_, nullptr);
  Do([this] {
    ASSERT_FALSE(player_->settings().SetUser("buffer.start_threshold_ms",
                                             std::int64_t{10000}));
    ASSERT_FALSE(
        player_->settings().Set("buffer.start_threshold_ms", std::int64_t{0}));
  });
  SetSrc("https://example.test/a.mp4", 60000);
  source_->Hold();
  Open();
  DeliverQueued();
  PortState(penumbra::PlayerState::kReady);
  EXPECT_LT(player_->ready_state(), ReadyState::kHaveFutureData);
}

TEST_F(PlayerTest, ResetUserPreferenceRestoresLowerLayerAndExplicitState) {
  Create();
  ASSERT_NE(player_, nullptr);
  Do([this] {
    auto& settings = player_->settings();
    ASSERT_FALSE(settings.Set("text.font_size_percent", std::int64_t{150}));
    ASSERT_FALSE(settings.SetUser("text.font_size_percent", std::int64_t{100}));
    ASSERT_FALSE(settings.SetUser("text.text_colour", std::string("#112233")));
    const auto error = settings.ResetUser("missing.key");
    ASSERT_TRUE(error.has_value());
    EXPECT_EQ(error->code, base::ErrorCode::kSettingsInvalid);
    EXPECT_TRUE(internal::SettingsAccess::Snapshot(settings).IsExplicitlySet(
        settings::kTextFontSizePercent));
    ASSERT_FALSE(settings.ResetUser("text.font_size_percent"));
    const auto snapshot = internal::SettingsAccess::Snapshot(settings);
    EXPECT_FALSE(snapshot.IsExplicitlySet(settings::kTextFontSizePercent));
    EXPECT_TRUE(snapshot.IsExplicitlySet(settings::kTextTextColour));
    EXPECT_EQ(settings.Get("text.font_size_percent"),
              SettingValue(std::int64_t{150}));
    EXPECT_FALSE(settings.ResetUser("text.font_size_percent"));
  });
}

TEST_F(PlayerTest, ResetUserSettingUpdatesPlaybackConfiguration) {
  Create();
  ASSERT_NE(player_, nullptr);
  Do([this] {
    ASSERT_FALSE(
        player_->settings().Set("buffer.start_threshold_ms", std::int64_t{0}));
    ASSERT_FALSE(player_->settings().SetUser("buffer.start_threshold_ms",
                                             std::int64_t{10000}));
    ASSERT_FALSE(player_->settings().ResetUser("buffer.start_threshold_ms"));
  });
  SetSrc("https://example.test/a.mp4");
  Open();
  Preroll(2);
  EXPECT_GE(player_->ready_state(), ReadyState::kHaveFutureData);
}

TEST_F(PlayerTest, SettingsRejectUnknownWrongTypeAndOutOfRangeValues) {
  Create();
  ASSERT_NE(player_, nullptr);
  Do([this] {
    EXPECT_TRUE(player_->settings().Set("missing.key", true).has_value());
    EXPECT_TRUE(player_->settings()
                    .Set("buffer.start_threshold_ms", std::string("invalid"))
                    .has_value());
    EXPECT_TRUE(player_->settings()
                    .Set("buffer.start_threshold_ms", std::int64_t{-1})
                    .has_value());
  });
}

TEST_F(PlayerTest, TlsPostQuantumSettingDefaultsToPreferAndAcceptsEachMode) {
  if (!kTlsPostQuantumApplies) {
    GTEST_SKIP() << "network.tls.post_quantum applies on Linux and macOS";
  }
  Create();
  ASSERT_NE(player_, nullptr);
  const auto initial = player_->settings().Get("network.tls.post_quantum");
  ASSERT_TRUE(initial.has_value());
  ASSERT_TRUE(std::holds_alternative<std::string>(*initial));
  EXPECT_EQ(std::get<std::string>(*initial), "prefer");
  for (const std::string mode : {"prefer", "off", "require"}) {
    EXPECT_FALSE(
        player_->settings().Set("network.tls.post_quantum", mode).has_value());
    penumbra::TlsPostQuantumMode expected =
        penumbra::TlsPostQuantumMode::kRequire;
    if (mode == "prefer") {
      expected = penumbra::TlsPostQuantumMode::kPrefer;
    } else if (mode == "off") {
      expected = penumbra::TlsPostQuantumMode::kOff;
    }
    EXPECT_EQ(port_.Http().GetTlsPostQuantumMode(), expected);
  }
  EXPECT_TRUE(player_->settings()
                  .Set("network.tls.post_quantum", std::string("invalid"))
                  .has_value());
}

TEST_F(PlayerTest, EndedIsTrueAfterPlaybackReachesTheEnd) {
  Create();
  SetSrc("https://example.test/a.mp4", 600);
  Open();
  Preroll();
  StartPlayback();
  PortState(PlayerState::kPresenting);
  Grant(test::kVideoTrack);
  Grant(test::kAudioTrack);
  EXPECT_TRUE(player_->ended());
  EXPECT_TRUE(player_->paused());
}

TEST_F(PlayerTest, EndedFollowsLoopAfterPlaybackReachesTheEnd) {
  Create();
  SetSrc("https://example.test/a.mp4", 600);
  Open();
  Preroll();
  StartPlayback();
  PortState(PlayerState::kPresenting);
  Grant(test::kVideoTrack);
  Grant(test::kAudioTrack);
  ASSERT_TRUE(player_->ended());
  double time = 0.0;
  Do([&] {
    player_->set_loop(true);
    time = player_->current_time();
  });
  EXPECT_FALSE(player_->ended());
  EXPECT_TRUE(player_->paused());
  EXPECT_EQ(time, player_->duration());
  Do([this] { player_->set_loop(false); });
  EXPECT_TRUE(player_->ended());
  EXPECT_TRUE(player_->paused());
}

TEST_F(PlayerTest, ErrorCarriesCodeMessageAndDetail) {
  Create();
  SetSrc("https://example.test/a.mp4");
  Do([this] {
    source_->FailOpen(test::DetailFor(base::ErrorCode::kNetworkRequestFailed));
  });
  const std::optional<MediaError> error = player_->error();
  ASSERT_TRUE(error.has_value());
  EXPECT_EQ(error->code(), MediaErrorCode::kSrcNotSupported);
  EXPECT_EQ(error->message().rfind("LUX-1003", 0), 0U);
  EXPECT_EQ(error->detail().code, base::ErrorCode::kNetworkRequestFailed);
  EXPECT_EQ(player_->network_state(), NetworkState::kNoSource);
}

TEST_F(PlayerTest, CreateRejectsAnInvalidPrerollAndAMissingRunner) {
  options_.preroll_ms = 20000;
  Create();
  EXPECT_EQ(player_, nullptr);
  const PlayerOptions options;
  EXPECT_EQ(Player::Create(options), nullptr);
}

TEST_F(PlayerTest, PublicCreateRejectsAnEmptyCaBundlePath) {
  PlayerOptions options;
  options.post_task = [](const std::function<void()>&,
                         std::chrono::microseconds) {};
  options.ca_bundle_path = "";
  EXPECT_EQ(Player::Create(std::move(options)), nullptr);
}

#ifndef LUX_PLAYER_DESKTOP_E2E
TEST_F(PlayerTest, PublicCreateRejectsUnsupportedCaBundle) {
  PlayerOptions options;
  options.post_task = [](const std::function<void()>&,
                         std::chrono::microseconds) {};
  options.ca_bundle_path = "roots.pem";
  EXPECT_EQ(Player::Create(std::move(options)), nullptr);
}
#endif

TEST_F(PlayerTest, CreateRejectsInvalidAudibleRateBounds) {
  options_.minimum_audible_rate = 4.5;
  Create();
  EXPECT_EQ(player_, nullptr);
  options_.minimum_audible_rate = 2.0;
  options_.maximum_audible_rate = 1.0;
  Create();
  EXPECT_EQ(player_, nullptr);
}

#ifdef LUX_PLAYER_DESKTOP_E2E
TEST_F(PlayerTest, PublicCreateBuildsAPlayerThatResolvesSourceProviders) {
  std::vector<std::function<void()>> posted;
  PlayerOptions options;
  options.post_task = [&](std::function<void()> task,
                          std::chrono::microseconds) {
    posted.push_back(std::move(task));
  };
  const std::unique_ptr<Player> player = Player::Create(std::move(options));
  ASSERT_NE(player, nullptr);
  player->set_preload(Preload::kNone);
  player->set_src("https://example.test/a.mp4");
  EXPECT_EQ(player->network_state(), NetworkState::kNoSource);
  for (auto& task : std::exchange(posted, {})) {
    task();
  }
  EXPECT_FALSE(player->error().has_value());
  EXPECT_EQ(player->network_state(), NetworkState::kIdle);
  EXPECT_EQ(player->CanPlayType("video/mp4"), CanPlayTypeResult::kMaybe);
}
#else
#ifndef LUX_PLAYER_APPLE_PORT
TEST_F(PlayerTest, PublicCreateWithoutAPortFailsTheLoadWithASourceError) {
  std::vector<std::function<void()>> posted;
  PlayerOptions options;
  options.post_task = [&](std::function<void()> task,
                          std::chrono::microseconds) {
    posted.push_back(std::move(task));
  };
  const std::unique_ptr<Player> player = Player::Create(std::move(options));
  ASSERT_NE(player, nullptr);
  player->set_preload(Preload::kNone);
  player->set_src("https://example.test/a.mp4");
  EXPECT_EQ(player->network_state(), NetworkState::kNoSource);
  for (auto& task : std::exchange(posted, {})) {
    task();
  }
  const auto& error = player->error();
  ASSERT_TRUE(error.has_value());
  EXPECT_EQ(error->code(), MediaErrorCode::kSrcNotSupported);
  EXPECT_EQ(error->message().rfind("LUX-", 0), 0U);
  EXPECT_EQ(player->network_state(), NetworkState::kNoSource);
}
#endif
#endif

TEST_F(PlayerTest, PublicCreateAppliesLogLevelAndTraceCategories) {
  std::vector<std::function<void()>> posted;
  std::vector<LogRecord> logs;
  std::vector<TraceRecord> traces;
  PlayerOptions options;
  options.post_task = [&](std::function<void()> task,
                          std::chrono::microseconds) {
    posted.push_back(std::move(task));
  };
  options.log_sink = [&logs](const LogRecord& record) {
    logs.push_back(record);
  };
  options.trace_sink = [&traces](const TraceRecord& record) {
    traces.push_back(record);
  };
  const std::unique_ptr<Player> player = Player::Create(std::move(options));
  ASSERT_NE(player, nullptr);
  ASSERT_FALSE(player->settings()
                   .Set("observability.trace.categories",
                        std::vector<std::string>{"player"})
                   .has_value());
  while (!posted.empty()) {
    const std::function<void()> task = std::move(posted.front());
    posted.erase(posted.begin());
    task();
  }
  player->set_src("https://example.test/a.mp4");
  EXPECT_FALSE(logs.empty());
  EXPECT_FALSE(traces.empty());
  EXPECT_EQ(traces.front().category, TraceCategory::kPlayer);
}

TEST_F(PlayerTest, ObservabilitySinksArePerPlayer) {
  std::vector<std::function<void()>> posted;
  std::vector<LogRecord> first_logs;
  PlayerOptions first_options;
  first_options.post_task = [&](std::function<void()> task,
                                std::chrono::microseconds) {
    posted.push_back(std::move(task));
  };
  first_options.log_sink = [&first_logs](const LogRecord& record) {
    first_logs.push_back(record);
  };
  const std::unique_ptr<Player> first =
      Player::Create(std::move(first_options));
  ASSERT_NE(first, nullptr);
  PlayerOptions second_options;
  second_options.post_task = [](const std::function<void()>&,
                                std::chrono::microseconds) {};
  const std::unique_ptr<Player> second =
      Player::Create(std::move(second_options));
  ASSERT_NE(second, nullptr);
  first->set_src("https://example.test/first.mp4");
  const std::size_t first_log_count = first_logs.size();
  second->set_src("https://example.test/second.mp4");
  EXPECT_GT(first_log_count, 0U);
  EXPECT_EQ(first_logs.size(), first_log_count);
}

#ifdef LUX_PLAYER_DESKTOP_E2E
class DrainingAudioSink final : public penumbra::AudioSink {
 public:
  DrainingAudioSink() = default;
  DrainingAudioSink(const DrainingAudioSink&) = delete;
  DrainingAudioSink& operator=(const DrainingAudioSink&) = delete;

  ~DrainingAudioSink() override { static_cast<void>(Stop()); }

  absl::Status Start(penumbra::AudioInfo format,
                     std::shared_ptr<penumbra::AudioSource> audio) override {
    static_cast<void>(format);
    if (audio == nullptr || worker_.joinable()) {
      return absl::InvalidArgumentError("invalid test audio source");
    }
    audio_ = std::move(audio);
    stopping_.store(false);
    worker_ = std::thread([this] {
      std::vector<uint8_t> buffer(8192);
      while (!stopping_.load()) {
        if (audio_->Read(buffer) == 0) {
          std::this_thread::yield();
        }
      }
    });
    return absl::OkStatus();
  }

  absl::StatusOr<penumbra::TimeDelta> GetOutputLatency() const override {
    return penumbra::TimeDelta::Zero();
  }

  absl::Status Stop() override {
    stopping_.store(true);
    if (worker_.joinable()) {
      worker_.join();
    }
    audio_.reset();
    return absl::OkStatus();
  }

 private:
  std::shared_ptr<penumbra::AudioSource> audio_;
  std::atomic<bool> stopping_ = false;
  std::thread worker_;
};

class DrainingVideoSink final : public penumbra::VideoSink {
 public:
  DrainingVideoSink() = default;
  DrainingVideoSink(const DrainingVideoSink&) = delete;
  DrainingVideoSink& operator=(const DrainingVideoSink&) = delete;

  ~DrainingVideoSink() override { static_cast<void>(Stop()); }

  absl::Status Start(
      std::shared_ptr<penumbra::VideoFrameSource> frames) override {
    if (frames == nullptr || worker_.joinable()) {
      return absl::InvalidArgumentError("invalid test video source");
    }
    frames_ = std::move(frames);
    stopping_.store(false);
    worker_ = std::thread([this] {
      const penumbra::MediaTime latest = penumbra::MediaTime::FromMicroseconds(
          std::numeric_limits<int64_t>::max() - 1);
      while (!stopping_.load()) {
        if (!frames_->TakeDueFrame(latest).has_value()) {
          std::this_thread::yield();
        }
      }
    });
    return absl::OkStatus();
  }

  absl::Status SetBounds(penumbra::OutputBounds bounds) override {
    if (bounds.width < 0 || bounds.height < 0) {
      return absl::InvalidArgumentError("invalid test video bounds");
    }
    return absl::OkStatus();
  }

  absl::Status Stop() override {
    stopping_.store(true);
    if (worker_.joinable()) {
      worker_.join();
    }
    frames_.reset();
    return absl::OkStatus();
  }

 private:
  std::shared_ptr<penumbra::VideoFrameSource> frames_;
  std::atomic<bool> stopping_ = false;
  std::thread worker_;
};

struct SteppedAudioDevice {
  void Drain() {
    const std::scoped_lock lock(mutex);
    if (audio != nullptr) {
      std::vector<uint8_t> buffer(4096);
      static_cast<void>(audio->Read(buffer));
    }
  }

  std::vector<int> StartedRates() {
    const std::scoped_lock lock(mutex);
    return rates;
  }

  std::mutex mutex;
  std::shared_ptr<penumbra::AudioSource> audio;
  std::vector<int> rates;
};

class SteppedAudioSink final : public penumbra::AudioSink {
 public:
  explicit SteppedAudioSink(std::shared_ptr<SteppedAudioDevice> device)
      : device_(std::move(device)) {}

  absl::Status Start(penumbra::AudioInfo format,
                     std::shared_ptr<penumbra::AudioSource> audio) override {
    const std::scoped_lock lock(device_->mutex);
    device_->audio = std::move(audio);
    device_->rates.push_back(format.sample_rate);
    return absl::OkStatus();
  }

  absl::StatusOr<penumbra::TimeDelta> GetOutputLatency() const override {
    return penumbra::TimeDelta::Zero();
  }

  absl::Status Stop() override {
    const std::scoped_lock lock(device_->mutex);
    device_->audio.reset();
    return absl::OkStatus();
  }

 private:
  std::shared_ptr<SteppedAudioDevice> device_;
};

class DefaultAudioSinkFactoryReset final {
 public:
  DefaultAudioSinkFactoryReset() = default;
  DefaultAudioSinkFactoryReset(const DefaultAudioSinkFactoryReset&) = delete;
  DefaultAudioSinkFactoryReset& operator=(const DefaultAudioSinkFactoryReset&) =
      delete;

  ~DefaultAudioSinkFactoryReset() {
    penumbra::desktop::SetDefaultAudioSinkFactoryForTesting({});
    penumbra::desktop::SetDefaultVideoSinkFactoryForTesting({});
  }
};

class DefaultDesktopPlayerE2ETest
    : public ::testing::TestWithParam<const char*> {
 protected:
  static PlayerOptions HeadlessOptions(
      const std::shared_ptr<umbra::base::SequencedTaskRunner>& runner) {
    PlayerOptions options;
    options.headless = true;
    options.preroll_ms = 100;
    options.post_task = [runner](std::function<void()> task,
                                 std::chrono::microseconds delay) {
      static_cast<void>(runner->PostDelayedTask(
          std::move(task), absl::Microseconds(delay.count())));
    };
    options.runs_on_sequence = [runner] {
      return runner->RunsTasksInCurrentSequence();
    };
    return options;
  }

  static void InstallDrainingSinks() {
    penumbra::desktop::SetDefaultAudioSinkFactoryForTesting([] {
      return absl::StatusOr<std::unique_ptr<penumbra::AudioSink>>(
          std::make_unique<DrainingAudioSink>());
    });
    penumbra::desktop::SetDefaultVideoSinkFactoryForTesting(
        [](penumbra::OutputMode) {
          return absl::StatusOr<std::unique_ptr<penumbra::VideoSink>>(
              std::make_unique<DrainingVideoSink>());
        });
  }

  static void PlayFixtureToEnd(
      const char* fixture_name, double playback_rate,
      bool preserves_pitch = true,
      const std::vector<std::string>& trace_categories = {}) {
    umbra::base::TestTaskEnvironment environment;
    const auto runner = environment.CreateSequencedTaskRunner(
        umbra::base::TaskPriority::kControl);
    PlayerOptions options = HeadlessOptions(runner);
    const DefaultAudioSinkFactoryReset reset_audio_sink;
    InstallDrainingSinks();
    const auto run_on_sequence = [&environment,
                                  &runner](std::function<void()> task) {
      EXPECT_TRUE(runner->PostTask(std::move(task)));
      environment.RunUntilIdle();
    };
    std::unique_ptr<Player> player;
    run_on_sequence([&player, options = std::move(options)]() mutable {
      player = Player::Create(std::move(options));
    });
    ASSERT_NE(player, nullptr);
    run_on_sequence([&] {
      ASSERT_FALSE(player->settings()
                       .Set("buffer.start_threshold_ms", std::int64_t{100})
                       .has_value());
      ASSERT_FALSE(player->settings()
                       .Set("buffer.rebuffer_threshold_ms", std::int64_t{100})
                       .has_value());
      if (!trace_categories.empty()) {
        ASSERT_FALSE(
            player->settings()
                .Set("observability.trace.categories", trace_categories)
                .has_value());
      }
    });

    bool ended_event = false;
    double ended_position = -1.0;
    Subscription ended;
    const std::filesystem::path path =
        std::filesystem::path(LUX_PROGRESSIVE_FIXTURE_DIR) / fixture_name;
    const std::string url =
        "file://" + std::filesystem::absolute(path).string();
    run_on_sequence([&] {
      ended = player->AddEventListener<EndedEvent>(
          [&ended_event, &ended_position](const EndedEvent& event) {
            ended_event = true;
            ended_position = event.state.current_time;
          });
      player->set_default_playback_rate(playback_rate);
      player->set_src(url);
      player->set_preserves_pitch(preserves_pitch);
      player->Play([](const PlayResult&) {});
      player->set_playback_rate(playback_rate);
    });

    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (!ended_event && std::chrono::steady_clock::now() < deadline) {
      environment.FastForwardBy(absl::Milliseconds(10));
      run_on_sequence([&player] { player->DispatchEvents(); });
      std::this_thread::yield();
    }

    double duration = 0.0;
    double final_position = 0.0;
    bool is_ended = false;
    bool is_paused = false;
    ReadyState ready_state = ReadyState::kHaveNothing;
    size_t buffered_ranges = 0;
    bool has_error = false;
    std::string error_message;
    std::vector<AudioTrack> audio_tracks;
    std::vector<VideoTrack> video_tracks;
    run_on_sequence([&] {
      audio_tracks = player->audio_tracks();
      video_tracks = player->video_tracks();
      if (audio_tracks.size() == 1) {
        EXPECT_TRUE(player->SelectAudioTrack(audio_tracks.front().id));
        EXPECT_FALSE(player->SelectAudioTrack("missing"));
      }
      if (video_tracks.size() == 1) {
        EXPECT_TRUE(player->SelectVideoTrack(video_tracks.front().id));
        EXPECT_FALSE(player->SelectVideoTrack("missing"));
      }
      is_ended = player->ended();
      is_paused = player->paused();
      ready_state = player->ready_state();
      buffered_ranges = player->buffered().length();
      duration = player->duration();
      final_position = player->current_time();
      if (const auto error = player->error()) {
        has_error = true;
        error_message = error->message();
      }
      ended = Subscription();
      player.reset();
    });
    EXPECT_FALSE(has_error) << error_message;
    ASSERT_EQ(audio_tracks.size(), 1U);
    EXPECT_TRUE(audio_tracks.front().enabled);
    if (std::string_view(fixture_name).starts_with("packed_")) {
      EXPECT_TRUE(video_tracks.empty());
    } else {
      ASSERT_EQ(video_tracks.size(), 1U);
      EXPECT_TRUE(video_tracks.front().selected);
      EXPECT_GT(video_tracks.front().height, 0);
    }
    EXPECT_TRUE(ended_event) << "ready=" << static_cast<int>(ready_state)
                             << " buffered=" << buffered_ranges;
    EXPECT_TRUE(is_ended);
    EXPECT_TRUE(is_paused);
    EXPECT_GT(duration, 0.0);
    EXPECT_GT(final_position, 0.0);
    EXPECT_NEAR(final_position, ended_position, 0.05);
    EXPECT_NEAR(ended_position, duration, 0.05);
  }
};

TEST_P(DefaultDesktopPlayerE2ETest, PlaysFixtureThroughProgressiveSourceToEnd) {
  PlayFixtureToEnd(GetParam(), 16.0);
}

TEST_F(DefaultDesktopPlayerE2ETest, TracingRecordsDemuxHandOffsAndCounters) {
  umbra::observability::ClearTrace();
  PlayFixtureToEnd("progressive_faststart.mp4", 16.0, true,
                   {"demux", "decode", "buffer", "render"});
  const auto events = umbra::observability::DumpTrace();
  umbra::observability::SetTraceCategoryMask(0);
  umbra::observability::ClearTrace();
  std::set<std::string> names;
  std::set<std::int64_t> begun;
  std::set<std::int64_t> stepped;
  for (const auto& event : events) {
    names.insert(
        std::string(umbra::observability::CategoryName(event.category)) + "/" +
        event.name);
    if (event.phase == umbra::observability::TracePhase::kFlowBegin) {
      begun.insert(event.value);
    } else if (event.phase == umbra::observability::TracePhase::kFlowStep) {
      stepped.insert(event.value);
    }
  }
  EXPECT_TRUE(names.contains("demux/demux_step"));
  EXPECT_TRUE(names.contains("demux/append_samples"));
  EXPECT_TRUE(names.contains("decode/write_samples"));
  EXPECT_TRUE(names.contains("buffer/buffer_ahead_ms"));
  EXPECT_FALSE(names.contains("net/request_started"));
  EXPECT_FALSE(begun.empty());
  EXPECT_EQ(begun, stepped);
}

TEST_F(DefaultDesktopPlayerE2ETest,
       SwitchingAudioTracksOfAFileChangesTheSound) {
  umbra::base::TestTaskEnvironment environment;
  const auto runner = environment.CreateSequencedTaskRunner(
      umbra::base::TaskPriority::kControl);
  PlayerOptions options;
  options.headless = true;
  options.preroll_ms = 100;
  options.post_task = [runner](std::function<void()> task,
                               std::chrono::microseconds delay) {
    static_cast<void>(runner->PostDelayedTask(
        std::move(task), absl::Microseconds(delay.count())));
  };
  options.runs_on_sequence = [runner] {
    return runner->RunsTasksInCurrentSequence();
  };
  const auto device = std::make_shared<SteppedAudioDevice>();
  const DefaultAudioSinkFactoryReset reset_audio_sink;
  penumbra::desktop::SetDefaultAudioSinkFactoryForTesting([device] {
    return absl::StatusOr<std::unique_ptr<penumbra::AudioSink>>(
        std::make_unique<SteppedAudioSink>(device));
  });
  penumbra::desktop::SetDefaultVideoSinkFactoryForTesting(
      [](penumbra::OutputMode) {
        return absl::StatusOr<std::unique_ptr<penumbra::VideoSink>>(
            std::make_unique<DrainingVideoSink>());
      });
  const auto run_on_sequence = [&environment,
                                &runner](std::function<void()> task) {
    EXPECT_TRUE(runner->PostTask(std::move(task)));
    environment.RunUntilIdle();
  };
  std::unique_ptr<Player> player;
  run_on_sequence([&player, options = std::move(options)]() mutable {
    player = Player::Create(std::move(options));
  });
  ASSERT_NE(player, nullptr);
  const std::filesystem::path path =
      std::filesystem::path(LUX_PROGRESSIVE_FIXTURE_DIR) / "three_audio.mkv";
  run_on_sequence([&] {
    player->set_src("file://" + std::filesystem::absolute(path).string());
    player->Play([](const PlayResult&) {});
  });

  struct Switch {
    double at;
    std::string id;
    int rate;
    size_t starts;
  };
  const std::array<Switch, 3> switches = {
      Switch{.at = 0.4, .id = "3", .rate = 48000, .starts = 1},
      Switch{.at = 1.4, .id = "4", .rate = 44100, .starts = 2},
      Switch{.at = 2.4, .id = "2", .rate = 48000, .starts = 3}};
  size_t next = 0;
  double position = 0.0;
  bool ended = false;
  bool has_error = false;
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(60);
  while (!ended && !has_error && std::chrono::steady_clock::now() < deadline) {
    environment.FastForwardBy(absl::Milliseconds(10));
    device->Drain();
    run_on_sequence([&] {
      player->DispatchEvents();
      position = player->current_time();
      ended = player->ended();
      has_error = player->error().has_value();
      if (next == switches.size() || position < switches.at(next).at) {
        return;
      }
      if (next > 0) {
        const std::vector<int> rates = device->StartedRates();
        EXPECT_EQ(rates.size(), switches.at(next - 1).starts);
        EXPECT_EQ(rates.back(), switches.at(next - 1).rate);
      }
      EXPECT_TRUE(player->SelectAudioTrack(switches.at(next).id));
      for (const AudioTrack& track : player->audio_tracks()) {
        EXPECT_EQ(track.enabled, track.id == switches.at(next).id);
      }
      ++next;
    });
    std::this_thread::yield();
  }
  run_on_sequence([&player] { player.reset(); });

  EXPECT_FALSE(has_error);
  EXPECT_EQ(next, switches.size());
  EXPECT_TRUE(ended) << "position " << position;
  EXPECT_EQ(device->StartedRates(), (std::vector<int>{48000, 44100, 48000}));
}

TEST_F(DefaultDesktopPlayerE2ETest, PlaybackRatesReachTheHeadlessDesktopPort) {
  for (const double rate : {0.5, 1.5, 2.0}) {
    PlayFixtureToEnd("packed_mp3.mp3", rate);
  }
  PlayFixtureToEnd("packed_mp3.mp3", 1.5, false);
}

TEST_F(DefaultDesktopPlayerE2ETest,
       CanPlayTypeAnswersEverySpellingOfADecodableCodec) {
  umbra::base::TestTaskEnvironment environment;
  const auto runner = environment.CreateSequencedTaskRunner(
      umbra::base::TaskPriority::kControl);
  PlayerOptions options = HeadlessOptions(runner);
  std::unique_ptr<Player> player;
  EXPECT_TRUE(runner->PostTask(
      [&player, &options] { player = Player::Create(std::move(options)); }));
  environment.RunUntilIdle();
  ASSERT_NE(player, nullptr);

  constexpr std::array<std::string_view, 15> kTypes = {
      "video/mp4; codecs=\"avc1.42E01E\"",
      "video/mp4; codecs=\"hvc1.1.6.L93.B0\"",
      "video/mp4; codecs=\"av01.0.04M.08\"",
      "video/webm; codecs=\"vp8\"",
      "video/webm; codecs=\"vp9\"",
      "video/webm; codecs=\"vp09.00.10.08\"",
      "audio/mp4; codecs=\"mp4a.40.2\"",
      "audio/mp4; codecs=\"opus\"",
      "audio/mp4; codecs=\"Opus\"",
      "audio/mp4; codecs=\"flac\"",
      "audio/mp4; codecs=\"fLaC\"",
      "audio/mp4; codecs=\"ac-3\"",
      "audio/mp4; codecs=\"ec-3\"",
      "audio/webm; codecs=\"vorbis\"",
      "audio/flac; codecs=\"flac\""};
  EXPECT_TRUE(runner->PostTask([&player, &kTypes] {
    for (const std::string_view type : kTypes) {
      EXPECT_EQ(player->CanPlayType(type), CanPlayTypeResult::kProbably)
          << type;
    }
    player.reset();
  }));
  environment.RunUntilIdle();
}

TEST_F(DefaultDesktopPlayerE2ETest,
       APixelFormatNoDecoderCanDescribeIsAnUnsupportedCodec) {
  umbra::base::TestTaskEnvironment environment;
  const auto runner = environment.CreateSequencedTaskRunner(
      umbra::base::TaskPriority::kControl);
  PlayerOptions options = HeadlessOptions(runner);
  const DefaultAudioSinkFactoryReset reset_audio_sink;
  InstallDrainingSinks();
  const auto run_on_sequence = [&environment,
                                &runner](std::function<void()> task) {
    EXPECT_TRUE(runner->PostTask(std::move(task)));
    environment.RunUntilIdle();
  };
  std::unique_ptr<Player> player;
  run_on_sequence([&player, options = std::move(options)]() mutable {
    player = Player::Create(std::move(options));
  });
  ASSERT_NE(player, nullptr);
  const std::string url =
      "file://" +
      std::filesystem::absolute(std::filesystem::path(LUX_DECODE_FIXTURE_DIR) /
                                "vp9_yuv444.webm")
          .string();
  run_on_sequence([&] {
    player->set_src(url);
    player->Play([](const PlayResult&) {});
  });

  bool failed = false;
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(60);
  while (!failed && std::chrono::steady_clock::now() < deadline) {
    environment.FastForwardBy(absl::Milliseconds(10));
    run_on_sequence([&] {
      player->DispatchEvents();
      failed = player->error().has_value();
    });
    std::this_thread::yield();
  }

  run_on_sequence([&] {
    const auto error = player->error();
    EXPECT_TRUE(error.has_value());
    if (error.has_value()) {
      EXPECT_EQ(error->detail().code, umbra::base::ErrorCode::kCodecUnsupported)
          << error->message();
    }
    player.reset();
  });
}

INSTANTIATE_TEST_SUITE_P(Formats, DefaultDesktopPlayerE2ETest,
                         ::testing::Values("progressive_faststart.mp4",
                                           "webm_vp8_vorbis.webm",
                                           "h264_aac.ts", "h264_aac_rebased.ts",
                                           "h264_aac_rebased.flv",
                                           "packed_mp3.mp3", "packed_aac.aac",
                                           "progressive_flac.mp4",
                                           "progressive_flac.mkv"));
#endif

}
}
