#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/time/time.h"
#include "gtest/gtest.h"
#include "penumbra/interface/evidence.h"
#include "penumbra/interface/port_types.h"
#include "player_fixture.h"
#include "umbra/observability/evidence_format.h"
#include "umbra/player/events.h"
#include "umbra/player/player.h"

namespace umbra::player {
namespace {

using penumbra::PlayerState;
using test::PlayerFixture;

std::string TextField(std::string_view line, std::string_view name) {
  const std::string key = "\"" + std::string(name) + "\":\"";
  const size_t start = line.find(key);
  if (start == std::string_view::npos) {
    return {};
  }
  const size_t from = start + key.size();
  return std::string(line.substr(from, line.find('"', from) - from));
}

int64_t NumberField(std::string_view line, std::string_view name) {
  const std::string key = "\"" + std::string(name) + "\":";
  const size_t start = line.find(key);
  if (start == std::string_view::npos) {
    return -1;
  }
  return std::stoll(std::string(line.substr(start + key.size())));
}

struct Delivered {
  std::string name;
  double seconds;
};

std::string RecordedName(EventType type) {
  return TextField(observability::FormatEvidenceRecord(
                       observability::MediaEventEvidence(type, 0)),
                   "event");
}

class EvidenceTest : public PlayerFixture {
 protected:
  EvidenceTest() {
    options_.evidence_sink = [this](std::string_view line) {
      if (!sequence_runner_->RunsTasksInCurrentSequence()) {
        off_sequence_ = true;
      }
      lines_.emplace_back(line);
    };
  }

  template <typename... Events>
  void Listen() {
    (subscriptions_.push_back(
         player_->AddEventListener<Events>([this](const Events& event) {
           delivered_.push_back(
               {RecordedName(Events::kType), event.state.current_time});
         })),
     ...);
  }

  void ListenToEveryEvent() {
    Listen<LoadStartEvent, ProgressEvent, SuspendEvent, AbortEvent, ErrorEvent,
           EmptiedEvent, StalledEvent, LoadedMetadataEvent, LoadedDataEvent,
           CanPlayEvent, CanPlayThroughEvent, PlayingEvent, WaitingEvent,
           SeekingEvent, SeekedEvent, EndedEvent, DurationChangeEvent,
           TimeUpdateEvent, PlayEvent, PauseEvent, RateChangeEvent, ResizeEvent,
           VolumeChangeEvent, WarningEvent, AudioTrackAddEvent,
           AudioTrackRemoveEvent, AudioTracksChangeEvent, VideoTrackAddEvent,
           VideoTrackRemoveEvent, VideoTracksChangeEvent, TextTrackAddEvent,
           TextTrackRemoveEvent, TextTracksChangeEvent>();
  }

  std::vector<std::string> Lines(std::string_view kind) const {
    std::vector<std::string> result;
    for (const std::string& line : lines_) {
      if (TextField(line, "kind") == kind) {
        result.push_back(line);
      }
    }
    return result;
  }

  std::vector<Delivered> RecordedEvents() const {
    std::vector<Delivered> result;
    for (const std::string& line : Lines("media_event")) {
      result.push_back(
          {TextField(line, "event"),
           static_cast<double>(NumberField(line, "current_time_us")) /
               1'000'000.0});
    }
    return result;
  }

  void WriteFromPort(uint32_t track, int64_t frames) {
    Fake()->Config().evidence->Record(
        {.kind = penumbra::EvidenceKind::kAudioRendered,
         .detail = 0,
         .track_id = track,
         .ticket = Fake()->Ticket(),
         .monotonic_ns = penumbra::kEvidenceUnknown,
         .media_time_us = penumbra::kEvidenceUnknown,
         .clock_time_us = penumbra::kEvidenceUnknown,
         .duration_us = penumbra::kEvidenceUnknown,
         .count = frames,
         .value = penumbra::kEvidenceUnknown});
  }

