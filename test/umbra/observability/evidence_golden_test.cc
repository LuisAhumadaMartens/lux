#include <cstddef>
#include <cstdint>
#include <fstream>
#include <ios>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "absl/strings/str_cat.h"
#include "gtest/gtest.h"
#include "penumbra/interface/evidence.h"
#include "penumbra/interface/evidence_records.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "umbra/observability/evidence_format.h"
#include "umbra/player/events.h"

namespace umbra::observability {
namespace {

using penumbra::EvidenceKind;
using penumbra::EvidenceRecord;
using penumbra::MediaTime;
using penumbra::PlayerState;
using penumbra::TimeDelta;
using player::EventType;

constexpr uint32_t kVideoTrack = 1;
constexpr uint32_t kAudioTrack = 2;
constexpr uint32_t kStream = 2;
constexpr int32_t kSampleRate = 48'000;
constexpr int64_t kFrameUs = 33'333;

EvidenceRecord At(EvidenceRecord record, int64_t monotonic_ns) {
  record.monotonic_ns = monotonic_ns;
  return record;
}

std::optional<uint32_t> Stamp(uint32_t frame) {
  return penumbra::PackFrameStamp({.stream = kStream, .frame = frame});
}

EvidenceRecord Presented(penumbra::SeekTicket ticket, uint32_t frame,
                         int64_t clock_us) {
  return penumbra::VideoPresentedEvidence(
      ticket, kVideoTrack, MediaTime::FromMicroseconds(frame * kFrameUs),
      TimeDelta::FromMicroseconds(kFrameUs),
      MediaTime::FromMicroseconds(clock_us), Stamp(frame));
}

std::vector<EvidenceRecord> Session() {
  const MediaTime start = MediaTime::FromMicroseconds(0);
  const MediaTime target = MediaTime::FromSeconds(5);
  return {
      At(penumbra::PortAttachedEvidence(1), 1'000),
      At(MediaEventEvidence(EventType::kLoadStart, 0), 2'000),
      At(penumbra::AudioLatencyEvidence(1, kAudioTrack,
                                        TimeDelta::FromMilliseconds(20)),
         3'000),
      At(penumbra::PlayerStateEvidence(1, PlayerState::kReady, std::nullopt,
                                       start),
         4'000),
      At(MediaEventEvidence(EventType::kCanPlay, 0), 5'000),
      At(MediaEventEvidence(EventType::kPlay, 0), 6'000),
      At(penumbra::ClockEvidence(1, start, 1.0), 7'000),
      At(penumbra::PlayerStateEvidence(1, PlayerState::kPresenting,
                                       std::nullopt, start),
         8'000),
      At(MediaEventEvidence(EventType::kPlaying, 0), 9'000),
      At(Presented(1, 0, 120), 10'000),
      At(penumbra::AudioRenderedEvidence(1, kAudioTrack, start,
                                         TimeDelta::FromMilliseconds(10), 480,
                                         kSampleRate),
         11'000),
      penumbra::VideoDisplayedEvidence(1, kVideoTrack, start, 16'000'000),
      At(Presented(1, 1, 33'400), 33'350'000),
      At(penumbra::VideoDroppedEvidence(
             1, kVideoTrack, penumbra::VideoDropReason::kLate,
             MediaTime::FromMicroseconds(2 * kFrameUs),
             TimeDelta::FromMicroseconds(kFrameUs),
             MediaTime::FromMicroseconds(140'000), Stamp(2)),
         140'000'000),
      At(penumbra::AudioSilenceEvidence(
             1, kAudioTrack, penumbra::AudioSilenceReason::kUnderrun,
             MediaTime::FromMilliseconds(150), 480, kSampleRate),
         150'000'000),
      At(penumbra::ClockEvidence(1, MediaTime::FromMilliseconds(150), 0.0),
         150'100'000),
      At(penumbra::PlayerStateEvidence(1, PlayerState::kStarved, kAudioTrack,
                                       MediaTime::FromMilliseconds(150)),
         150'200'000),
      At(MediaEventEvidence(EventType::kWaiting, 150'000), 150'300'000),
      At(SeekEvidence(2, penumbra::EvidenceSeekMode::kAccurate,
                      target.InMicroseconds(), target.InMicroseconds()),
         200'000'000),
      At(MediaEventEvidence(EventType::kSeeking, target.InMicroseconds()),
         200'100'000),
      At(RenditionEvidence(2, kVideoTrack, target.InMicroseconds(), 1, 800'000),
         210'000'000),
      At(penumbra::VideoDroppedEvidence(
             2, kVideoTrack, penumbra::VideoDropReason::kSkippedToKeyframe,
             MediaTime::FromMicroseconds(149 * kFrameUs),
             TimeDelta::FromMicroseconds(kFrameUs), target, Stamp(149)),
         220'000'000),
      At(penumbra::AudioSkippedEvidence(2, kAudioTrack, target, 96,
                                        kSampleRate),
         221'000'000),
      At(penumbra::PlayerStateEvidence(2, PlayerState::kReady, std::nullopt,
                                       target),
         230'000'000),
      At(MediaEventEvidence(EventType::kSeeked, target.InMicroseconds()),
         230'100'000),
      At(penumbra::VideoPresentedEvidence(2, kVideoTrack, target,
                                          TimeDelta::FromMicroseconds(kFrameUs),
                                          target, std::nullopt),
         231'000'000),
      At(penumbra::VideoDroppedEvidence(
             2, kVideoTrack, penumbra::VideoDropReason::kRefused, target,
             TimeDelta::FromMicroseconds(kFrameUs), target, std::nullopt),
         231'500'000),
      At(penumbra::PlayerStateEvidence(2, PlayerState::kEndOfStream,
                                       std::nullopt,
                                       MediaTime::FromMilliseconds(5033)),
         264'000'000),
      At(MediaEventEvidence(EventType::kEnded, 5'033'333), 264'100'000),
      {.kind = EvidenceKind::kLost,
       .detail = 0,
       .track_id = 0,
       .ticket = 0,
       .monotonic_ns = 265'000'000,
       .media_time_us = penumbra::kEvidenceUnknown,
       .clock_time_us = penumbra::kEvidenceUnknown,
       .duration_us = penumbra::kEvidenceUnknown,
       .count = 3,
       .value = penumbra::kEvidenceUnknown},
  };
}

std::string Written() {
  std::string text = absl::StrCat(
      FormatEvidenceHeader({.producer = "umbra", .metadata = {}}), "\n");
  for (const EvidenceRecord& record : Session()) {
    absl::StrAppend(&text, FormatEvidenceRecord(record), "\n");
  }
  return text;
}

std::string ReadFile(const std::string& path) {
  const std::ifstream input(path, std::ios::binary);
  std::stringstream buffer;
  buffer << input.rdbuf();
  return buffer.str();
}

TEST(EvidenceGoldenTest, TheSessionHoldsEveryKind) {
  std::set<EvidenceKind> kinds;
  for (const EvidenceRecord& record : Session()) {
    kinds.insert(record.kind);
  }
  EXPECT_EQ(kinds.size(), static_cast<size_t>(EvidenceKind::kLost) + 1);
}

TEST(EvidenceGoldenTest, TheWriterProducesTheGoldenLogByteForByte) {
  const std::string path = LUX_EVIDENCE_GOLDEN_LOG;
  const std::string actual = Written();
  const std::string expected = ReadFile(path);
  if (expected.empty()) {
    std::ofstream(path, std::ios::binary) << actual;
  }
  ASSERT_FALSE(expected.empty())
      << "recorded the missing golden " << path << "; review and commit it";
  EXPECT_EQ(actual, expected) << "golden " << path;
}

}
}
