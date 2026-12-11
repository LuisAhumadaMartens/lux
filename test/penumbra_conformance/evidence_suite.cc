#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "gtest/gtest.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/evidence.h"
#include "penumbra/interface/interface.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra_conformance/conformance.h"
#include "penumbra_conformance/port_harness.h"
#include "presentation_support.h"
#include "umbra/observability/evidence_log.h"

namespace penumbra::conformance {
namespace {

constexpr int64_t kMicrosPerSecond = 1'000'000;
constexpr int64_t kStartRate = 500'000;
constexpr int64_t kFullRate = 1'000'000;
constexpr SeekTicket kRecreatedTicket = 4;

class EvidenceCollector final : public EvidenceRecorder {
 public:
  void Record(const EvidenceRecord& record) noexcept override {
    log_.Record(record);
  }

  [[nodiscard]] int64_t NowNs() const noexcept override { return log_.NowNs(); }

  [[nodiscard]] std::vector<EvidenceRecord> Records() const {
    const std::scoped_lock lock(mutex_);
    log_.Drain(records_);
    EXPECT_EQ(log_.Lost(), 0U) << "the recorder lost evidence";
    return records_;
  }

  [[nodiscard]] size_t Size() const { return Records().size(); }

  [[nodiscard]] std::vector<EvidenceRecord> Of(
      std::initializer_list<EvidenceKind> kinds) const {
    auto records = Records();
    std::erase_if(records, [kinds](const EvidenceRecord& record) {
      return std::ranges::find(kinds, record.kind) == kinds.end();
    });
    return records;
  }

 private:
  mutable std::mutex mutex_;
  mutable umbra::observability::EvidenceLog log_;
  mutable std::vector<EvidenceRecord> records_;
};

class StateWitness {
 public:
  explicit StateWitness(std::shared_ptr<EvidenceCollector> recorder)
      : recorder_(std::move(recorder)) {}

  void Observe(const PlayerEvent& event) {
    const auto* state = std::get_if<StateChanged>(&event.detail);
    if (state == nullptr) {
      return;
    }
    const std::vector<EvidenceRecord> records =
        recorder_->Of({EvidenceKind::kPlayerState});
    const std::scoped_lock lock(mutex_);
    ++events_;
    consumed_.resize(records.size(), false);
    for (size_t index = 0; index < records.size(); ++index) {
      const EvidenceRecord& record = records[index];
      if (!consumed_[index] && record.ticket == event.ticket &&
          record.detail == static_cast<uint8_t>(state->state) &&
          record.track_id == state->track_id.value_or(0) &&
          record.count == (state->track_id.has_value() ? 1 : 0)) {
        consumed_[index] = true;
        return;
      }
    }
    problems_.push_back(
        absl::StrCat("state ", static_cast<int>(state->state), " of ticket ",
                     event.ticket, " was delivered with no record before it"));
  }

  [[nodiscard]] std::vector<std::string> Problems() const {
    const std::scoped_lock lock(mutex_);
    return problems_;
  }

  [[nodiscard]] size_t Events() const {
    const std::scoped_lock lock(mutex_);
    return events_;
  }

