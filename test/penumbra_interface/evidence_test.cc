#include "penumbra/interface/evidence.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>

#include "gtest/gtest.h"
#include "penumbra/interface/evidence_records.h"
#include "penumbra/interface/interface.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"

namespace penumbra {
namespace {

class CollectingRecorder final : public EvidenceRecorder {
 public:
  void Record(const EvidenceRecord& record) noexcept override {
    if (size_ < records_.size()) {
      const std::span<EvidenceRecord> records(records_);
      records[size_] = record;
      ++size_;
    }
  }

  [[nodiscard]] int64_t NowNs() const noexcept override { return 0; }

  [[nodiscard]] std::span<const EvidenceRecord> Records() const {
    return std::span<const EvidenceRecord>(records_).first(size_);
  }

 private:
  std::array<EvidenceRecord, 8> records_;
  size_t size_ = 0;
};

TEST(FrameStampWordTest, PacksStreamAndFrameUnderTheMarker) {
  EXPECT_EQ(PackFrameStamp({.stream = 0, .frame = 0}), 0x80000000U);
  EXPECT_EQ(PackFrameStamp({.stream = 5, .frame = 300}), 0x8500012CU);
  EXPECT_EQ(PackFrameStamp({.stream = 63, .frame = 0xFFFFFF}), 0xBFFFFFFFU);
}

TEST(FrameStampWordTest, RoundTripsEveryStreamAndTheFrameLimits) {
  for (uint32_t stream = 0; stream <= kFrameStampMaxStream; ++stream) {
    for (const uint32_t frame : {0U, 1U, 29U, 65'536U, kFrameStampMaxFrame}) {
      const FrameStamp stamp{.stream = stream, .frame = frame};
      const std::optional<uint32_t> word = PackFrameStamp(stamp);
      ASSERT_TRUE(word.has_value());
      EXPECT_EQ(UnpackFrameStamp(*word), stamp);
    }
  }
}

TEST(FrameStampWordTest, RefusesValuesThatDoNotFit) {
  EXPECT_FALSE(PackFrameStamp({.stream = 64, .frame = 0}).has_value());
  EXPECT_FALSE(PackFrameStamp({.stream = 0, .frame = 0x1000000}).has_value());
}

TEST(FrameStampWordTest, RefusesWordsWithoutTheMarker) {
  EXPECT_FALSE(UnpackFrameStamp(kEvidenceUnknown).has_value());
  EXPECT_FALSE(UnpackFrameStamp(-1).has_value());
  EXPECT_FALSE(UnpackFrameStamp(0).has_value());
  EXPECT_FALSE(UnpackFrameStamp(0x7FFFFFFF).has_value());
  EXPECT_FALSE(UnpackFrameStamp(0xC0000000).has_value());
  EXPECT_FALSE(UnpackFrameStamp(0x100000000).has_value());
  EXPECT_TRUE(UnpackFrameStamp(0x80000000).has_value());
}

TEST(EvidenceRecordTest, DefaultsCarryNoMeasurement) {
  const EvidenceRecord record;
  EXPECT_EQ(record.monotonic_ns, kEvidenceUnknown);
  EXPECT_EQ(record.media_time_us, kEvidenceUnknown);
  EXPECT_EQ(record.clock_time_us, kEvidenceUnknown);
  EXPECT_EQ(record.duration_us, kEvidenceUnknown);
  EXPECT_EQ(record.value, kEvidenceUnknown);
  EXPECT_EQ(record.count, 0);
  EXPECT_EQ(kEvidenceUnknown, std::numeric_limits<int64_t>::min());
}

TEST(EvidenceRecordTest, APlayerConfigurationHasNoRecorderByDefault) {
  PlayerConfig config;
  EXPECT_EQ(config.evidence, nullptr);
  const auto recorder = std::make_shared<CollectingRecorder>();
  config.evidence = recorder;
  config.evidence->Record(PortAttachedEvidence(7));
  ASSERT_EQ(recorder->Records().size(), 1U);
  EXPECT_EQ(recorder->Records().front().kind, EvidenceKind::kPortAttached);
  EXPECT_EQ(recorder->Records().front().ticket, 7U);
  EXPECT_EQ(recorder->Records().front().value, kApiVersion);
}

TEST(EvidenceRecordTest, UnknownAndInfiniteTimesAreNotMeasurements) {
  EXPECT_EQ(EvidenceMicros(MediaTime::Unknown()), kEvidenceUnknown);
  EXPECT_EQ(EvidenceMicros(MediaTime::Infinite()), kEvidenceUnknown);
  EXPECT_EQ(EvidenceMicros(TimeDelta::Unknown()), kEvidenceUnknown);
  EXPECT_EQ(EvidenceMicros(MediaTime::FromMilliseconds(40)), 40'000);
  EXPECT_EQ(EvidenceMicros(TimeDelta::FromMicroseconds(-5)), -5);
  EXPECT_EQ(EvidenceStamp(std::nullopt), kEvidenceUnknown);
  EXPECT_EQ(EvidenceStamp(0x80000001U), 0x80000001);
}

TEST(EvidenceRecordTest, PlayerStateNamesATrackOnlyWhenGiven) {
  const EvidenceRecord whole = PlayerStateEvidence(
      3, PlayerState::kStarved, std::nullopt, MediaTime::FromSeconds(2));
  EXPECT_EQ(whole.kind, EvidenceKind::kPlayerState);
  EXPECT_EQ(whole.detail, static_cast<uint8_t>(PlayerState::kStarved));
  EXPECT_EQ(whole.count, 0);
  EXPECT_EQ(whole.ticket, 3U);
  EXPECT_EQ(whole.clock_time_us, 2'000'000);
  const EvidenceRecord track = PlayerStateEvidence(3, PlayerState::kEndOfStream,
                                                   0U, MediaTime::Unknown());
  EXPECT_EQ(track.count, 1);
  EXPECT_EQ(track.track_id, 0U);
  EXPECT_EQ(track.clock_time_us, kEvidenceUnknown);
}

TEST(EvidenceRecordTest, ClockCarriesTheRateInMillionths) {
  EXPECT_EQ(ClockEvidence(1, MediaTime::Zero(), 0.0).value, 0);
  EXPECT_EQ(ClockEvidence(1, MediaTime::Zero(), 1.0).value, 1'000'000);
  EXPECT_EQ(ClockEvidence(1, MediaTime::Zero(), 0.0625).value, 62'500);
  const EvidenceRecord record =
      ClockEvidence(4, MediaTime::FromMilliseconds(1500), 2.0);
  EXPECT_EQ(record.kind, EvidenceKind::kClock);
  EXPECT_EQ(record.clock_time_us, 1'500'000);
  EXPECT_EQ(record.value, 2'000'000);
}

TEST(EvidenceRecordTest, VideoRecordsCarryTheFrameAndItsStamp) {
  const std::optional<uint32_t> stamp =
      PackFrameStamp({.stream = 2, .frame = 30});
  const EvidenceRecord shown = VideoPresentedEvidence(
      5, 1, MediaTime::FromSeconds(1), TimeDelta::FromMicroseconds(33'333),
      MediaTime::FromMicroseconds(1'000'400), stamp);
  EXPECT_EQ(shown.kind, EvidenceKind::kVideoPresented);
  EXPECT_EQ(shown.track_id, 1U);
  EXPECT_EQ(shown.ticket, 5U);
  EXPECT_EQ(shown.media_time_us, 1'000'000);
  EXPECT_EQ(shown.duration_us, 33'333);
  EXPECT_EQ(shown.clock_time_us, 1'000'400);
  EXPECT_EQ(UnpackFrameStamp(shown.value),
            (FrameStamp{.stream = 2, .frame = 30}));
  EXPECT_EQ(shown.monotonic_ns, kEvidenceUnknown);

  const EvidenceRecord dropped = VideoDroppedEvidence(
      5, 1, VideoDropReason::kSkippedToKeyframe, MediaTime::FromSeconds(1),
      TimeDelta::Unknown(), MediaTime::FromSeconds(2), std::nullopt);
  EXPECT_EQ(dropped.kind, EvidenceKind::kVideoDropped);
  EXPECT_EQ(dropped.detail,
            static_cast<uint8_t>(VideoDropReason::kSkippedToKeyframe));
  EXPECT_EQ(dropped.duration_us, kEvidenceUnknown);
  EXPECT_EQ(dropped.value, kEvidenceUnknown);

  const EvidenceRecord displayed =
      VideoDisplayedEvidence(5, 1, MediaTime::FromSeconds(1), 123'456'789);
  EXPECT_EQ(displayed.kind, EvidenceKind::kVideoDisplayed);
  EXPECT_EQ(displayed.monotonic_ns, 123'456'789);
  EXPECT_EQ(displayed.media_time_us, 1'000'000);
}

TEST(EvidenceRecordTest, AudioRecordsCarryFramesAndTheOutputRate) {
  const EvidenceRecord rendered =
      AudioRenderedEvidence(2, 2, MediaTime::FromMilliseconds(500),
                            TimeDelta::FromMilliseconds(10), 480, 48'000);
  EXPECT_EQ(rendered.kind, EvidenceKind::kAudioRendered);
  EXPECT_EQ(rendered.track_id, 2U);
  EXPECT_EQ(rendered.media_time_us, 500'000);
  EXPECT_EQ(rendered.duration_us, 10'000);
  EXPECT_EQ(rendered.clock_time_us, kEvidenceUnknown);
  EXPECT_EQ(rendered.count, 480);
  EXPECT_EQ(rendered.value, 48'000);

  const EvidenceRecord silence =
      AudioSilenceEvidence(2, 2, AudioSilenceReason::kGap,
                           MediaTime::FromMilliseconds(510), 96, 48'000);
  EXPECT_EQ(silence.kind, EvidenceKind::kAudioSilence);
  EXPECT_EQ(silence.detail, static_cast<uint8_t>(AudioSilenceReason::kGap));
  EXPECT_EQ(silence.count, 96);
  EXPECT_EQ(silence.clock_time_us, kEvidenceUnknown);

  const EvidenceRecord skipped =
      AudioSkippedEvidence(2, 2, MediaTime::FromMilliseconds(520), 48, 48'000);
  EXPECT_EQ(skipped.kind, EvidenceKind::kAudioSkipped);
  EXPECT_EQ(skipped.count, 48);
  EXPECT_EQ(skipped.media_time_us, 520'000);

  const EvidenceRecord latency =
      AudioLatencyEvidence(2, 2, TimeDelta::FromMilliseconds(21));
  EXPECT_EQ(latency.kind, EvidenceKind::kAudioLatency);
  EXPECT_EQ(latency.duration_us, 21'000);
}

}
}
