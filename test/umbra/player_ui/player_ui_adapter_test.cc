#include "umbra/player_ui/player_ui_adapter.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/time/time.h"
#include "fake_sample_source.h"
#include "fixture_source.h"
#include "gtest/gtest.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "player_fixture.h"
#include "umbra/base/error_catalogue.h"
#include "umbra/pipeline/live_timeline.h"
#include "umbra/player/events.h"
#include "umbra/player/media_error.h"
#include "umbra/player/player.h"
#include "umbra/player/settings.h"
#include "umbra/player/settings_access.h"
#include "umbra/player/text_track.h"
#include "umbra/player/time_ranges.h"
#include "umbra/player/tracks.h"
#include "umbra/ui/driver.h"
#include "umbra/ui/input.h"
#include "umbra/ui/types.h"
#include "umbra/ui/ui_player.h"
#include "umbra/ui/view_model.h"

namespace umbra::player_ui {
namespace {

using penumbra::PlayerState;
using ui::PlayerSignal;

using Signals = std::vector<PlayerSignal>;

constexpr std::string_view kUrl = "https://example.test/a.mp4";

class RecordingObserver final : public ui::UiPlayer::Observer {
 public:
  void OnPlayerSignal(PlayerSignal signal) override {
    signals_.push_back(signal);
  }

  [[nodiscard]] std::size_t count() const { return signals_.size(); }

  [[nodiscard]] std::size_t Count(PlayerSignal signal) const {
    std::size_t matches = 0;
    for (const PlayerSignal seen : signals_) {
      matches += seen == signal ? 1U : 0U;
    }
    return matches;
  }

  Signals Take() {
    Signals taken = std::move(signals_);
    signals_.clear();
    return taken;
  }

 private:
  Signals signals_;
};

void DescribeLiveSource(pipeline::test::SourceControl& source) {
  source.description.duration = penumbra::MediaTime::Infinite();
  source.description.live = pipeline::LiveTimeline{
      .window_start = penumbra::MediaTime::FromSeconds(0),
      .edge = penumbra::MediaTime::FromSeconds(20),
      .target_latency = penumbra::TimeDelta::FromSeconds(6),
      .min_latency = penumbra::TimeDelta::FromSeconds(3),
      .max_latency = penumbra::TimeDelta::FromSeconds(12),
      .min_rate = 0.97,
      .max_rate = 1.03,
      .edge_step = penumbra::TimeDelta::FromSeconds(2),
      .segment_duration = penumbra::TimeDelta::FromSeconds(2),
      .clock_position = std::nullopt};
  source.description.start_position = penumbra::MediaTime::FromSeconds(14);
  source.first_sample_ms = 14000;
}

class EventProbe {
 public:
  struct Entry {
    std::string_view name;
    PlayerSignal signal = PlayerSignal::kLoadStart;
  };

  explicit EventProbe(player::Player& player) {
    Listen<player::LoadStartEvent>(player, "loadstart",
                                   PlayerSignal::kLoadStart);
    Listen<player::EmptiedEvent>(player, "emptied", PlayerSignal::kEmptied);
    Listen<player::CanPlayEvent>(player, "canplay", PlayerSignal::kCanPlay);
    Listen<player::PlayingEvent>(player, "playing", PlayerSignal::kPlaying);
    Listen<player::PauseEvent>(player, "pause", PlayerSignal::kPause);
    Listen<player::WaitingEvent>(player, "waiting", PlayerSignal::kWaiting);
    Listen<player::SeekingEvent>(player, "seeking", PlayerSignal::kSeeking);
    Listen<player::SeekedEvent>(player, "seeked", PlayerSignal::kSeeked);
    Listen<player::TimeUpdateEvent>(player, "timeupdate",
                                    PlayerSignal::kTimeUpdate);
    Listen<player::DurationChangeEvent>(player, "durationchange",
                                        PlayerSignal::kDurationChange);
    Listen<player::ProgressEvent>(player, "progress", PlayerSignal::kProgress);
    Listen<player::VolumeChangeEvent>(player, "volumechange",
                                      PlayerSignal::kVolumeChange);
    Listen<player::RateChangeEvent>(player, "ratechange",
                                    PlayerSignal::kRateChange);
    Listen<player::LiveEdgeChangeEvent>(player, "liveedgechange",
                                        PlayerSignal::kLiveEdgeChange);
    Listen<player::ResizeEvent>(player, "resize", PlayerSignal::kResize);
    Listen<player::EndedEvent>(player, "ended", PlayerSignal::kEnded);
    Listen<player::ErrorEvent>(player, "error", PlayerSignal::kError);
    Listen<player::AudioTrackAddEvent>(player, "audio addtrack",
                                       PlayerSignal::kTracksChanged);
    Listen<player::AudioTrackRemoveEvent>(player, "audio removetrack",
                                          PlayerSignal::kTracksChanged);
    Listen<player::AudioTracksChangeEvent>(player, "audio change",
                                           PlayerSignal::kTracksChanged);
    Listen<player::VideoTrackAddEvent>(player, "video addtrack",
                                       PlayerSignal::kTracksChanged);
    Listen<player::VideoTrackRemoveEvent>(player, "video removetrack",
                                          PlayerSignal::kTracksChanged);
    Listen<player::VideoTracksChangeEvent>(player, "video change",
                                           PlayerSignal::kTracksChanged);
    Listen<player::TextTrackAddEvent>(player, "text addtrack",
                                      PlayerSignal::kTracksChanged);
    Listen<player::TextTrackRemoveEvent>(player, "text removetrack",
                                         PlayerSignal::kTracksChanged);
    Listen<player::TextTracksChangeEvent>(player, "text change",
                                          PlayerSignal::kTracksChanged);
  }

  std::vector<Entry> Take() {
    std::vector<Entry> taken = std::move(entries_);
    entries_.clear();
    return taken;
  }

 private:
  template <typename Event>
  void Listen(player::Player& player, std::string_view name,
              PlayerSignal signal) {
    subscriptions_.push_back(
        player.AddEventListener<Event>([this, name, signal](const Event&) {
          entries_.push_back({.name = name, .signal = signal});
        }));
  }

  std::vector<Entry> entries_;
  std::vector<player::Subscription> subscriptions_;
};

class PlayerUiAdapterTest : public player::test::PlayerFixture {
 protected:
  void TearDown() override {
    Do([this] {
      probe_.reset();
      adapter_.reset();
    });
    PlayerFixture::TearDown();
  }

  void Attach() {
    Create();
    ASSERT_NE(player_, nullptr);
    Do([this] {
      adapter_ = std::make_unique<PlayerUiAdapter>(*player_);
      probe_ = std::make_unique<EventProbe>(*player_);
    });
  }

  void Observe() {
    Attach();
    Do([this] { adapter_->SetObserver(&observer_); });
  }

  void Load(int64_t duration_ms = 3000) {
    SetSrc(std::string(kUrl), duration_ms);
  }

  void ToMetadata() {
    Load();
    Open();
  }

  void ToTracks() {
    ToMetadata();
    Dispatch();
  }

  void ToPrerolled() {
    ToMetadata();
    Preroll();
  }

  void ToPlaying() {
    ToPrerolled();
    StartPlayback();
    PortState(PlayerState::kPresenting);
  }

  void Settle() {
    Dispatch();
    static_cast<void>(observer_.Take());
    static_cast<void>(probe_->Take());
  }

  void DestroyAdapter() {
    Do([this] { adapter_.reset(); });
  }

  void SetUser(std::string_view key, std::string_view value) {
    Do([this, key, value] {
      ASSERT_TRUE(player::internal::SettingsAccess::SetUserFromString(
                      player_->settings(), key, value)
                      .ok())
          << key;
    });
  }

  [[nodiscard]] ui::PlayerSample Sample() {
    ui::PlayerSample sample;
    Do([&] { sample = adapter_->Sample(); });
    return sample;
  }

  [[nodiscard]] ui::UiConfig Config(ui::Layout layout = ui::Layout::kDesktop,
                                    bool rtl = false) const {
    return UiConfigFromSettings(*player_, layout, rtl);
  }

