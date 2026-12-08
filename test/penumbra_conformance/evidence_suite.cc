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
  std::vector<size_t> ends(expected.size(), 0);
  std::vector<size_t> presented(expected.size(), 0);
  std::vector<size_t> refused(expected.size(), 0);
  std::optional<size_t> previous;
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
    }
    if (IsRefusal(record)) {
      if (++refused[*index] > presented[*index]) {
        problems.push_back(absl::StrCat("the frame at ", expected[*index],
                                        " us was refused without being taken"));
      }
      continue;
    }
    ++ends[*index];
    if (previous.has_value() && *index <= *previous) {
      problems.push_back(absl::StrCat("the frame at ", expected[*index],
                                      " us ended after the one at ",
                                      expected[*previous], " us"));
    }
    previous = index;
  }
  for (size_t index = 0; index < expected.size(); ++index) {
    if (ends[index] != 1) {
      problems.push_back(absl::StrCat("the frame at ", expected[index],
                                      " us ended ", ends[index],
                                      " times and must end once"));
    }
  }
  return problems;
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
  ASSERT_TRUE(Create(std::move(config)).ok());
  const std::vector<EvidenceRecord> records = recorder->Records();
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
  const std::vector<int64_t> expected = FrameTimes(fixture);
  ASSERT_FALSE(expected.empty());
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
  const size_t mark = recorder->Size();
  ASSERT_TRUE(DoSeek(old_ticket + 1, MediaTime::Zero()).ok());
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
  const std::vector<EvidenceRecord> records = recorder->Records();
  bool new_state = false;
  for (size_t index = 0; index < records.size(); ++index) {
    const EvidenceRecord& record = records[index];
    EXPECT_TRUE(record.ticket == old_ticket || record.ticket == ticket)
        << "record " << index << " carries ticket " << record.ticket;
    const bool control = record.kind == EvidenceKind::kPlayerState ||
                         record.kind == EvidenceKind::kClock ||
                         record.kind == EvidenceKind::kAudioSkipped;
    if (index >= mark && control) {
      EXPECT_EQ(record.ticket, ticket)
          << "the control record " << index << " after the seek is stale";
    }
    new_state |= index >= mark && record.kind == EvidenceKind::kPlayerState &&
                 record.ticket == ticket;
  }
  EXPECT_TRUE(new_state) << "the new generation wrote no state record";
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