  void Drain() { env_.FastForwardBy(absl::Milliseconds(100)); }

  void TearDown() override {
    subscriptions_.clear();
    PlayerFixture::TearDown();
  }

  std::vector<std::string> lines_;
  std::vector<Delivered> delivered_;
  std::vector<Subscription> subscriptions_;
  bool off_sequence_ = false;
};

TEST_F(EvidenceTest, WithoutASinkThereIsNoLogAndThePortGetsNoRecorder) {
  options_.evidence_sink = nullptr;
  Create();
  SetSrc("https://example.test/a.mp4");
  Open();
  ASSERT_NE(Fake(), nullptr);
  EXPECT_EQ(Fake()->Config().evidence, nullptr);
  env_.FastForwardBy(absl::Seconds(1));
  EXPECT_TRUE(lines_.empty());
}

TEST_F(EvidenceTest, WithASinkThePortGetsTheRecorderOfEveryPortPlayer) {
  Create();
  SetSrc("https://example.test/a.mp4");
  Open();
  ASSERT_NE(Fake(), nullptr);
  ASSERT_NE(Fake()->Config().evidence, nullptr);
  const auto recorder = Fake()->Config().evidence;
  Do([this] {
    ASSERT_TRUE(
        Fake()
            ->ReportError({.status = absl::UnavailableError("lost"),
                           .category = penumbra::PortErrorCategory::kPlatform,
                           .recovery = penumbra::RecoveryHint::kRecreate})
            .ok());
  });
  ASSERT_EQ(port_.PlayersCreated(), 2U);
  EXPECT_EQ(Fake()->Config().evidence, recorder);
}

TEST_F(EvidenceTest, TheHeaderComesFirstWithoutAnyOtherCall) {
  Create();
  ASSERT_EQ(lines_.size(), 1U);
  EXPECT_EQ(lines_.front(),
            R"({"schema":1,"kind":"header","producer":"umbra"})");
}

TEST_F(EvidenceTest, MediaEventsFollowTheDeliveryOrderWithTheirCurrentTime) {
  Create();
  ListenToEveryEvent();
  SetSrc("https://example.test/a.mp4", 600);
  Open();
  Preroll();
  StartPlayback();
  PortState(PlayerState::kPresenting);
  Grant(test::kVideoTrack);
  Grant(test::kAudioTrack);
  Dispatch();
  Drain();
  ASSERT_TRUE(player_->ended());
  ASSERT_GT(delivered_.size(), 8U);
  EXPECT_EQ(delivered_.front().name, "loadstart");
  EXPECT_EQ(std::count_if(
                delivered_.begin(), delivered_.end(),
                [](const Delivered& event) { return event.name == "ended"; }),
            1);
  const std::vector<Delivered> recorded = RecordedEvents();
  ASSERT_EQ(recorded.size(), delivered_.size());
  for (size_t index = 0; index < recorded.size(); ++index) {
    EXPECT_EQ(recorded[index].name, delivered_[index].name) << index;
    EXPECT_NEAR(recorded[index].seconds, delivered_[index].seconds, 1e-9)
        << index;
  }
  EXPECT_EQ(lines_.front(),
            R"({"schema":1,"kind":"header","producer":"umbra"})");
  EXPECT_FALSE(off_sequence_);
}

TEST_F(EvidenceTest, EventsThatANewLoadDiscardedLeaveNoRecord) {
  Create();
  ListenToEveryEvent();
  SetSrc("https://example.test/a.mp4");
  Open();
  SetSrc("https://example.test/b.mp4");
  Open();
  Dispatch();
  Drain();
  const std::vector<Delivered> recorded = RecordedEvents();
  ASSERT_FALSE(delivered_.empty());
  ASSERT_EQ(recorded.size(), delivered_.size());
  for (size_t index = 0; index < recorded.size(); ++index) {
    EXPECT_EQ(recorded[index].name, delivered_[index].name) << index;
  }
}

TEST_F(EvidenceTest, TrackListEventsPassThroughTheSamePlace) {
  Create();
  ListenToEveryEvent();
  SetSrc("https://example.test/a.mp4");
  Open();
  Dispatch();
  Do([this] { EXPECT_TRUE(player_->SelectAudioTrack("audio-es")); });
  Dispatch();
  Drain();
  const std::vector<Delivered> recorded = RecordedEvents();
  ASSERT_EQ(recorded.size(), delivered_.size());
  bool saw_track_event = false;
  for (size_t index = 0; index < recorded.size(); ++index) {
    EXPECT_EQ(recorded[index].name, delivered_[index].name) << index;
    saw_track_event = saw_track_event || recorded[index].name.find(
                                             "audiotrack") != std::string::npos;
  }
  EXPECT_TRUE(saw_track_event);
}

TEST_F(EvidenceTest, AnAccurateSeekWritesTheTicketTheTargetAndThePosition) {
  Create();
  SetSrc("https://example.test/a.mp4");
  Open();
  Preroll();
  Do([&] { EXPECT_TRUE(player_->set_current_time(2.0)); });
  Drain();
  const std::vector<std::string> seeks = Lines("seek");
  ASSERT_EQ(seeks.size(), 1U);
  EXPECT_EQ(static_cast<uint64_t>(NumberField(seeks[0], "ticket")),
            Fake()->Ticket());
  EXPECT_EQ(TextField(seeks[0], "mode"), "accurate");
  EXPECT_EQ(NumberField(seeks[0], "target_us"), 2'000'000);
  EXPECT_EQ(NumberField(seeks[0], "resolved_us"), 2'000'000);
}

TEST_F(EvidenceTest, AFastSeekWritesTheKeyFramePositionItResolvedTo) {
  Create();
  SetSrc("https://example.test/a.mp4");
  Open();
  Preroll();
  source_->keyframe_interval_ms = 1000;
  Do([&] { EXPECT_TRUE(player_->FastSeek(1.6)); });
  Drain();
  const std::vector<std::string> seeks = Lines("seek");
  ASSERT_EQ(seeks.size(), 1U);
  EXPECT_EQ(TextField(seeks[0], "mode"), "fast");
  EXPECT_EQ(NumberField(seeks[0], "target_us"), 1'600'000);
  EXPECT_EQ(NumberField(seeks[0], "resolved_us"), 1'000'000);
  EXPECT_EQ(static_cast<uint64_t>(NumberField(seeks[0], "ticket")),
            Fake()->Ticket());
}

TEST_F(EvidenceTest, TheStartPositionIsASeekLikeAnyOther) {
  Create();
  SetSrc("https://example.test/a.mp4");
  Do([&] { EXPECT_TRUE(player_->set_current_time(1.5)); });
  Drain();
  EXPECT_TRUE(Lines("seek").empty());
  Open();
  Drain();
  const std::vector<std::string> seeks = Lines("seek");
  ASSERT_EQ(seeks.size(), 1U);
  EXPECT_EQ(TextField(seeks[0], "mode"), "accurate");
  EXPECT_EQ(NumberField(seeks[0], "target_us"), 1'500'000);
  EXPECT_EQ(NumberField(seeks[0], "resolved_us"), 1'500'000);
}

TEST_F(EvidenceTest, ARecreatedPortPlayerIsSeekedToThePositionAndRecorded) {
  Create();
  SetSrc("https://example.test/a.mp4");
  Open();
  Preroll();
  Do([&] { EXPECT_TRUE(player_->set_current_time(2.0)); });
  Drain();
  ASSERT_EQ(Lines("seek").size(), 1U);
  const uint64_t first_ticket = Fake()->Ticket();
  Do([this] {
    ASSERT_TRUE(
        Fake()
            ->ReportError({.status = absl::UnavailableError("lost"),
                           .category = penumbra::PortErrorCategory::kPlatform,
                           .recovery = penumbra::RecoveryHint::kRecreate})
            .ok());
  });
  Drain();
  const std::vector<std::string> seeks = Lines("seek");
  ASSERT_EQ(seeks.size(), 2U);
  EXPECT_EQ(TextField(seeks[1], "mode"), "accurate");
  EXPECT_EQ(NumberField(seeks[1], "target_us"), 2'000'000);
  EXPECT_GT(static_cast<uint64_t>(NumberField(seeks[1], "ticket")),
            first_ticket);
  EXPECT_EQ(static_cast<uint64_t>(NumberField(seeks[1], "ticket")),
            Fake()->Ticket());
}

TEST_F(EvidenceTest, ThePortsRecordsReachTheSinkBetweenUmbrasOwnInOrder) {
  Create();
  SetSrc("https://example.test/a.mp4");
  Open();
  Preroll();
  Do([this] { WriteFromPort(test::kAudioTrack, 11); });
  Do([&] { EXPECT_TRUE(player_->set_current_time(1.0)); });
  Do([this] { WriteFromPort(test::kAudioTrack, 22); });
  Do([&] { EXPECT_TRUE(player_->set_current_time(2.0)); });
  Do([this] { WriteFromPort(test::kAudioTrack, 33); });
  Drain();
  std::vector<std::string> order;
  for (const std::string& line : lines_) {
    const std::string kind = TextField(line, "kind");
    if (kind == "seek") {
      order.emplace_back("seek");
    } else if (kind == "audio_rendered") {
      order.push_back("audio" + std::to_string(NumberField(line, "frames")));
    }
  }
  EXPECT_EQ(order, (std::vector<std::string>{"audio11", "seek", "audio22",
                                             "seek", "audio33"}));
}

TEST_F(EvidenceTest, TheLogIsDrainedEveryHundredMillisecondsWhateverTheState) {
  Create();
  SetSrc("https://example.test/a.mp4");
  Open();
  const size_t before = lines_.size();
  Do([this] { WriteFromPort(test::kAudioTrack, 1); });
  env_.FastForwardBy(absl::Milliseconds(99));
  EXPECT_EQ(Lines("audio_rendered").size(), 0U);
  env_.FastForwardBy(absl::Milliseconds(1));
  EXPECT_EQ(Lines("audio_rendered").size(), 1U);
  EXPECT_GT(lines_.size(), before);
  EXPECT_TRUE(player_->paused());
  Do([this] { WriteFromPort(test::kAudioTrack, 2); });
  env_.FastForwardBy(absl::Milliseconds(100));
  EXPECT_EQ(Lines("audio_rendered").size(), 2U);
}

TEST_F(EvidenceTest, ASeekStormWithoutPlayLosesNothing) {
  Create();
  SetSrc("https://example.test/a.mp4", 60000);
  Open();
  Preroll();
  for (int index = 1; index <= 200; ++index) {
    Do([&, index] {
      EXPECT_TRUE(player_->set_current_time(static_cast<double>(index) * 0.25));
    });
    if (index % 50 == 0) {
      Do([this] { WriteFromPort(test::kAudioTrack, 7); });
    }
  }
  Drain();
  const std::vector<std::string> seeks = Lines("seek");
  ASSERT_EQ(seeks.size(), 200U);
  for (size_t index = 1; index < seeks.size(); ++index) {
    EXPECT_GT(NumberField(seeks[index], "ticket"),
              NumberField(seeks[index - 1], "ticket"));
  }
  EXPECT_EQ(NumberField(seeks.back(), "target_us"), 50'000'000);
  EXPECT_EQ(Lines("audio_rendered").size(), 4U);
  EXPECT_TRUE(Lines("lost").empty());
}

TEST_F(EvidenceTest, RecordsWrittenAfterTheEndStillReachTheSink) {
  Create();
  SetSrc("https://example.test/a.mp4", 600);
  Open();
  Preroll();
  StartPlayback();
  PortState(PlayerState::kPresenting);
  Grant(test::kVideoTrack);
  Grant(test::kAudioTrack);
  Dispatch();
  ASSERT_TRUE(player_->ended());
  Do([this] { WriteFromPort(test::kAudioTrack, 5); });
  env_.FastForwardBy(absl::Seconds(1));
  EXPECT_EQ(Lines("audio_rendered").size(), 1U);
  EXPECT_TRUE(Lines("lost").empty());
}

TEST_F(EvidenceTest, TheSinkIsNeverCalledOffTheSequenceOrAfterTheDestructor) {
  Create();
  SetSrc("https://example.test/a.mp4");
  Open();
  Preroll();
  Do([this] { WriteFromPort(test::kAudioTrack, 1); });
  Destroy();
  const size_t after_destruction = lines_.size();
  EXPECT_EQ(Lines("audio_rendered").size(), 1U);
  env_.FastForwardBy(absl::Seconds(5));
  EXPECT_EQ(lines_.size(), after_destruction);
  EXPECT_FALSE(off_sequence_);
}

class PortThread {
 public:
  explicit PortThread(std::shared_ptr<penumbra::EvidenceRecorder> recorder)
      : recorder_(std::move(recorder)), thread_([this] { Run(); }) {}
  PortThread(const PortThread&) = delete;
  PortThread& operator=(const PortThread&) = delete;
  ~PortThread() { Stop(); }