  RecordingObserver observer_;
  std::unique_ptr<PlayerUiAdapter> adapter_;
  std::unique_ptr<EventProbe> probe_;
};

class PlayerUiAdapterSignalTest : public PlayerUiAdapterTest {
 protected:
  void ExpectForwarded(std::string_view event, PlayerSignal signal) {
    Dispatch();
    const Signals seen = observer_.Take();
    Signals mapped;
    bool fired = false;
    for (const EventProbe::Entry& entry : probe_->Take()) {
      mapped.push_back(entry.signal);
      fired = fired || (entry.name == event && entry.signal == signal);
    }
    EXPECT_TRUE(fired) << "the player did not fire " << event;
    EXPECT_EQ(seen, mapped);
  }
};

TEST_F(PlayerUiAdapterSignalTest, LoadStartReachesTheObserver) {
  Observe();
  Load();
  ExpectForwarded("loadstart", PlayerSignal::kLoadStart);
}

TEST_F(PlayerUiAdapterSignalTest, DurationChangeReachesTheObserver) {
  Observe();
  Load();
  Settle();
  Open();
  ExpectForwarded("durationchange", PlayerSignal::kDurationChange);
}

TEST_F(PlayerUiAdapterSignalTest, CanPlayReachesTheObserver) {
  Observe();
  ToMetadata();
  Settle();
  Preroll();
  ExpectForwarded("canplay", PlayerSignal::kCanPlay);
}

TEST_F(PlayerUiAdapterSignalTest, PlayingReachesTheObserver) {
  Observe();
  ToPrerolled();
  Settle();
  StartPlayback();
  ExpectForwarded("playing", PlayerSignal::kPlaying);
}

TEST_F(PlayerUiAdapterSignalTest, PauseReachesTheObserver) {
  Observe();
  ToPlaying();
  Settle();
  Do([this] { player_->Pause(); });
  ExpectForwarded("pause", PlayerSignal::kPause);
}

TEST_F(PlayerUiAdapterSignalTest, WaitingReachesTheObserver) {
  Observe();
  ToMetadata();
  Settle();
  StartPlayback();
  ExpectForwarded("waiting", PlayerSignal::kWaiting);
}

TEST_F(PlayerUiAdapterSignalTest, SeekingReachesTheObserver) {
  Observe();
  ToPlaying();
  Settle();
  Do([this] { EXPECT_TRUE(player_->set_current_time(1.0)); });
  ExpectForwarded("seeking", PlayerSignal::kSeeking);
}

TEST_F(PlayerUiAdapterSignalTest, SeekedReachesTheObserver) {
  Observe();
  ToPlaying();
  Do([this] { EXPECT_TRUE(player_->set_current_time(1.0)); });
  Settle();
  Grant(player::test::kVideoTrack);
  Grant(player::test::kAudioTrack);
  PortState(PlayerState::kReady);
  ExpectForwarded("seeked", PlayerSignal::kSeeked);
}

TEST_F(PlayerUiAdapterSignalTest, TimeUpdateReachesTheObserver) {
  Observe();
  ToPlaying();
  Settle();
  env_.FastForwardBy(absl::Milliseconds(250));
  ExpectForwarded("timeupdate", PlayerSignal::kTimeUpdate);
}

TEST_F(PlayerUiAdapterSignalTest, ProgressReachesTheObserver) {
  Observe();
  ToMetadata();
  Settle();
  Grant(player::test::kVideoTrack, 1);
  env_.FastForwardBy(absl::Milliseconds(350));
  ExpectForwarded("progress", PlayerSignal::kProgress);
}

TEST_F(PlayerUiAdapterSignalTest, VolumeChangeReachesTheObserver) {
  Observe();
  Do([this] { EXPECT_TRUE(player_->set_volume(0.5)); });
  ExpectForwarded("volumechange", PlayerSignal::kVolumeChange);
}

TEST_F(PlayerUiAdapterSignalTest, MutingReachesTheObserverAsAVolumeChange) {
  Observe();
  Do([this] { player_->set_muted(true); });
  ExpectForwarded("volumechange", PlayerSignal::kVolumeChange);
}

TEST_F(PlayerUiAdapterSignalTest, RateChangeReachesTheObserver) {
  Observe();
  Do([this] { EXPECT_TRUE(player_->set_playback_rate(2.0)); });
  ExpectForwarded("ratechange", PlayerSignal::kRateChange);
}

TEST_F(PlayerUiAdapterSignalTest, LiveEdgeChangeReachesTheObserver) {
  Observe();
  SetSrc("https://example.test/live.m3u8");
  DescribeLiveSource(*source_);
  Open();
  ExpectForwarded("liveedgechange", PlayerSignal::kLiveEdgeChange);
}

TEST_F(PlayerUiAdapterSignalTest, EndedReachesTheObserver) {
  Observe();
  Load(600);
  Open();
  Preroll();
  StartPlayback();
  PortState(PlayerState::kPresenting);
  Settle();
  Grant(player::test::kVideoTrack);
  Grant(player::test::kAudioTrack);
  ExpectForwarded("ended", PlayerSignal::kEnded);
}

TEST_F(PlayerUiAdapterSignalTest, ErrorReachesTheObserver) {
  Observe();
  Load();
  Settle();
  Do([this] {
    source_->FailOpen(
        player::test::DetailFor(base::ErrorCode::kNetworkAccessDenied));
  });
  ExpectForwarded("error", PlayerSignal::kError);
}

TEST_F(PlayerUiAdapterSignalTest, EmptiedReachesTheObserver) {
  Observe();
  ToMetadata();
  Settle();
  Do([this] { player_->Load(); });
  ExpectForwarded("emptied", PlayerSignal::kEmptied);
}

TEST_F(PlayerUiAdapterSignalTest, AnAddedAudioTrackReachesTheObserver) {
  Observe();
  Load();
  Settle();
  Open();
  ExpectForwarded("audio addtrack", PlayerSignal::kTracksChanged);
}

TEST_F(PlayerUiAdapterSignalTest, AnAddedVideoTrackReachesTheObserver) {
  Observe();
  Load();
  Settle();
  Open();
  ExpectForwarded("video addtrack", PlayerSignal::kTracksChanged);
}

TEST_F(PlayerUiAdapterSignalTest, ARemovedAudioTrackReachesTheObserver) {
  Observe();
  ToMetadata();
  Settle();
  SetSrc("https://example.test/next.mp4");
  source_->description.audio_tracks.pop_back();
  Open();
  ExpectForwarded("audio removetrack", PlayerSignal::kTracksChanged);
}

TEST_F(PlayerUiAdapterSignalTest, ARemovedVideoTrackReachesTheObserver) {
  Observe();
  ToMetadata();
  Settle();
  SetSrc("https://example.test/next.mp4");
  source_->description.video_tracks.pop_back();
  Open();
  ExpectForwarded("video removetrack", PlayerSignal::kTracksChanged);
}

TEST_F(PlayerUiAdapterSignalTest, AnAddedTextTrackReachesTheObserver) {
  Observe();
  ToMetadata();
  Settle();
  Do([this] {
    static_cast<void>(player_->AddTextTrack(player::TextTrackKind::kSubtitles,
                                            "English", "en"));
  });
  ExpectForwarded("text addtrack", PlayerSignal::kTracksChanged);
}

TEST_F(PlayerUiAdapterSignalTest, ARemovedTextTrackReachesTheObserver) {
  Observe();
  ToMetadata();
  Do([this] {
    static_cast<void>(player_->AddTextTrack(player::TextTrackKind::kSubtitles,
                                            "English", "en"));
  });
  Settle();
  Do([this] {
    const std::shared_ptr<player::TextTrack> track =
        player_->text_tracks().item(0);
    ASSERT_NE(track, nullptr);
    EXPECT_TRUE(player_->text_tracks().Remove(track->id()));
  });
  ExpectForwarded("text removetrack", PlayerSignal::kTracksChanged);
}

TEST_F(PlayerUiAdapterSignalTest, ATextTracksChangeReachesTheObserver) {
  Observe();
  ToMetadata();
  Settle();
  Do([this] {
    static_cast<void>(player_->AddTextTrack(player::TextTrackKind::kCaptions,
                                            "English", "en"));
  });
  ExpectForwarded("text change", PlayerSignal::kTracksChanged);
}

TEST_F(PlayerUiAdapterSignalTest, AnAudioSelectionReachesTheObserver) {
  Observe();
  ToMetadata();
  Settle();
  Do([this] { EXPECT_TRUE(player_->SelectAudioTrack("audio-es")); });
  ExpectForwarded("audio change", PlayerSignal::kTracksChanged);
}

TEST_F(PlayerUiAdapterSignalTest, AVideoSelectionReachesTheObserver) {
  Observe();
  ToMetadata();
  Settle();
  Do([this] { EXPECT_TRUE(player_->SelectVideoTrack("video-high")); });
  ExpectForwarded("video change", PlayerSignal::kTracksChanged);
}

TEST_F(PlayerUiAdapterSignalTest, AWholePlaybackKeepsSignalsInEventOrder) {
  Observe();
  Load(600);
  Open();
  Preroll();
  StartPlayback();
  PortState(PlayerState::kPresenting);
  Do([this] { EXPECT_TRUE(player_->set_volume(0.5)); });
  Grant(player::test::kVideoTrack);
  Grant(player::test::kAudioTrack);
  ExpectForwarded("ended", PlayerSignal::kEnded);
}

TEST_F(PlayerUiAdapterTest, WithoutAnObserverEventsAreDropped) {
  Attach();
  ToPlaying();
  Dispatch();
  allow_playback_ = false;
  Do([this] {
    player_->Pause();
    adapter_->Play();
  });
  Dispatch();
  EXPECT_FALSE(probe_->Take().empty());
  EXPECT_EQ(observer_.count(), 0U);
}

TEST_F(PlayerUiAdapterTest, ClearingTheObserverStopsDelivery) {
  Observe();
  Load();
  Dispatch();
  const std::size_t before = observer_.count();
  ASSERT_GT(before, 0U);
  static_cast<void>(probe_->Take());
  Do([this] { adapter_->SetObserver(nullptr); });
  Open();
  Preroll();
  Dispatch();
  EXPECT_FALSE(probe_->Take().empty());
  EXPECT_EQ(observer_.count(), before);
}

TEST_F(PlayerUiAdapterTest, AReplacedObserverNoLongerReceivesSignals) {
  Observe();
  Load();
  Dispatch();
  const std::size_t before = observer_.count();
  ASSERT_GT(before, 0U);
  RecordingObserver second;
  Do([&] { adapter_->SetObserver(&second); });
  Open();
  Dispatch();
  EXPECT_EQ(observer_.count(), before);
  EXPECT_EQ(second.Count(PlayerSignal::kDurationChange), 1U);
  Do([this] { adapter_->SetObserver(nullptr); });
}

TEST_F(PlayerUiAdapterTest, DestroyingTheAdapterUnsubscribesFromThePlayer) {
  Observe();
  Load();
  Dispatch();
  const std::size_t before = observer_.count();
  ASSERT_GT(before, 0U);
  static_cast<void>(probe_->Take());
  DestroyAdapter();
  Open();
  Preroll();
  StartPlayback();
  Dispatch();
  EXPECT_FALSE(probe_->Take().empty());
  EXPECT_EQ(observer_.count(), before);
}

TEST_F(PlayerUiAdapterTest, EventsQueuedBeforeDestructionAreNotDelivered) {
  Observe();
  Load();
  DestroyAdapter();
  Dispatch();
  EXPECT_FALSE(probe_->Take().empty());
  EXPECT_EQ(observer_.count(), 0U);
}

TEST_F(PlayerUiAdapterTest, APlayResultAfterDestructionIsIgnored) {
  Observe();
  ToPrerolled();
  Settle();
  allow_playback_ = false;
  Do([this] { adapter_->Play(); });
  DestroyAdapter();
  Dispatch();
  EXPECT_EQ(observer_.count(), 0U);
}

TEST_F(PlayerUiAdapterTest, AnEmptyPlayerSamplesAsIdle) {
  Attach();
  const ui::PlayerSample sample = Sample();
  EXPECT_FALSE(sample.has_source);
  EXPECT_FALSE(sample.can_play);
  EXPECT_TRUE(sample.paused);
  EXPECT_FALSE(sample.ended);
  EXPECT_FALSE(sample.seeking);
  EXPECT_EQ(sample.position_us, 0);
  EXPECT_FALSE(sample.duration_known);
  EXPECT_EQ(sample.duration_us, 0);
  EXPECT_FALSE(sample.live);
  EXPECT_FALSE(sample.seekable.has_value());
  EXPECT_TRUE(sample.buffered.empty());
  EXPECT_EQ(sample.volume, 1.0);
  EXPECT_FALSE(sample.muted);
  EXPECT_EQ(sample.rate, 1.0);
  EXPECT_EQ(sample.resample_ratio, 1.0);
  EXPECT_FALSE(sample.error.has_value());
  EXPECT_FALSE(sample.picture.has_value());
}

TEST_F(PlayerUiAdapterTest, SampleReportsThePictureOfTheOpenedSource) {
  Attach();
  EXPECT_FALSE(Sample().picture.has_value());
  ToPrerolled();
  const ui::PlayerSample sample = Sample();
  ASSERT_TRUE(sample.picture.has_value());
  EXPECT_EQ(*sample.picture, (ui::PictureGeometry{.display_width = 640,
                                                  .display_height = 360,
                                                  .sar_width = 1,
                                                  .sar_height = 1,
                                                  .rotation_degrees = 0,
                                                  .period = 0}));
}

TEST_F(PlayerUiAdapterTest, SampleHasASourceBeforeItsMetadata) {
  Attach();
  Load();
  const ui::PlayerSample sample = Sample();
  EXPECT_TRUE(sample.has_source);
  EXPECT_FALSE(sample.duration_known);
  EXPECT_EQ(sample.duration_us, 0);
  EXPECT_FALSE(sample.can_play);
  EXPECT_FALSE(sample.seekable.has_value());
}

TEST_F(PlayerUiAdapterTest, SampleReportsTheDurationAfterMetadata) {
  Attach();
  ToMetadata();
  const ui::PlayerSample sample = Sample();
  EXPECT_TRUE(sample.has_source);
  EXPECT_TRUE(sample.duration_known);
  EXPECT_EQ(sample.duration_us, 3'000'000);
  EXPECT_FALSE(sample.live);
  EXPECT_FALSE(sample.can_play);
}

TEST_F(PlayerUiAdapterTest, SampleSpansTheSeekableRange) {
  Attach();
  ToMetadata();
  const ui::PlayerSample sample = Sample();
  ASSERT_TRUE(sample.seekable.has_value());
  EXPECT_EQ(*sample.seekable,
            (ui::TimeRange{.start_us = 0, .end_us = 3'000'000}));
}

TEST_F(PlayerUiAdapterTest, SampleCanPlayAfterPreroll) {
  Attach();
  ToPrerolled();
  const ui::PlayerSample sample = Sample();
  EXPECT_TRUE(sample.can_play);
  EXPECT_TRUE(sample.paused);
}

TEST_F(PlayerUiAdapterTest, SampleIsNotPausedWhilePlaying) {
  Attach();
  ToPlaying();
  const ui::PlayerSample sample = Sample();
  EXPECT_FALSE(sample.paused);
  EXPECT_FALSE(sample.ended);
  EXPECT_TRUE(sample.can_play);
}

TEST_F(PlayerUiAdapterTest, SampleFollowsThePortPosition) {
  Attach();
  ToPlaying();
  Do([this] {
    Fake()->SetMediaTime(penumbra::MediaTime::FromMilliseconds(250));
  });
  const ui::PlayerSample sample = Sample();
  EXPECT_EQ(sample.position_us, 250'000);
  EXPECT_FALSE(sample.seeking);
}

TEST_F(PlayerUiAdapterTest, SampleReportsASeekInProgress) {
  Attach();
  ToPrerolled();
  Do([this] { EXPECT_TRUE(player_->set_current_time(1.0)); });
  const ui::PlayerSample sample = Sample();
  EXPECT_TRUE(sample.seeking);
  EXPECT_EQ(sample.position_us, 1'000'000);
}

TEST_F(PlayerUiAdapterTest, SampleStopsSeekingOnceTheSeekCompletes) {
  Attach();
  ToPrerolled();
  Do([this] { EXPECT_TRUE(player_->set_current_time(1.0)); });
  Grant(player::test::kVideoTrack);
  Grant(player::test::kAudioTrack);
  PortState(PlayerState::kReady);
  Dispatch();
  EXPECT_FALSE(Sample().seeking);
}

TEST_F(PlayerUiAdapterTest, SampleReportsTheEndOfPlayback) {
  Attach();
  Load(600);
  Open();
  Preroll();
  StartPlayback();
  PortState(PlayerState::kPresenting);
  Dispatch();
  Grant(player::test::kVideoTrack);
  Grant(player::test::kAudioTrack);
  Dispatch();
  const ui::PlayerSample sample = Sample();
  EXPECT_TRUE(sample.ended);
  EXPECT_TRUE(sample.paused);
}

TEST_F(PlayerUiAdapterTest, SampleMirrorsVolumeMutedAndRate) {
  Attach();
  Do([this] {
    adapter_->SetVolume(0.3);
    adapter_->SetMuted(true);
    EXPECT_TRUE(player_->set_playback_rate(1.5));
  });
  const ui::PlayerSample sample = Sample();
  EXPECT_EQ(sample.volume, 0.3);
  EXPECT_TRUE(sample.muted);
  EXPECT_EQ(sample.rate, 1.5);
}

TEST_F(PlayerUiAdapterTest, SampleReportsAnUnboundedStreamAsLive) {
  Attach();
  SetSrc("https://example.test/live.m3u8");
  source_->description.duration = penumbra::MediaTime::Infinite();
  Open();
  const ui::PlayerSample sample = Sample();
  EXPECT_TRUE(sample.live);
  EXPECT_TRUE(sample.duration_known);
  EXPECT_EQ(sample.duration_us, 0);
  EXPECT_FALSE(sample.seekable.has_value());
}

TEST_F(PlayerUiAdapterTest, SampleReportsTheLiveEdgeAndSeekToLiveDelegates) {
  Attach();
  SetSrc("https://example.test/live.m3u8");
  DescribeLiveSource(*source_);
  Open();
  Dispatch();
  EXPECT_TRUE(Sample().live);
  EXPECT_TRUE(Sample().at_live_edge);
  Do([this] { EXPECT_TRUE(player_->set_current_time(2.0)); });
  EXPECT_FALSE(Sample().at_live_edge);
  Do([this] { EXPECT_TRUE(adapter_->SeekToLive()); });
  EXPECT_TRUE(Sample().at_live_edge);
}

TEST_F(PlayerUiAdapterTest, SeekToLiveIsRefusedForOnDemandMedia) {
  Attach();
  SetSrc("https://example.test/a.mp4");
  Open();
  Dispatch();
  Do([this] { EXPECT_FALSE(adapter_->SeekToLive()); });
  EXPECT_FALSE(Sample().at_live_edge);
}

TEST_F(PlayerUiAdapterTest, SampleCarriesTheCatalogueCodeOfASourceError) {
  Attach();
  Load();
  Do([this] {
    source_->FailOpen(
        player::test::DetailFor(base::ErrorCode::kNetworkAccessDenied));
  });
  const ui::PlayerSample sample = Sample();
  ASSERT_TRUE(sample.error.has_value());
  EXPECT_EQ(*sample.error, base::ErrorCode::kNetworkAccessDenied);
}

TEST_F(PlayerUiAdapterTest, SampleCarriesTheCatalogueCodeOfAPortError) {
  Attach();
  ToPlaying();
  Do([this] {
    ASSERT_TRUE(
        Fake()
            ->ReportError({.status = absl::InternalError("fake port failure"),
                           .category = penumbra::PortErrorCategory::kPlatform,
                           .recovery = penumbra::RecoveryHint::kFatal})
            .ok());
  });
  const std::optional<player::MediaError> error = player_->error();
  ASSERT_TRUE(error.has_value());
  const ui::PlayerSample sample = Sample();
  ASSERT_TRUE(sample.error.has_value());
  EXPECT_EQ(*sample.error, error->detail().code);
}

TEST_F(PlayerUiAdapterTest, SampleMirrorsTheBufferedRanges) {
  Attach();
  Load();
  Dispatch();
  EXPECT_TRUE(Sample().buffered.empty());
  Open();
  Grant(player::test::kVideoTrack);
  Grant(player::test::kAudioTrack);
  const player::TimeRanges ranges = player_->buffered();
  ASSERT_EQ(ranges.length(), 1U);
  const ui::PlayerSample sample = Sample();
  ASSERT_EQ(sample.buffered.size(), 1U);
  EXPECT_EQ(sample.buffered[0].start_us, SecondsToMicros(ranges.start(0)));
  EXPECT_EQ(sample.buffered[0].end_us, SecondsToMicros(ranges.end(0)));
  EXPECT_EQ(sample.buffered[0].start_us, 0);
  EXPECT_GT(sample.buffered[0].end_us, 0);
}

TEST_F(PlayerUiAdapterTest, TracksAreEmptyBeforeMetadata) {
  Attach();
  Load();
  Dispatch();
  EXPECT_EQ(adapter_->Tracks(), ui::TrackCatalogue{});
}

TEST_F(PlayerUiAdapterTest, TracksMapTheAudioTracks) {
  Attach();
  ToTracks();
  const std::vector<ui::AudioOption> expected = {{.id = "audio-en",
                                                  .label = "English",
                                                  .language = "en",
                                                  .selected = true},
                                                 {.id = "audio-es",
                                                  .label = "Spanish",
                                                  .language = "es",
                                                  .selected = false}};
  EXPECT_EQ(adapter_->Tracks().audio, expected);
}

TEST_F(PlayerUiAdapterTest, TracksMapTheVideoTracks) {
  Attach();
  ToTracks();
  const std::vector<ui::QualityOption> expected = {{.id = "video-low",
                                                    .label = "360p",
                                                    .height = 360,
                                                    .bitrate_bps = 500000},
                                                   {.id = "video-high",
                                                    .label = "720p",
                                                    .height = 720,
                                                    .bitrate_bps = 1500000}};
  EXPECT_EQ(adapter_->Tracks().quality, expected);
}

TEST_F(PlayerUiAdapterTest, TracksFollowTheEnabledAudioTrack) {
  Attach();
  ToTracks();
  Do([this] { EXPECT_TRUE(adapter_->SelectAudio("audio-es")); });
  const ui::TrackCatalogue tracks = adapter_->Tracks();
  ASSERT_EQ(tracks.audio.size(), 2U);
  EXPECT_FALSE(tracks.audio[0].selected);
  EXPECT_TRUE(tracks.audio[1].selected);
}

TEST_F(PlayerUiAdapterTest, TracksListSubtitleAndCaptionTracksOnly) {
  Attach();
  ToTracks();
  Do([this] {
    static_cast<void>(player_->AddTextTrack(player::TextTrackKind::kSubtitles,
                                            "English", "en"));
    static_cast<void>(
        player_->AddTextTrack(player::TextTrackKind::kCaptions, "", "es"));
    static_cast<void>(player_->AddTextTrack(player::TextTrackKind::kChapters,
                                            "Chapters", "en"));
    static_cast<void>(
        player_->AddTextTrack(player::TextTrackKind::kMetadata, "Timed", "en"));
    static_cast<void>(player_->AddTextTrack(
        player::TextTrackKind::kDescriptions, "Described", "en"));
  });
  const ui::TrackCatalogue tracks = adapter_->Tracks();
  ASSERT_EQ(tracks.text.size(), 2U);
  EXPECT_EQ(tracks.text[0].label, "English");
  EXPECT_EQ(tracks.text[0].language, "en");
  EXPECT_EQ(tracks.text[0].kind, ui::TextOptionKind::kSubtitles);
  EXPECT_FALSE(tracks.text[0].showing);
  EXPECT_EQ(tracks.text[1].label, "");
  EXPECT_EQ(tracks.text[1].language, "es");
  EXPECT_EQ(tracks.text[1].kind, ui::TextOptionKind::kCaptions);
  EXPECT_NE(tracks.text[0].id, tracks.text[1].id);
}

TEST_F(PlayerUiAdapterTest, SelectTextShowsTheChosenTrackAndDisablesTheOthers) {
  Attach();
  ToTracks();
  std::string first;
  std::string second;
  Do([&] {
    first =
        player_
            ->AddTextTrack(player::TextTrackKind::kSubtitles, "English", "en")
            ->id();
    second =
        player_->AddTextTrack(player::TextTrackKind::kCaptions, "Spanish", "es")
            ->id();
    player_->text_tracks().item(0)->set_mode(player::TextTrackMode::kShowing);
  });
  bool selected = false;
  Do([&] { selected = adapter_->SelectText(second); });
  EXPECT_TRUE(selected);
  ui::TrackCatalogue tracks = adapter_->Tracks();
  ASSERT_EQ(tracks.text.size(), 2U);
  EXPECT_FALSE(tracks.text[0].showing);
  EXPECT_TRUE(tracks.text[1].showing);
  Do([this] {
    EXPECT_EQ(player_->text_tracks().item(0)->mode(),
              player::TextTrackMode::kDisabled);
    EXPECT_EQ(player_->text_tracks().item(1)->mode(),
              player::TextTrackMode::kShowing);
  });
  Do([&] { selected = adapter_->SelectText(first); });
  EXPECT_TRUE(selected);
  tracks = adapter_->Tracks();
  EXPECT_TRUE(tracks.text[0].showing);
  EXPECT_FALSE(tracks.text[1].showing);
}

TEST_F(PlayerUiAdapterTest, SelectTextRefusesAnUnknownOrUnlistedTrack) {
  Attach();
  ToTracks();
  std::string chapters;
  Do([&] {
    chapters =
        player_
            ->AddTextTrack(player::TextTrackKind::kChapters, "Chapters", "en")
            ->id();
    player_->text_tracks().item(0)->set_mode(player::TextTrackMode::kHidden);
  });
  bool unknown = true;
  bool unlisted = true;
  Do([&] {
    unknown = adapter_->SelectText("missing");
    unlisted = adapter_->SelectText(chapters);
  });
  EXPECT_FALSE(unknown);
  EXPECT_FALSE(unlisted);
  Do([this] {
    EXPECT_EQ(player_->text_tracks().item(0)->mode(),
              player::TextTrackMode::kHidden);
  });
}

TEST_F(PlayerUiAdapterTest, HideTextDisablesEverySubtitleAndCaptionTrack) {
  Attach();
  ToTracks();
  Do([this] {
    static_cast<void>(player_->AddTextTrack(player::TextTrackKind::kSubtitles,
                                            "English", "en"));
    static_cast<void>(player_->AddTextTrack(player::TextTrackKind::kCaptions,
                                            "Spanish", "es"));
    static_cast<void>(
        player_->AddTextTrack(player::TextTrackKind::kMetadata, "Timed", "en"));
    player_->text_tracks().item(0)->set_mode(player::TextTrackMode::kShowing);
    player_->text_tracks().item(1)->set_mode(player::TextTrackMode::kHidden);
    player_->text_tracks().item(2)->set_mode(player::TextTrackMode::kHidden);
  });
  Do([this] { adapter_->HideText(); });
  Do([this] {
    EXPECT_EQ(player_->text_tracks().item(0)->mode(),
              player::TextTrackMode::kDisabled);
    EXPECT_EQ(player_->text_tracks().item(1)->mode(),
              player::TextTrackMode::kDisabled);
    EXPECT_EQ(player_->text_tracks().item(2)->mode(),
              player::TextTrackMode::kHidden);
  });
  for (const ui::TextOption& option : adapter_->Tracks().text) {
    EXPECT_FALSE(option.showing);
  }
}

TEST_F(PlayerUiAdapterTest, SetRateChangesThePlaybackRateAndTheCatalogue) {
  Attach();
  Do([this] { adapter_->SetRate(1.5); });
  Do([this] { EXPECT_EQ(player_->playback_rate(), 1.5); });
  EXPECT_EQ(adapter_->Tracks().rate, 1.5);
  EXPECT_EQ(Sample().rate, 1.5);
}

TEST_F(PlayerUiAdapterTest, PlayStartsPlayback) {
  Observe();
  ToPrerolled();
  ASSERT_TRUE(player_->paused());
  Do([this] { adapter_->Play(); });
  EXPECT_FALSE(player_->paused());
  Dispatch();
  EXPECT_EQ(observer_.Count(PlayerSignal::kPlaying), 1U);
  EXPECT_EQ(observer_.Count(PlayerSignal::kPlayRejected), 0U);
}

TEST_F(PlayerUiAdapterTest, PlayIsRejectedWhenPlaybackIsNotAllowed) {
  Observe();
  ToPrerolled();
  Settle();
  allow_playback_ = false;
  Do([this] { adapter_->Play(); });
  Dispatch();
  EXPECT_EQ(observer_.Take(), (Signals{PlayerSignal::kPlayRejected}));
  EXPECT_TRUE(player_->paused());
}

TEST_F(PlayerUiAdapterTest, PlayIsRejectedWhenTheSourceIsNotSupported) {
  Observe();
  SetSrc("");
  Do([this] { adapter_->Play(); });
  Dispatch();
  EXPECT_EQ(observer_.Count(PlayerSignal::kPlayRejected), 1U);
}

TEST_F(PlayerUiAdapterTest, AnAbortedPlayIsNotARejection) {
  Observe();
  ToMetadata();
  Do([this] {
    adapter_->Play();
    adapter_->Pause();
  });
  Dispatch();
  EXPECT_EQ(observer_.Count(PlayerSignal::kPause), 1U);
  EXPECT_EQ(observer_.Count(PlayerSignal::kPlayRejected), 0U);
}

TEST_F(PlayerUiAdapterTest, PausePausesThePlayer) {
  Attach();
  ToPlaying();
  ASSERT_FALSE(player_->paused());
  Do([this] { adapter_->Pause(); });
  EXPECT_TRUE(player_->paused());
}

TEST_F(PlayerUiAdapterTest, SetVolumeSetsThePlayerVolume) {
  Attach();
  Do([this] { adapter_->SetVolume(0.25); });
  EXPECT_EQ(player_->volume(), 0.25);
}

TEST_F(PlayerUiAdapterTest, AnOutOfRangeVolumeLeavesThePlayerUnchanged) {
  Attach();
  Do([this] {
    adapter_->SetVolume(0.25);
    adapter_->SetVolume(2.0);
    adapter_->SetVolume(std::numeric_limits<double>::quiet_NaN());
  });
  EXPECT_EQ(player_->volume(), 0.25);
}

TEST_F(PlayerUiAdapterTest, SetMutedMutesAndUnmutesThePlayer) {
  Attach();
  Do([this] { adapter_->SetMuted(true); });
  EXPECT_TRUE(player_->muted());
  Do([this] { adapter_->SetMuted(false); });
  EXPECT_FALSE(player_->muted());
}

TEST_F(PlayerUiAdapterTest, APreciseSeekSetsTheCurrentTime) {
  Attach();
  ToPrerolled();
  source_->keyframe_interval_ms = 1000;
  Do([this] { adapter_->Seek(1'500'000, true); });
  EXPECT_TRUE(player_->seeking());
  double time = 0.0;
  Do([&] { time = player_->current_time(); });
  EXPECT_EQ(time, 1.5);
}

TEST_F(PlayerUiAdapterTest, AnImpreciseSeekSnapsLikeFastSeek) {
  Attach();
  ToPrerolled();
  source_->keyframe_interval_ms = 1000;
  Do([this] { adapter_->Seek(1'500'000, false); });
  EXPECT_TRUE(player_->seeking());
  double time = 0.0;
  Do([&] { time = player_->current_time(); });
  EXPECT_EQ(time, 1.0);
  ASSERT_FALSE(Fake()->Seeks().empty());
  EXPECT_EQ(Fake()->Seeks().back(), penumbra::MediaTime::FromSeconds(1));
}

TEST_F(PlayerUiAdapterTest, SelectAudioEnablesAKnownTrack) {
  Attach();
  ToTracks();
  bool selected = false;
  Do([&] { selected = adapter_->SelectAudio("audio-es"); });
  EXPECT_TRUE(selected);
  EXPECT_EQ(source_->audio_selections, (std::vector<std::string>{"audio-es"}));
  const std::vector<player::AudioTrack> tracks = player_->audio_tracks();
  ASSERT_EQ(tracks.size(), 2U);
  EXPECT_FALSE(tracks[0].enabled);
  EXPECT_TRUE(tracks[1].enabled);
}

TEST_F(PlayerUiAdapterTest, SelectAudioRefusesAnUnknownTrack) {
  Attach();
  ToTracks();
  bool selected = true;
  Do([&] { selected = adapter_->SelectAudio("missing"); });
  EXPECT_FALSE(selected);
  EXPECT_TRUE(source_->audio_selections.empty());
  const std::vector<player::AudioTrack> tracks = player_->audio_tracks();
  ASSERT_EQ(tracks.size(), 2U);
  EXPECT_TRUE(tracks[0].enabled);
}

TEST_F(PlayerUiAdapterTest, SelectQualitySelectsAKnownTrack) {
  Attach();
  ToTracks();
  bool selected = false;
  Do([&] { selected = adapter_->SelectQuality("video-high"); });
  EXPECT_TRUE(selected);
  EXPECT_EQ(source_->video_selections,
            (std::vector<std::string>{"video-high"}));
  const std::vector<player::VideoTrack> tracks = player_->video_tracks();
  ASSERT_EQ(tracks.size(), 2U);
  EXPECT_FALSE(tracks[0].selected);
  EXPECT_TRUE(tracks[1].selected);
}

TEST_F(PlayerUiAdapterTest, SelectQualityRefusesAnUnknownTrack) {
  Attach();
  ToTracks();
  bool selected = true;
  Do([&] { selected = adapter_->SelectQuality("missing"); });
  EXPECT_FALSE(selected);
  EXPECT_TRUE(source_->video_selections.empty());
}

TEST_F(PlayerUiAdapterTest, SelectAutomaticQualityClearsTheSelection) {
  Attach();
  ToTracks();
  bool cleared = false;
  Do([&] {
    EXPECT_TRUE(adapter_->SelectQuality("video-high"));
    cleared = adapter_->SelectAutomaticQuality();
  });
  EXPECT_TRUE(cleared);
  EXPECT_EQ(source_->video_selection_clears, 1U);
  const std::vector<player::VideoTrack> tracks = player_->video_tracks();
  ASSERT_EQ(tracks.size(), 2U);
  EXPECT_TRUE(tracks[0].selected);
  EXPECT_FALSE(tracks[1].selected);
}

TEST_F(PlayerUiAdapterTest, SelectAutomaticQualityReturnsThePlayersRefusal) {
  Attach();
  bool expected = true;
  bool cleared = true;
  Do([&] {
    cleared = adapter_->SelectAutomaticQuality();
    expected = player_->ClearVideoTrackSelection();
  });
  EXPECT_FALSE(cleared);
  EXPECT_EQ(cleared, expected);
}

TEST(SecondsToMicrosTest, ConvertsSecondsToMicroseconds) {
  EXPECT_EQ(SecondsToMicros(1.5), 1'500'000);
  EXPECT_EQ(SecondsToMicros(0.0), 0);
  EXPECT_EQ(SecondsToMicros(-2.25), -2'250'000);
}

TEST(SecondsToMicrosTest, NonFiniteValuesBecomeZero) {
  EXPECT_EQ(SecondsToMicros(std::numeric_limits<double>::quiet_NaN()), 0);
  EXPECT_EQ(SecondsToMicros(std::numeric_limits<double>::infinity()), 0);
  EXPECT_EQ(SecondsToMicros(-std::numeric_limits<double>::infinity()), 0);
}

TEST(SecondsToMicrosTest, HugeValuesClampWithoutOverflow) {
  constexpr std::int64_t kMax = std::numeric_limits<std::int64_t>::max() - 2;
  constexpr std::int64_t kMin = std::numeric_limits<std::int64_t>::min() + 2;
  EXPECT_EQ(SecondsToMicros(1e300), kMax);
  EXPECT_EQ(SecondsToMicros(-1e300), kMin);
  EXPECT_EQ(SecondsToMicros(std::numeric_limits<double>::max()), kMax);
  EXPECT_EQ(SecondsToMicros(std::numeric_limits<double>::lowest()), kMin);
  EXPECT_EQ(SecondsToMicros(9.3e12), kMax);
  EXPECT_EQ(SecondsToMicros(-9.3e12), kMin);
  EXPECT_EQ(SecondsToMicros(static_cast<double>(kMax) / 1'000'000.0), kMax);
  EXPECT_EQ(SecondsToMicros(static_cast<double>(kMin) / 1'000'000.0), kMin);
}

TEST(SecondsToMicrosTest, ValuesBelowTheClampStayExact) {
  EXPECT_EQ(SecondsToMicros(9.0e12), 9'000'000'000'000'000'000);
  EXPECT_EQ(SecondsToMicros(-9.0e12), -9'000'000'000'000'000'000);
}

TEST(SecondsToMicrosTest, RoundsToTheNearestMicrosecond) {
  EXPECT_EQ(SecondsToMicros(0.0000005), 1);
  EXPECT_EQ(SecondsToMicros(-0.0000005), -1);
  EXPECT_EQ(SecondsToMicros(0.0000004), 0);
  EXPECT_EQ(SecondsToMicros(0.0000006), 1);
  EXPECT_EQ(SecondsToMicros(0.0000014), 1);
  EXPECT_EQ(SecondsToMicros(0.0000016), 2);
}

TEST_F(PlayerUiAdapterTest, ConfigDefaultsMatchTheSettingsSchema) {
  Attach();
  const ui::UiConfig config = Config();
  EXPECT_EQ(config.auto_hide_ms, 3000);
  EXPECT_EQ(config.seek_step_ms, 5000);
  EXPECT_EQ(config.volume_step, 0.05);
  EXPECT_EQ(config.spinner_delay_ms, 500);
  EXPECT_EQ(config.layout, ui::Layout::kDesktop);
  EXPECT_FALSE(config.rtl);
  EXPECT_TRUE(config.hidden_controls.empty());
  EXPECT_TRUE(config.control_order.empty());
  EXPECT_FALSE(config.pip_auto_enter);
  EXPECT_TRUE(config.pip_mirror_captions);
  EXPECT_TRUE(config.ads_show_countdown);
  EXPECT_TRUE(config.ads_show_pod_position);
  EXPECT_EQ(config.ads_keyboard_shortcuts,
            ui::AdKeyboardShortcuts::kMediaKeysOnly);
  EXPECT_EQ(config.default_seek_mode, ui::DefaultSeekMode::kAccurate);
  EXPECT_EQ(config.size, ui::SizingConfig{});
}

TEST_F(PlayerUiAdapterTest, ConfigFollowsTheSizingSettings) {
  Attach();
  SetUser("ui.size.mode", "dynamic");
  SetUser("ui.size.aspect_ratio", "4:3");
  SetUser("ui.size.dynamic.min_aspect_ratio", "4:5");
  SetUser("ui.size.dynamic.max_aspect_ratio", "21:9");
  SetUser("ui.size.dynamic.follow_ads", "true");
  const ui::SizingConfig size = Config().size;
  EXPECT_EQ(size.mode, ui::SizeMode::kDynamic);
  EXPECT_EQ(size.aspect_ratio, (ui::AspectRatio{.width = 4, .height = 3}));
  EXPECT_EQ(size.min_aspect_ratio, (ui::AspectRatio{.width = 4, .height = 5}));
  EXPECT_EQ(size.max_aspect_ratio, (ui::AspectRatio{.width = 21, .height = 9}));
  EXPECT_TRUE(size.follow_ads);
}

TEST_F(PlayerUiAdapterTest, ConfigDefaultsMatchTheProgressSettings) {
  Attach();
  const ui::UiConfig config = Config();
  EXPECT_EQ(config.progress_rest, ui::ProgressRest::kBuffered);
  EXPECT_EQ(config.progress_wake, ui::ProgressWake::kAlways);
  EXPECT_EQ(config.progress_proximity_px, 24);
  EXPECT_EQ(config.progress_knob, ui::ProgressKnob::kAlways);
  EXPECT_EQ(config.progress_segments, ui::ProgressSegments::kNone);
  EXPECT_EQ(config.progress_preview, ui::ProgressPreview::kTime);
  EXPECT_EQ(config.time_mode, ui::TimeMode::kElapsedTotal);
  EXPECT_TRUE(config.time_toggle.empty());
  EXPECT_EQ(config.controls_idle, ui::IdleMode::kHidden);
}

TEST_F(PlayerUiAdapterTest, ConfigFollowsTheProgressTrackSettings) {
  Attach();
  SetUser("ui.progress.rest", "hidden");
  SetUser("ui.progress.wake", "proximity");
  SetUser("ui.progress.proximity_px", "40");
  SetUser("ui.progress.knob", "awake");
  SetUser("ui.progress.segments", "chapters");
  SetUser("ui.progress.preview", "thumbnail");
  SetUser("ui.controls.idle", "progress");
  const ui::UiConfig config = Config();
  EXPECT_EQ(config.progress_rest, ui::ProgressRest::kHidden);
  EXPECT_EQ(config.progress_wake, ui::ProgressWake::kProximity);
  EXPECT_EQ(config.progress_proximity_px, 40);
  EXPECT_EQ(config.progress_knob, ui::ProgressKnob::kAwake);
  EXPECT_EQ(config.progress_segments, ui::ProgressSegments::kChapters);
  EXPECT_EQ(config.progress_preview, ui::ProgressPreview::kThumbnail);
  EXPECT_EQ(config.controls_idle, ui::IdleMode::kProgress);
  SetUser("ui.progress.rest", "line");
  SetUser("ui.progress.wake", "hover");
  EXPECT_EQ(Config().progress_rest, ui::ProgressRest::kLine);
  EXPECT_EQ(Config().progress_wake, ui::ProgressWake::kHover);
}

TEST_F(PlayerUiAdapterTest, ConfigFollowsTheTimeSettings) {
  Attach();
  SetUser("ui.time.mode", "split_remaining");
  SetUser("ui.time.toggle",
          "split_remaining,not_a_mode,remaining,elapsed_total");
  const ui::UiConfig config = Config();
  EXPECT_EQ(config.time_mode, ui::TimeMode::kSplitRemaining);
  EXPECT_EQ(config.time_toggle,
            (std::vector<ui::TimeMode>{ui::TimeMode::kSplitRemaining,
                                       ui::TimeMode::kRemaining,
                                       ui::TimeMode::kElapsedTotal}));
  SetUser("ui.time.mode", "elapsed_remaining");
  EXPECT_EQ(Config().time_mode, ui::TimeMode::kElapsedRemaining);
  SetUser("ui.time.mode", "split_total");
  EXPECT_EQ(Config().time_mode, ui::TimeMode::kSplitTotal);
  SetUser("ui.time.mode", "remaining");
  EXPECT_EQ(Config().time_mode, ui::TimeMode::kRemaining);
}

TEST_F(PlayerUiAdapterTest, ConfigFollowsTheDefaultSeekModeSetting) {
  Attach();
  SetUser("playback.seek.default_mode", "fast");
  EXPECT_EQ(Config().default_seek_mode, ui::DefaultSeekMode::kFast);
  SetUser("playback.seek.default_mode", "accurate");
  EXPECT_EQ(Config().default_seek_mode, ui::DefaultSeekMode::kAccurate);
}

TEST_F(PlayerUiAdapterTest, ConfigFollowsTheReducedMotionSetting) {
  Attach();
  EXPECT_EQ(Config().motion, ui::MotionPreference::kPlatform);
  SetUser("ui.motion.reduce", "always");
  EXPECT_EQ(Config().motion, ui::MotionPreference::kReduced);
  SetUser("ui.motion.reduce", "never");
  EXPECT_EQ(Config().motion, ui::MotionPreference::kFull);
}

TEST_F(PlayerUiAdapterTest, TheUiConfigKeysAreThoseTheConfigurationReads) {
  EXPECT_TRUE(IsUiConfigSetting("ui.controls.hidden"));
  EXPECT_TRUE(IsUiConfigSetting("ui.pip.auto_enter"));
  EXPECT_TRUE(IsUiConfigSetting("ads.ui.show_countdown"));
  EXPECT_TRUE(IsUiConfigSetting("playback.seek.default_mode"));
  EXPECT_FALSE(IsUiConfigSetting("buffer.forward_goal_ms"));
  EXPECT_FALSE(IsUiConfigSetting("playback.seek.fast_mode_snap"));
  EXPECT_FALSE(IsUiConfigSetting("network.cmcd.enabled"));
}

class UiConfigWatchTest : public PlayerUiAdapterTest {
 protected:
  void Watch(ui::Layout layout, bool rtl) {
    Attach();
    Do([this, layout, rtl] {
      watch_ = WatchUiConfig(
          *player_, layout, rtl,
          [this](ui::UiConfig config) { seen_.push_back(std::move(config)); });
    });
  }

  void TearDown() override {
    Do([this] { watch_.Cancel(); });
    PlayerUiAdapterTest::TearDown();
  }

  player::Subscription watch_;
  std::vector<ui::UiConfig> seen_;
};

TEST_F(UiConfigWatchTest, AThemeLayerRefreshesTheConfigurationAndCanBeCleared) {
  Watch(ui::Layout::kDesktop, false);
  Do([this] {
    ASSERT_TRUE(
        player::internal::SettingsAccess::ReplaceTheme(player_->settings(), R"({
          "ui.progress.knob": "never",
          "ui.progress.preview": "time",
          "ui.progress.rest": "line",
          "ui.progress.segments": "none",
          "ui.progress.wake": "hover",
          "ui.time.mode": "elapsed_total",
          "ui.video.fill.color": "#000000",
          "ui.video.fill.mode": "solid"
        })")
            .ok());
  });
  ASSERT_FALSE(seen_.empty());
  EXPECT_EQ(seen_.back().progress_knob, ui::ProgressKnob::kNever);
  EXPECT_EQ(seen_.back().progress_rest, ui::ProgressRest::kLine);
  seen_.clear();
  Do([this] {
    player::internal::SettingsAccess::ClearTheme(player_->settings());
  });
  ASSERT_FALSE(seen_.empty());
  EXPECT_EQ(seen_.back().progress_knob, ui::ProgressKnob::kAlways);
  EXPECT_EQ(seen_.back().progress_rest, ui::ProgressRest::kBuffered);
}

TEST_F(UiConfigWatchTest,
       AChangedKeyDeliversAFreshConfigurationOnTheControlSequence) {
  Watch(ui::Layout::kTv, true);
  EXPECT_TRUE(seen_.empty());
  SetUser("ui.controls.auto_hide_ms", "1500");
  ASSERT_EQ(seen_.size(), 1U);
  EXPECT_EQ(seen_.back().auto_hide_ms, 1500);
  EXPECT_EQ(seen_.back().layout, ui::Layout::kTv);
  EXPECT_TRUE(seen_.back().rtl);
}

TEST_F(UiConfigWatchTest, EveryUiKeyFamilyIsDelivered) {
  Watch(ui::Layout::kDesktop, false);
  SetUser("ui.controls.hidden", "mute,volume");
  SetUser("ads.ui.show_countdown", "false");
  SetUser("playback.seek.default_mode", "fast");
  ASSERT_EQ(seen_.size(), 3U);
  EXPECT_EQ(seen_[0].hidden_controls,
            (std::vector<std::string>{"mute", "volume"}));
  EXPECT_FALSE(seen_[1].ads_show_countdown);
  EXPECT_EQ(seen_[2].default_seek_mode, ui::DefaultSeekMode::kFast);
}

TEST_F(UiConfigWatchTest, OtherKeysAreNotDelivered) {
  Watch(ui::Layout::kDesktop, false);
  SetUser("buffer.forward_goal_ms", "2000");
  Do([this] {
    ASSERT_FALSE(player_->settings()
                     .Set("buffer.back_goal_ms", std::int64_t{1000})
                     .has_value());
  });
  EXPECT_TRUE(seen_.empty());
}

TEST_F(UiConfigWatchTest, ACancelledWatchReceivesNothing) {
  Watch(ui::Layout::kDesktop, false);
  Do([this] { watch_.Cancel(); });
  EXPECT_FALSE(watch_.active());
  SetUser("ui.controls.auto_hide_ms", "1500");
  EXPECT_TRUE(seen_.empty());
}

TEST_F(UiConfigWatchTest, ATaskQueuedBeforeCancellationIsNotDelivered) {
  Watch(ui::Layout::kDesktop, false);
  ASSERT_TRUE(player::internal::SettingsAccess::SetUserFromString(
                  player_->settings(), "ui.controls.auto_hide_ms", "900")
                  .ok());
  watch_.Cancel();
  env_.RunUntilIdle();
  EXPECT_TRUE(seen_.empty());
}

TEST_F(UiConfigWatchTest, ACallbackMayCancelItsOwnWatch) {
  Attach();
  Do([this] {
    watch_ = WatchUiConfig(*player_, ui::Layout::kDesktop, false,
                           [this](ui::UiConfig config) {
                             seen_.push_back(std::move(config));
                             watch_.Cancel();
                           });
  });
  SetUser("ui.controls.auto_hide_ms", "1500");
  SetUser("ui.controls.auto_hide_ms", "1600");
  EXPECT_EQ(seen_.size(), 1U);
}

TEST_F(UiConfigWatchTest,
       ACallbackThatDestroysThePlayerSilencesTheOtherWatches) {
  Attach();
  bool second_called = false;
  player::Subscription second;
  Do([this, &second, &second_called] {
    watch_ = WatchUiConfig(*player_, ui::Layout::kDesktop, false,
                           [this](ui::UiConfig config) {
                             seen_.push_back(std::move(config));
                             adapter_.reset();
                             probe_.reset();
                             player_.reset();
                           });
    second = WatchUiConfig(
        *player_, ui::Layout::kMobile, false,
        [&second_called](const ui::UiConfig&) { second_called = true; });
  });
  SetUser("ui.controls.auto_hide_ms", "1500");
  EXPECT_EQ(player_, nullptr);
  EXPECT_EQ(seen_.size(), 1U);
  EXPECT_FALSE(second_called);
  Do([&second] { second.Cancel(); });
}

TEST_F(UiConfigWatchTest, TwoWatchesBothHearAChange) {
  Watch(ui::Layout::kDesktop, false);
  std::vector<ui::UiConfig> other;
  player::Subscription second;
  Do([this, &other, &second] {
    second = WatchUiConfig(
        *player_, ui::Layout::kMobile, false,
        [&other](ui::UiConfig config) { other.push_back(std::move(config)); });
  });
  SetUser("ui.controls.volume_step", "0.1");
  EXPECT_EQ(seen_.size(), 1U);
  ASSERT_EQ(other.size(), 1U);
  EXPECT_EQ(other.back().layout, ui::Layout::kMobile);
  Do([&second] { second.Cancel(); });
}

TEST_F(PlayerUiAdapterTest, ConfigFollowsTheAutoHideSetting) {
  Attach();
  SetUser("ui.controls.auto_hide_ms", "1234");
  EXPECT_EQ(Config().auto_hide_ms, 1234);
}

TEST_F(PlayerUiAdapterTest, ConfigFollowsTheSeekStepSetting) {
  Attach();
  SetUser("ui.controls.seek_step_ms", "10000");
  EXPECT_EQ(Config().seek_step_ms, 10000);
}

TEST_F(PlayerUiAdapterTest, TheTelevisionLayoutTakesTheTelevisionSeekStep) {
  Attach();
  EXPECT_EQ(Config(ui::Layout::kTv).seek_step_ms, 10000);
  EXPECT_EQ(Config(ui::Layout::kMobile).seek_step_ms, 5000);
  EXPECT_EQ(Config(ui::Layout::kDesktop).seek_step_ms, 5000);
}

TEST_F(PlayerUiAdapterTest, AChosenSeekStepAlsoAppliesOnTelevision) {
  Attach();
  SetUser("ui.controls.seek_step_ms", "7000");
  EXPECT_EQ(Config(ui::Layout::kTv).seek_step_ms, 7000);
  EXPECT_EQ(Config(ui::Layout::kDesktop).seek_step_ms, 7000);
}

TEST_F(PlayerUiAdapterTest, ConfigFollowsTheVolumeStepSetting) {
  Attach();
  SetUser("ui.controls.volume_step", "0.1");
  EXPECT_EQ(Config().volume_step, 0.1);
}

TEST_F(PlayerUiAdapterTest, ConfigFollowsTheSpinnerDelaySetting) {
  Attach();
  SetUser("ui.spinner.delay_ms", "0");
  EXPECT_EQ(Config().spinner_delay_ms, 0);
  SetUser("ui.spinner.delay_ms", "750");
  EXPECT_EQ(Config().spinner_delay_ms, 750);
}

TEST_F(PlayerUiAdapterTest, ConfigFollowsTheHiddenControlsSetting) {
  Attach();
  SetUser("ui.controls.hidden", "mute,volume");
  EXPECT_EQ(Config().hidden_controls,
            (std::vector<std::string>{"mute", "volume"}));
  EXPECT_TRUE(Config().control_order.empty());
}

TEST_F(PlayerUiAdapterTest, ConfigFollowsTheControlOrderSetting) {
  Attach();
  SetUser("ui.controls.order", "fullscreen,settings,mute");
  EXPECT_EQ(Config().control_order,
            (std::vector<std::string>{"fullscreen", "settings", "mute"}));
  EXPECT_TRUE(Config().hidden_controls.empty());
}

TEST_F(PlayerUiAdapterTest, ConfigFollowsTheEffectivePipAutoEnterSetting) {
  Attach();
  for (const std::string_view value : {"true", "false"}) {
    SetUser("ui.pip.auto_enter", value);
    const std::optional<player::SettingValue> effective =
        player_->settings().Get("ui.pip.auto_enter");
    ASSERT_TRUE(effective.has_value());
    EXPECT_EQ(Config().pip_auto_enter, std::get<bool>(*effective)) << value;
  }
}

TEST_F(PlayerUiAdapterTest, ConfigFollowsTheEffectivePipEnabledSetting) {
  Attach();
  for (const std::string_view value :
       {std::string_view("false"), std::string_view("true")}) {
    SetUser("ui.pip.enabled", value);
    const std::optional<player::SettingValue> effective =
        player_->settings().Get("ui.pip.enabled");
    ASSERT_TRUE(effective.has_value());
    EXPECT_EQ(Config().pip_enabled, std::get<bool>(*effective)) << value;
  }
}

TEST_F(PlayerUiAdapterTest, ConfigFollowsTheEffectivePipMirrorCaptionsSetting) {
  Attach();
  for (const std::string_view value : {"false", "true"}) {
    SetUser("ui.pip.mirror_captions", value);
    const std::optional<player::SettingValue> effective =
        player_->settings().Get("ui.pip.mirror_captions");
    ASSERT_TRUE(effective.has_value());
    EXPECT_EQ(Config().pip_mirror_captions, std::get<bool>(*effective))
        << value;
  }
}

TEST_F(PlayerUiAdapterTest, ConfigFollowsTheAdCountdownSetting) {
  Attach();
  SetUser("ads.ui.show_countdown", "false");
  EXPECT_FALSE(Config().ads_show_countdown);
  EXPECT_TRUE(Config().ads_show_pod_position);
}

TEST_F(PlayerUiAdapterTest, ConfigFollowsTheAdPodPositionSetting) {
  Attach();
  SetUser("ads.ui.show_pod_position", "false");
  EXPECT_FALSE(Config().ads_show_pod_position);
  EXPECT_TRUE(Config().ads_show_countdown);
}

TEST_F(PlayerUiAdapterTest, ConfigMapsEveryAdKeyboardShortcutPolicy) {
  Attach();
  SetUser("ads.ui.keyboard_shortcuts_during_ads", "none");
  EXPECT_EQ(Config().ads_keyboard_shortcuts, ui::AdKeyboardShortcuts::kNone);
  SetUser("ads.ui.keyboard_shortcuts_during_ads", "all");
  EXPECT_EQ(Config().ads_keyboard_shortcuts, ui::AdKeyboardShortcuts::kAll);
  SetUser("ads.ui.keyboard_shortcuts_during_ads", "media_keys_only");
  EXPECT_EQ(Config().ads_keyboard_shortcuts,
            ui::AdKeyboardShortcuts::kMediaKeysOnly);
}

TEST_F(PlayerUiAdapterTest, ConfigPassesTheLayoutAndDirectionThrough) {
  Attach();
  for (const ui::Layout layout :
       {ui::Layout::kDesktop, ui::Layout::kMobile, ui::Layout::kTv}) {
    EXPECT_EQ(Config(layout, false).layout, layout);
    EXPECT_FALSE(Config(layout, false).rtl);
    EXPECT_EQ(Config(layout, true).layout, layout);
    EXPECT_TRUE(Config(layout, true).rtl);
  }
}

class PlayerUiDriverTest : public PlayerUiAdapterTest {
 protected:
  void TearDown() override {
    Do([this] { driver_.reset(); });
    PlayerUiAdapterTest::TearDown();
  }