 private:
  std::shared_ptr<EvidenceCollector> recorder_;
  mutable std::mutex mutex_;
  std::vector<bool> consumed_;
  std::vector<std::string> problems_;
  size_t events_ = 0;
};

PlayerConfig EvidenceConfig(const PresentationFixture& fixture,
                            std::shared_ptr<EvidenceCollector> recorder,
                            SeekTicket ticket = 1) {
  PlayerConfig config = ConfigFor(fixture);
  config.evidence = std::move(recorder);
  config.initial_ticket = ticket;
  return config;
}

std::vector<int64_t> FrameTimes(const PresentationFixture& fixture) {
  std::vector<int64_t> times;
  for (const EncodedSample& sample : fixture.video_samples) {
    const std::optional<MediaTime> time =
        ToMediaTime(sample.pts, Rounding::kNearest);
    if (time.has_value() && time->is_finite()) {
      times.push_back(time->InMicroseconds());
    }
  }
  std::ranges::sort(times);
  return times;
}

bool IsRefusal(const EvidenceRecord& record) {
  return record.kind == EvidenceKind::kVideoDropped &&
         record.detail == static_cast<uint8_t>(VideoDropReason::kRefused);
}

uint64_t Distance(int64_t first, int64_t second) {
  const auto [lower, upper] = std::minmax(first, second);
  return static_cast<uint64_t>(upper) - static_cast<uint64_t>(lower);
}

std::optional<size_t> FrameIndex(const std::vector<int64_t>& expected,
                                 int64_t time) {
  for (size_t index = 0; index < expected.size(); ++index) {
    if (Distance(expected[index], time) <= 1) {
      return index;
    }
  }
  return std::nullopt;
}

std::vector<std::string> FrameProblems(const std::vector<EvidenceRecord>& video,
                                       const std::vector<int64_t>& expected) {
  std::vector<std::string> problems;
  std::vector<size_t> presented(expected.size(), 0);
  std::vector<size_t> dropped(expected.size(), 0);
  std::vector<size_t> refused(expected.size(), 0);
  std::optional<size_t> last_taken;
  std::optional<size_t> last_dropped;
  bool drops_in_order = true;
  for (const EvidenceRecord& record : video) {
    const std::optional<size_t> index =
        FrameIndex(expected, record.media_time_us);
    if (!index.has_value()) {
      problems.push_back(absl::StrCat("a frame at ", record.media_time_us,
                                      " us is not in the fixture"));
      continue;
    }
    if (record.kind == EvidenceKind::kVideoPresented) {
      ++presented[*index];
      if (last_taken.has_value() && *index <= *last_taken) {
        problems.push_back(absl::StrCat(
            "the sink took the frame at ", expected[*index],
            " us after the one at ", expected[*last_taken], " us"));
      }
      last_taken = index;
    } else if (IsRefusal(record)) {
      if (++refused[*index] > presented[*index]) {
        problems.push_back(absl::StrCat("the frame at ", expected[*index],
                                        " us was refused without being taken"));
      }
    } else {
      ++dropped[*index];
      drops_in_order &= !last_dropped.has_value() || *index > *last_dropped;
      last_dropped = index;
    }
  }
  const bool sink_took_nothing = !last_taken.has_value();
  if (sink_took_nothing && !drops_in_order) {
    problems.emplace_back(
        "the output poll dropped the frames out of order while the sink took "
        "none");
  }
  for (size_t index = 0; index < expected.size(); ++index) {
    const size_t ends = presented[index] + dropped[index];
    if (ends != 1) {
      problems.push_back(absl::StrCat("the frame at ", expected[index],
                                      " us ended ", ends,
                                      " times and must end once"));
    }
  }
  return problems;
}

bool ExpectedFrames(const PresentationFixture& fixture,
                    std::vector<int64_t>* expected) {
  *expected = FrameTimes(fixture);
  bool sound = expected->size() == fixture.video_samples.size();
  for (size_t index = 1; index < expected->size(); ++index) {
    sound &= Distance((*expected)[index - 1], (*expected)[index]) > 1;
  }
  EXPECT_TRUE(sound) << "the suite expects the video samples of the fixture to "
                        "decode to one frame each, at distinct times";
  return sound && !expected->empty();
}

std::vector<std::string> ContinuityProblems(
    const std::vector<EvidenceRecord>& audio) {
  std::vector<std::string> problems;
  std::optional<EvidenceRecord> previous;
  for (const EvidenceRecord& record : audio) {
    if (record.kind != EvidenceKind::kAudioRendered) {
      previous.reset();
      continue;
    }
    if (record.count <= 0 || record.value <= 0 || record.duration_us <= 0 ||
        record.media_time_us == kEvidenceUnknown ||
        record.media_time_us >
            std::numeric_limits<int64_t>::max() - record.duration_us) {
      problems.emplace_back("an audio span lacks its time, duration or rate");
      previous.reset();
      continue;
    }
    const auto tolerance =
        static_cast<uint64_t>((kMicrosPerSecond / record.value) + 2);
    if (previous.has_value() && previous->ticket == record.ticket) {
      const int64_t end = previous->media_time_us + previous->duration_us;
      if (Distance(record.media_time_us, end) > tolerance) {
        problems.push_back(
            absl::StrCat("the audio span at ", record.media_time_us,
                         " us does not continue the one that ends at ", end,
                         " us, and no silence or skip lies between them"));
      }
    }
    previous = record;
  }
  return problems;
}

std::vector<EvidenceRecord> OfTrack(std::vector<EvidenceRecord> records,
                                    uint32_t track_id) {
  std::erase_if(records, [track_id](const EvidenceRecord& record) {
    return record.track_id != track_id;
  });
  return records;
}

bool HasClockValue(const EvidenceCollector& recorder, size_t from,
                   int64_t value) {
  const std::vector<EvidenceRecord> records = recorder.Records();
  for (size_t index = from; index < records.size(); ++index) {
    if (records[index].kind == EvidenceKind::kClock &&
        records[index].value == value) {
      return true;
    }
  }
  return false;
}

}

#define LUX_EVIDENCE_FIXTURE(name)         \
  LUX_PORT_REQUIRE(Capability::kEvidence); \
  LUX_PRESENTATION_FIXTURE(name)

TEST_P(EvidenceConformance, ThePortIsAttachedFirstWithTheInitialTicket) {
  LUX_PORT_REQUIRE(Capability::kEvidence);
  const auto recorder = std::make_shared<EvidenceCollector>();
  PlayerConfig config;
  config.evidence = recorder;
  config.initial_ticket = 5;
  std::vector<EvidenceRecord> records;
  ASSERT_TRUE(
      Create(std::move(config), [&] { records = recorder->Records(); }).ok());
  ASSERT_FALSE(records.empty()) << "creating the player wrote no record";
  EXPECT_EQ(records.front().kind, EvidenceKind::kPortAttached);
  EXPECT_EQ(records.front().ticket, 5U);
  EXPECT_EQ(records.front().value, kApiVersion);
  ASSERT_TRUE(SetRate(1).ok());
  Settle();
  EXPECT_EQ(recorder->Of({EvidenceKind::kPortAttached}).size(), 1U);
}

TEST_P(EvidenceConformance, EveryFrameEndsAsPresentedOrDroppedOnceInOrder) {
  LUX_EVIDENCE_FIXTURE(fixture);
  const auto recorder = std::make_shared<EvidenceCollector>();
  ASSERT_TRUE(Create(EvidenceConfig(fixture, recorder)).ok());
  ASSERT_TRUE(SetRate(1).ok());
  size_t video = 0;
  size_t audio = 0;
  ASSERT_TRUE(Feed(VideoId(fixture), fixture.video_samples, &video,
                   fixture.video_samples.size()));
  ASSERT_TRUE(Feed(AudioId(fixture), fixture.audio_samples, &audio,
                   fixture.audio_samples.size()));
  ASSERT_TRUE(PlayToTheEnd(fixture));
  std::vector<int64_t> expected;
  ASSERT_TRUE(ExpectedFrames(fixture, &expected));
  const auto recorded = [&recorder, &fixture, &expected] {
    return static_cast<size_t>(std::ranges::count_if(
               OfTrack(recorder->Of({EvidenceKind::kVideoPresented,
                                     EvidenceKind::kVideoDropped}),
                       VideoId(fixture)),
               [](const EvidenceRecord& record) {
                 return !IsRefusal(record);
               })) >= expected.size();
  };
  ASSERT_TRUE(Elapse(
      fixture, kLimit,
      [&recorded](const std::vector<PlayerEvent>&) { return recorded(); }))
      << "the frames of the fixture did not all leave a record";
  const std::vector<EvidenceRecord> frames =
      OfTrack(recorder->Of(
                  {EvidenceKind::kVideoPresented, EvidenceKind::kVideoDropped}),
              VideoId(fixture));
  for (const std::string& problem : FrameProblems(frames, expected)) {
    ADD_FAILURE() << problem;
  }
  for (const EvidenceRecord& record : frames) {
    EXPECT_EQ(record.ticket, Ticket());
    EXPECT_NE(record.clock_time_us, kEvidenceUnknown);
  }
}

TEST_P(EvidenceConformance, ASinkTakeAndARefusalLeaveTheirRecords) {
  LUX_PORT_REQUIRE(Capability::kVideoOutputDrive);
  LUX_EVIDENCE_FIXTURE(fixture);
  const auto recorder = std::make_shared<EvidenceCollector>();
  ASSERT_TRUE(Create(EvidenceConfig(fixture, recorder)).ok());
  std::vector<int64_t> expected;
  ASSERT_TRUE(ExpectedFrames(fixture, &expected));
  ASSERT_GE(fixture.video_preroll_samples, 2U);
  size_t video = 0;
  size_t audio = 0;
  ASSERT_TRUE(Feed(VideoId(fixture), fixture.video_samples, &video,
                   fixture.video_preroll_samples));
  ASSERT_TRUE(Feed(AudioId(fixture), fixture.audio_samples, &audio,
                   fixture.audio_preroll_samples));
  ASSERT_TRUE(WaitForEvents([this](const std::vector<PlayerEvent>& events) {
    return HasState(WholePlayer(events, Ticket()), PlayerState::kReady);
  }));
  const auto take = [this, &fixture, &expected](size_t index, FrameFate fate) {
    std::optional<MediaTime> taken;
    const MediaTime due = MediaTime::FromMicroseconds(expected[index]);
    EXPECT_TRUE(
        Elapse(fixture, kLimit,
               [this, &taken, due, fate](const std::vector<PlayerEvent>&) {
                 taken = TakeFrame(due, fate);
                 return taken.has_value();
               }))
        << "the sink could not take the frame at " << expected[index] << " us";
    return taken;
  };
  const auto records_of = [&recorder, &fixture, &expected](size_t index) {
    std::vector<EvidenceRecord> records =
        OfTrack(recorder->Of({EvidenceKind::kVideoPresented,
                              EvidenceKind::kVideoDropped}),
                VideoId(fixture));
    std::erase_if(records, [&expected, index](const EvidenceRecord& record) {
      return FrameIndex(expected, record.media_time_us) != index;
    });
    return records;
  };
  const std::optional<MediaTime> first = take(0, FrameFate::kPresent);
  ASSERT_TRUE(first.has_value());
  EXPECT_LE(Distance(first->InMicroseconds(), expected[0]), 1U);
  const std::vector<EvidenceRecord> taken = records_of(0);
  ASSERT_FALSE(taken.empty())
      << "the frame that the sink took at " << expected[0]
      << " us has no video_presented record";
  EXPECT_EQ(taken.size(), 1U) << "the frame that the sink took at "
                              << expected[0] << " us ended more than once";
  EXPECT_EQ(taken[0].kind, EvidenceKind::kVideoPresented);
  EXPECT_EQ(taken[0].ticket, Ticket());
  EXPECT_EQ(taken[0].track_id, VideoId(fixture));
  EXPECT_NE(taken[0].clock_time_us, kEvidenceUnknown);
  const std::optional<MediaTime> second = take(1, FrameFate::kRefuse);
  ASSERT_TRUE(second.has_value());
  EXPECT_LE(Distance(second->InMicroseconds(), expected[1]), 1U);
  const std::vector<EvidenceRecord> refused = records_of(1);
  ASSERT_GE(refused.size(), 2U)
      << "the frame at " << expected[1]
      << " us was taken and refused, and has no video_dropped record with the "
         "reason refused";
  EXPECT_EQ(refused[0].kind, EvidenceKind::kVideoPresented);
  EXPECT_TRUE(IsRefusal(refused[1]));
  EXPECT_EQ(refused[1].ticket, Ticket());
  const auto drive = [this, frame_count = expected.size()] {
    const std::optional<PlaybackSnapshot> snapshot = Snapshot();
    if (!snapshot.has_value() || !snapshot->media_time.is_finite()) {
      return;
    }
    for (size_t index = 0; index <= frame_count; ++index) {
      if (!TakeFrame(snapshot->media_time, FrameFate::kPresent).has_value()) {
        return;
      }
    }
    ADD_FAILURE() << "the sink took more frames than the fixture supplies";
  };
  SetPumpHook(drive);
  ASSERT_TRUE(SetRate(1).ok());
  ASSERT_TRUE(Feed(VideoId(fixture), fixture.video_samples, &video,
                   fixture.video_samples.size()));
  ASSERT_TRUE(Feed(AudioId(fixture), fixture.audio_samples, &audio,
                   fixture.audio_samples.size()));
  ASSERT_TRUE(EndInput(VideoId(fixture)));
  ASSERT_TRUE(EndInput(AudioId(fixture)));
  const auto frame_count = [&recorder, &fixture] {
    return static_cast<size_t>(std::ranges::count_if(
        OfTrack(recorder->Of({EvidenceKind::kVideoPresented,
                              EvidenceKind::kVideoDropped}),
                VideoId(fixture)),
        [](const EvidenceRecord& record) { return !IsRefusal(record); }));
  };
  ASSERT_TRUE(Elapse(
      fixture, kLimit,
      [&drive, &frame_count, &expected](const std::vector<PlayerEvent>&) {
        drive();
        return frame_count() >= expected.size();
      }))
      << "the frames of the fixture did not all leave a record";
  const std::vector<EvidenceRecord> frames =
      OfTrack(recorder->Of(
                  {EvidenceKind::kVideoPresented, EvidenceKind::kVideoDropped}),
              VideoId(fixture));
  for (const std::string& problem : FrameProblems(frames, expected)) {
    ADD_FAILURE() << problem;
  }
  EXPECT_EQ(records_of(0).size(), 1U);
  EXPECT_EQ(records_of(1).size(), 2U);
}

TEST_P(EvidenceConformance, AudioSpansAreContiguousBetweenSilenceAndSkips) {
  LUX_EVIDENCE_FIXTURE(fixture);
  const auto recorder = std::make_shared<EvidenceCollector>();
  ASSERT_TRUE(Create(EvidenceConfig(fixture, recorder)).ok());
  ASSERT_TRUE(SetRate(1).ok());
  size_t video = 0;
  size_t audio = 0;
  ASSERT_TRUE(Feed(VideoId(fixture), fixture.video_samples, &video,
                   fixture.video_samples.size()));
  ASSERT_TRUE(Feed(AudioId(fixture), fixture.audio_samples, &audio,
                   fixture.audio_samples.size()));
  ASSERT_TRUE(PlayToTheEnd(fixture));
  const std::vector<EvidenceRecord> records = OfTrack(
      recorder->Of({EvidenceKind::kAudioRendered, EvidenceKind::kAudioSilence,
                    EvidenceKind::kAudioSkipped}),
      AudioId(fixture));
  const auto spans = static_cast<size_t>(
      std::ranges::count_if(records, [](const EvidenceRecord& record) {
        return record.kind == EvidenceKind::kAudioRendered;
      }));
  EXPECT_GT(spans, 1U) << "the audio device read no media";
  for (const EvidenceRecord& record : records) {
    EXPECT_EQ(record.ticket, Ticket());
  }
  for (const std::string& problem : ContinuityProblems(records)) {
    ADD_FAILURE() << problem;
  }
}

TEST_P(EvidenceConformance, SilenceIsNotRecordedWhileTheClockIsHeld) {
  LUX_EVIDENCE_FIXTURE(fixture);
  const auto recorder = std::make_shared<EvidenceCollector>();
  ASSERT_TRUE(Create(EvidenceConfig(fixture, recorder)).ok());
  size_t video = 0;
  size_t audio = 0;
  ASSERT_TRUE(Feed(VideoId(fixture), fixture.video_samples, &video,
                   fixture.video_preroll_samples));
  ASSERT_TRUE(Feed(AudioId(fixture), fixture.audio_samples, &audio,
                   fixture.audio_preroll_samples));
  ASSERT_TRUE(WaitForEvents([this](const std::vector<PlayerEvent>& events) {
    return HasState(WholePlayer(events, Ticket()), PlayerState::kReady);
  }));
  Pass(fixture, absl::Seconds(1));
  EXPECT_TRUE(recorder->Of({EvidenceKind::kAudioSilence}).empty())
      << "audio was recorded while the clock was held";
  EXPECT_FALSE(HasClockValue(*recorder, 0, kFullRate));
}

TEST_P(EvidenceConformance, TheClockRecordFollowsStartRateChangeAndHold) {
  LUX_EVIDENCE_FIXTURE(fixture);
  const auto recorder = std::make_shared<EvidenceCollector>();
  ASSERT_TRUE(Create(EvidenceConfig(fixture, recorder)).ok());
  size_t video = 0;
  size_t audio = 0;
  ASSERT_TRUE(Feed(VideoId(fixture), fixture.video_samples, &video,
                   fixture.video_samples.size()));
  ASSERT_TRUE(Feed(AudioId(fixture), fixture.audio_samples, &audio,
                   fixture.audio_samples.size()));
  ASSERT_TRUE(WaitForEvents([this](const std::vector<PlayerEvent>& events) {
    return HasState(WholePlayer(events, Ticket()), PlayerState::kReady);
  }));
  EXPECT_FALSE(HasClockValue(*recorder, 0, kStartRate));
  EXPECT_FALSE(HasClockValue(*recorder, 0, kFullRate));
  const auto wait_for = [this, &fixture, &recorder](size_t from,
                                                    int64_t value) {
    return Elapse(fixture, kLimit,
                  [&recorder, from, value](const std::vector<PlayerEvent>&) {
                    return HasClockValue(*recorder, from, value);
                  });
  };
  size_t mark = recorder->Size();
  ASSERT_TRUE(SetRate(0.5).ok());
  ASSERT_TRUE(wait_for(mark, kStartRate))
      << "starting the clock wrote no clock record";
  mark = recorder->Size();
  ASSERT_TRUE(SetRate(1).ok());
  ASSERT_TRUE(wait_for(mark, kFullRate))
      << "changing the rate wrote no clock record";
  mark = recorder->Size();
  EXPECT_TRUE(SetRate(0).ok());
  ASSERT_TRUE(wait_for(mark, 0)) << "holding the clock wrote no clock record";
}

TEST_P(EvidenceConformance, EveryStateEventHasARecordWrittenBeforeIt) {
  LUX_EVIDENCE_FIXTURE(fixture);
  const auto recorder = std::make_shared<EvidenceCollector>();
  const auto witness = std::make_shared<StateWitness>(recorder);
  Receiver().SetObserver(
      [witness](const PlayerEvent& event) { witness->Observe(event); });
  ASSERT_TRUE(Create(EvidenceConfig(fixture, recorder)).ok());
  ASSERT_TRUE(SetRate(1).ok());
  size_t video = 0;
  size_t audio = 0;
  ASSERT_TRUE(Feed(VideoId(fixture), fixture.video_samples, &video,
                   fixture.video_samples.size()));
  ASSERT_TRUE(Feed(AudioId(fixture), fixture.audio_samples, &audio,
                   fixture.audio_samples.size()));
  ASSERT_TRUE(PlayToTheEnd(fixture));
  EXPECT_GE(witness->Events(), 4U);
  EXPECT_EQ(recorder->Of({EvidenceKind::kPlayerState}).size(),
            witness->Events());
  for (const std::string& problem : witness->Problems()) {
    ADD_FAILURE() << problem;
  }
}

TEST_P(EvidenceConformance, AfterASeekNoControlRecordCarriesTheOldTicket) {
  LUX_EVIDENCE_FIXTURE(fixture);
  const auto recorder = std::make_shared<EvidenceCollector>();
  ASSERT_TRUE(Create(EvidenceConfig(fixture, recorder)).ok());
  ASSERT_TRUE(SetRate(1).ok());
  size_t video = 0;
  size_t audio = 0;
  ASSERT_TRUE(Feed(VideoId(fixture), fixture.video_samples, &video,
                   fixture.video_preroll_samples));
  ASSERT_TRUE(Feed(AudioId(fixture), fixture.audio_samples, &audio,
                   fixture.audio_preroll_samples));
  ASSERT_TRUE(
      Elapse(fixture, kLimit, [this](const std::vector<PlayerEvent>& events) {
        return HasState(WholePlayer(events, Ticket()),
                        PlayerState::kPresenting);
      }));
  const SeekTicket old_ticket = Ticket();
  size_t mark = 0;
  absl::Status seek_status;
  Run([&] {
    mark = recorder->Size();
    seek_status = SeekInBlock(old_ticket + 1, MediaTime::Zero());
  });
  ASSERT_TRUE(seek_status.ok());
  const SeekTicket ticket = Ticket();
  ASSERT_GT(ticket, old_ticket);
  video = 0;
  audio = 0;
  ASSERT_TRUE(Feed(VideoId(fixture), fixture.video_samples, &video,
                   fixture.video_preroll_samples));
  ASSERT_TRUE(Feed(AudioId(fixture), fixture.audio_samples, &audio,
                   fixture.audio_preroll_samples));
  const auto framed = [&recorder, &fixture, ticket] {
    return std::ranges::any_of(
        OfTrack(recorder->Of({EvidenceKind::kVideoPresented,
                              EvidenceKind::kVideoDropped}),
                VideoId(fixture)),
        [ticket](const EvidenceRecord& record) {
          return record.ticket == ticket;
        });
  };
  ASSERT_TRUE(Elapse(fixture, kLimit,
                     [ticket, &framed](const std::vector<PlayerEvent>& events) {
                       return HasState(WholePlayer(events, ticket),
                                       PlayerState::kPresenting) &&
                              framed();
                     }))
      << "the new generation wrote no record for any frame";
  ASSERT_TRUE(Feed(VideoId(fixture), fixture.video_samples, &video,
                   fixture.video_samples.size()));
  ASSERT_TRUE(Feed(AudioId(fixture), fixture.audio_samples, &audio,
                   fixture.audio_samples.size()));
  ASSERT_TRUE(PlayToTheEnd(fixture));
  const std::vector<EvidenceRecord> records = recorder->Records();
  bool presenting = false;
  for (size_t index = 0; index < records.size(); ++index) {
    const EvidenceRecord& record = records[index];
    EXPECT_TRUE(record.ticket == old_ticket || record.ticket == ticket)
        << "record " << index << " carries ticket " << record.ticket;
    const bool control = record.kind == EvidenceKind::kPlayerState ||
                         record.kind == EvidenceKind::kClock ||
                         record.kind == EvidenceKind::kAudioSkipped;
    if (index < mark) {
      continue;
    }
    if (control || presenting) {
      EXPECT_EQ(record.ticket, ticket)
          << "record " << index << " after the seek is stale";
    }
    if (record.kind == EvidenceKind::kPlayerState && record.ticket == ticket) {
      presenting |=
          record.detail == static_cast<uint8_t>(PlayerState::kPresenting);
    }
  }
  EXPECT_TRUE(presenting) << "the new generation wrote no presenting record";
}

TEST_P(EvidenceConformance, ARecreatedPlayerContinuesTheTicketSequence) {
  LUX_PORT_REQUIRE(Capability::kEvidence);
  const auto recorder = std::make_shared<EvidenceCollector>();
  PlayerConfig first;
  first.evidence = recorder;
  first.initial_ticket = 1;
  ASSERT_TRUE(Create(std::move(first)).ok());
  ASSERT_TRUE(DoSeek(3, MediaTime::Zero()).ok());
  DestroyPlayer();
  const size_t before = recorder->Size();
  PlayerConfig second;
  second.evidence = recorder;
  second.initial_ticket = kRecreatedTicket;
  ASSERT_TRUE(Create(std::move(second)).ok());
  ASSERT_TRUE(DoSeek(6, MediaTime::Zero()).ok());
  const std::vector<EvidenceRecord> records = recorder->Records();
  const std::vector<EvidenceRecord> attached =
      recorder->Of({EvidenceKind::kPortAttached});
  ASSERT_EQ(attached.size(), 2U);
  EXPECT_EQ(attached[0].ticket, 1U);
  EXPECT_EQ(attached[1].ticket, kRecreatedTicket);
  EXPECT_EQ(attached[1].value, kApiVersion);
  ASSERT_GT(records.size(), before);
  EXPECT_EQ(records[before].kind, EvidenceKind::kPortAttached);
  for (size_t index = before; index < records.size(); ++index) {
    EXPECT_GE(records[index].ticket, kRecreatedTicket) << index;
  }
}

TEST_P(EvidenceConformance, NothingIsRecordedWithoutARecorder) {
  const auto recorder = std::make_shared<EvidenceCollector>();
  PlayerConfig first;
  first.initial_ticket = 1;
  first.evidence = recorder;
  ASSERT_TRUE(Create(std::move(first)).ok());
  ASSERT_TRUE(SetRate(1).ok());
  ASSERT_TRUE(DoSeek(2, MediaTime::Zero()).ok());
  DestroyPlayer();
  if (Has(Capability::kEvidence)) {
    EXPECT_GT(recorder->Size(), 0U);
  } else {
    EXPECT_EQ(recorder->Size(), 0U)
        << "a port that does not record wrote to the recorder it was given";
  }
  const size_t written = recorder->Size();
  PlayerConfig second;
  second.initial_ticket = 3;
  ASSERT_TRUE(Create(std::move(second)).ok());
  ASSERT_TRUE(SetRate(1).ok());
  ASSERT_TRUE(DoSeek(4, MediaTime::Zero()).ok());
  DestroyPlayer();
  EXPECT_EQ(recorder->Size(), written)
      << "a player created without a recorder wrote to an earlier one";
}

}