  void RequestStop() noexcept {
    stop_.store(true, std::memory_order_release);
    while (!done_.load(std::memory_order_acquire)) {
      std::this_thread::yield();
    }
  }

  void Stop() {
    RequestStop();
    if (thread_.joinable()) {
      thread_.join();
    }
  }

  [[nodiscard]] int64_t Written() const {
    return written_.load(std::memory_order_acquire);
  }

 private:
  void Write() {
    const int64_t next = written_.load(std::memory_order_relaxed) + 1;
    recorder_->Record({.kind = penumbra::EvidenceKind::kAudioRendered,
                       .detail = 0,
                       .track_id = test::kAudioTrack,
                       .ticket = 1,
                       .monotonic_ns = penumbra::kEvidenceUnknown,
                       .media_time_us = penumbra::kEvidenceUnknown,
                       .clock_time_us = penumbra::kEvidenceUnknown,
                       .duration_us = penumbra::kEvidenceUnknown,
                       .count = next,
                       .value = penumbra::kEvidenceUnknown});
    written_.store(next, std::memory_order_release);
  }

  void Run() {
    constexpr int64_t kBeforeStop = 1000;
    while (Written() < kBeforeStop) {
      Write();
    }
    while (!stop_.load(std::memory_order_acquire)) {
      std::this_thread::yield();
    }
    Write();
    done_.store(true, std::memory_order_release);
  }

  std::shared_ptr<penumbra::EvidenceRecorder> recorder_;
  std::atomic<bool> stop_{false};
  std::atomic<bool> done_{false};
  std::atomic<int64_t> written_{0};
  std::thread thread_;
};

TEST_F(EvidenceTest, ARecordWrittenWhileThePortPlayerIsDestroyedIsDelivered) {
  Create();
  SetSrc("https://example.test/a.mp4");
  Open();
  PortThread writer(Fake()->Config().evidence);
  port_.OnPlayerDestroyed([&writer]() noexcept { writer.RequestStop(); });
  Destroy();
  port_.OnPlayerDestroyed(nullptr);
  const std::vector<std::string> delivered = Lines("audio_rendered");
  ASSERT_GE(writer.Written(), 1001);
  ASSERT_EQ(static_cast<int64_t>(delivered.size()), writer.Written());
  for (size_t index = 0; index < delivered.size(); ++index) {
    EXPECT_EQ(NumberField(delivered[index], "frames"),
              static_cast<int64_t>(index) + 1);
  }
  EXPECT_TRUE(Lines("lost").empty());
}

}
}