  void Drive() {
    Attach();
    CreateDriver();
  }

  void CreateDriver() {
    Do([this] {
      ui::UiDriver::Options options;
      options.config = Config();
      options.post_delayed_task = [this](std::function<void()> task,
                                         ui::Micros delay_us) {
        static_cast<void>(delay_us);
        timers_.push_back(std::move(task));
      };
      options.request_frame = [this] { ++frames_requested_; };
      driver_ = std::make_unique<ui::UiDriver>(env_.clock(), *adapter_,
                                               std::move(options));
    });
  }

  void Send(const ui::Intent& intent) {
    Do([this, intent] { driver_->Dispatch(intent); });
  }

  void PickMenuItem(std::uint32_t submenu, std::uint32_t item) {
    Send(ui::Activate{.id = ui::ControlId::kSettings});
    Send(ui::MenuPick{.index = submenu});
    Send(ui::MenuPick{.index = item});
  }

  [[nodiscard]] ui::PlaybackPhase Phase() {
    return driver_->TakeSnapshot()->modes.phase;
  }

  std::vector<std::function<void()>> timers_;
  int frames_requested_ = 0;
  std::unique_ptr<ui::UiDriver> driver_;
};

TEST_F(PlayerUiDriverTest, AnIdlePlayerShowsTheIdlePhase) {
  Drive();
  EXPECT_EQ(Phase(), ui::PlaybackPhase::kIdle);
}

TEST_F(PlayerUiDriverTest, SettingASourceShowsLoading) {
  Drive();
  Load();
  Dispatch();
  EXPECT_EQ(Phase(), ui::PlaybackPhase::kLoading);
  EXPECT_GT(frames_requested_, 0);
}

TEST_F(PlayerUiDriverTest, APrerolledPlayerShowsPausedWithItsDuration) {
  Drive();
  ToPrerolled();
  Dispatch();
  const auto snapshot = driver_->TakeSnapshot();
  EXPECT_EQ(snapshot->modes.phase, ui::PlaybackPhase::kPaused);
  EXPECT_TRUE(snapshot->seek_bar.duration_known);
  EXPECT_EQ(snapshot->seek_bar.duration_us, 3'000'000);
  EXPECT_FALSE(snapshot->seek_bar.live);
}

TEST_F(PlayerUiDriverTest, TheMenuListsTheTracksOfTheRealPlayer) {
  Drive();
  ToPrerolled();
  Dispatch();
  const auto snapshot = driver_->TakeSnapshot();
  ASSERT_NE(snapshot->menu.root, nullptr);
  ASSERT_EQ(snapshot->menu.root->children.size(), 3U);
  const ui::MenuNode& audio = snapshot->menu.root->children[0];
  const ui::MenuNode& quality = snapshot->menu.root->children[1];
  EXPECT_EQ(audio.id, "audio");
  ASSERT_EQ(audio.children.size(), 2U);
  EXPECT_EQ(audio.children[0].id, "audio:audio-en");
  EXPECT_TRUE(audio.children[0].selected);
  EXPECT_EQ(audio.children[1].id, "audio:audio-es");
  EXPECT_FALSE(audio.children[1].selected);
  EXPECT_EQ(quality.id, "quality");
  ASSERT_EQ(quality.children.size(), 3U);
  EXPECT_EQ(quality.children[0].id, "quality:auto");
  EXPECT_TRUE(quality.children[0].selected);
  EXPECT_EQ(quality.children[1].id, "quality:track:video-low");
  EXPECT_EQ(quality.children[2].id, "quality:track:video-high");
}

TEST_F(PlayerUiDriverTest, ATextTrackAddsTheCaptionsMenuAndTheCKeyTogglesIt) {
  Drive();
  ToPrerolled();
  Dispatch();
  Do([this] {
    static_cast<void>(player_->AddTextTrack(player::TextTrackKind::kSubtitles,
                                            "English", "en"));
  });
  Dispatch();
  auto snapshot = driver_->TakeSnapshot();
  ASSERT_EQ(snapshot->menu.root->children.size(), 4U);
  EXPECT_EQ(snapshot->menu.root->children[2].id, "captions");
  EXPECT_TRUE(snapshot->menu.root->children[2].children[0].selected);
  Do([this] { EXPECT_TRUE(driver_->DispatchKey("c")); });
  Do([this] {
    EXPECT_EQ(player_->text_tracks().item(0)->mode(),
              player::TextTrackMode::kShowing);
  });
  Dispatch();
  snapshot = driver_->TakeSnapshot();
  EXPECT_TRUE(snapshot->menu.root->children[2].children[1].selected);
  EXPECT_FALSE(snapshot->menu.root->children[2].children[0].selected);
  Do([this] { EXPECT_TRUE(driver_->DispatchKey("c")); });
  Do([this] {
    EXPECT_EQ(player_->text_tracks().item(0)->mode(),
              player::TextTrackMode::kDisabled);
  });
}

TEST_F(PlayerUiDriverTest, ASpeedChoiceChangesTheRateOfTheRealPlayer) {
  Drive();
  ToPrerolled();
  Dispatch();
  PickMenuItem(2, 4);
  Do([this] { EXPECT_EQ(player_->playback_rate(), 1.5); });
  Dispatch();
  const auto snapshot = driver_->TakeSnapshot();
  const ui::MenuNode& speed = snapshot->menu.root->children[2];
  EXPECT_EQ(speed.id, "speed");
  EXPECT_TRUE(speed.children[4].selected);
  EXPECT_FALSE(speed.children[2].selected);
}

TEST_F(PlayerUiDriverTest, TogglePlayStartsTheRealPlayer) {
  Drive();
  ToPrerolled();
  Dispatch();
  ASSERT_TRUE(player_->paused());
  Send(ui::TogglePlay{});
  EXPECT_FALSE(player_->paused());
  PortState(PlayerState::kPresenting);
  Dispatch();
  EXPECT_EQ(Phase(), ui::PlaybackPhase::kPlaying);
  EXPECT_FALSE(driver_->State().media.paused);
}

TEST_F(PlayerUiDriverTest, TogglePlayPausesAPlayingPlayer) {
  Drive();
  ToPlaying();
  Dispatch();
  ASSERT_EQ(Phase(), ui::PlaybackPhase::kPlaying);
  Send(ui::TogglePlay{});
  EXPECT_TRUE(player_->paused());
  Dispatch();
  EXPECT_EQ(Phase(), ui::PlaybackPhase::kPaused);
}

TEST_F(PlayerUiDriverTest, ARejectedPlayLeavesTheUiPaused) {
  Drive();
  ToPrerolled();
  Dispatch();
  allow_playback_ = false;
  Send(ui::TogglePlay{});
  Dispatch();
  EXPECT_TRUE(player_->paused());
  EXPECT_EQ(Phase(), ui::PlaybackPhase::kPaused);
  EXPECT_TRUE(driver_->State().media.paused);
}

TEST_F(PlayerUiDriverTest, VolumeIntentsReachThePlayerAndComeBack) {
  Drive();
  ToPrerolled();
  Dispatch();
  Send(ui::SetVolume{.volume = 0.25});
  EXPECT_EQ(player_->volume(), 0.25);
  Send(ui::ToggleMute{});
  EXPECT_TRUE(player_->muted());
  Dispatch();
  EXPECT_EQ(driver_->State().media.volume, 0.25);
  EXPECT_TRUE(driver_->State().media.muted);
}

TEST_F(PlayerUiDriverTest, SeekingToAFractionSeeksTheRealPlayer) {
  Drive();
  ToPrerolled();
  Dispatch();
  Send(ui::SeekToFraction{.fraction = 0.5});
  EXPECT_TRUE(player_->seeking());
  double time = 0.0;
  Do([&] { time = player_->current_time(); });
  EXPECT_EQ(time, 1.5);
}

TEST_F(PlayerUiDriverTest, PickingAnAudioItemEnablesThatTrack) {
  Drive();
  ToPrerolled();
  Dispatch();
  PickMenuItem(0, 1);
  EXPECT_EQ(source_->audio_selections, (std::vector<std::string>{"audio-es"}));
  const std::vector<player::AudioTrack> tracks = player_->audio_tracks();
  ASSERT_EQ(tracks.size(), 2U);
  EXPECT_FALSE(tracks[0].enabled);
  EXPECT_TRUE(tracks[1].enabled);
  Dispatch();
  const auto snapshot = driver_->TakeSnapshot();
  EXPECT_FALSE(snapshot->menu.root->children[0].children[0].selected);
  EXPECT_TRUE(snapshot->menu.root->children[0].children[1].selected);
  EXPECT_EQ(driver_->PeekHostEffect(), nullptr);
}

TEST_F(PlayerUiDriverTest, PickingAQualityItemSelectsThatTrack) {
  Drive();
  ToPrerolled();
  Dispatch();
  PickMenuItem(1, 2);
  EXPECT_EQ(source_->video_selections,
            (std::vector<std::string>{"video-high"}));
  EXPECT_TRUE(
      driver_->TakeSnapshot()->menu.root->children[1].children[2].selected);
  PickMenuItem(1, 0);
  EXPECT_EQ(source_->video_selection_clears, 1U);
  EXPECT_TRUE(
      driver_->TakeSnapshot()->menu.root->children[1].children[0].selected);
}

TEST_F(PlayerUiDriverTest, ADriverAttachedMidPlaybackReproducesThePlayer) {
  Attach();
  ToPlaying();
  Dispatch();
  CreateDriver();
  const auto snapshot = driver_->TakeSnapshot();
  EXPECT_EQ(snapshot->modes.phase, ui::PlaybackPhase::kPlaying);
  EXPECT_EQ(snapshot->seek_bar.duration_us, 3'000'000);
  ASSERT_NE(snapshot->menu.root, nullptr);
  EXPECT_EQ(snapshot->menu.root->children.size(), 3U);
}

TEST_F(PlayerUiDriverTest, ASourceChangeMidPlaybackLeavesThePlayButtonPaused) {
  Drive();
  ToPlaying();
  Dispatch();
  ASSERT_EQ(Phase(), ui::PlaybackPhase::kPlaying);
  Load();
  Dispatch();
  EXPECT_EQ(Phase(), ui::PlaybackPhase::kLoading);
  EXPECT_TRUE(driver_->State().media.paused);
}

TEST_F(PlayerUiDriverTest, AFailedLoadShowsTheErrorPanel) {
  Drive();
  Load();
  Do([this] {
    source_->FailOpen(
        player::test::DetailFor(base::ErrorCode::kNetworkAccessDenied));
  });
  Dispatch();
  const auto snapshot = driver_->TakeSnapshot();
  EXPECT_EQ(snapshot->modes.phase, ui::PlaybackPhase::kError);
  ASSERT_TRUE(snapshot->modes.error.has_value());
  EXPECT_EQ(snapshot->modes.error->code, base::ErrorCode::kNetworkAccessDenied);
}

TEST_F(PlayerUiDriverTest, DestroyingDriverThenAdapterThenPlayerIsClean) {
  Drive();
  ToPlaying();
  Dispatch();
  ASSERT_FALSE(timers_.empty());
  Send(ui::TogglePlay{});
  Do([this] { driver_.reset(); });
  const int frames = frames_requested_;
  Dispatch();
  DestroyAdapter();
  Dispatch();
  Destroy();
  for (const std::function<void()>& timer : timers_) {
    timer();
  }
  EXPECT_EQ(frames_requested_, frames);
  EXPECT_EQ(player_, nullptr);
}

}
}
