#include "umbra/observability/evidence_format.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

#include "absl/strings/str_cat.h"
#include "gtest/gtest.h"
#include "penumbra/interface/evidence.h"
#include "penumbra/interface/evidence_records.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "umbra/player/events.h"

namespace umbra::observability {
namespace {

using penumbra::EvidenceKind;
using penumbra::EvidenceRecord;
using penumbra::MediaTime;
using penumbra::TimeDelta;

EvidenceRecord At(EvidenceRecord record, int64_t monotonic_ns) {
  record.monotonic_ns = monotonic_ns;
  return record;
}

TEST(EvidenceFormatTest, TheHeaderNamesTheSchemaAndTheProducer) {
  EXPECT_EQ(FormatEvidenceHeader({.producer = "lux-cli", .metadata = {}}),
            R"({"schema":1,"kind":"header","producer":"lux-cli"})");
}

TEST(EvidenceFormatTest, HeaderMetadataIsSortedAndCannotReplaceFixedFields) {
  const EvidenceHeader header{.producer = "test",
                              .metadata = {{"source", "clip.mp4"},
                                           {"kind", "video_presented"},
                                           {"schema", "9"},
                                           {"producer", "other"},
                                           {"build", "debug"}}};
  EXPECT_EQ(
      FormatEvidenceHeader(header),
      R"({"schema":1,"kind":"header","producer":"test","build":"debug","source":"clip.mp4"})");
}

TEST(EvidenceFormatTest, TextIsEscapedSoALineStaysOneLine) {
  const EvidenceHeader header{
      .producer = "a\"b\\c",
      .metadata = {{"note", std::string("line\nbreak\ttab\x01", 15)}}};
  EXPECT_EQ(
      FormatEvidenceHeader(header),
      R"({"schema":1,"kind":"header","producer":"a\"b\\c","note":"line\u000abreak\u0009tab\u0001"})");
}

TEST(EvidenceFormatTest, EveryKindHasAName) {
  EXPECT_EQ(EvidenceKindName(EvidenceKind::kPortAttached), "port_attached");
  EXPECT_EQ(EvidenceKindName(EvidenceKind::kPlayerState), "player_state");
  EXPECT_EQ(EvidenceKindName(EvidenceKind::kClock), "clock");
  EXPECT_EQ(EvidenceKindName(EvidenceKind::kVideoPresented), "video_presented");
  EXPECT_EQ(EvidenceKindName(EvidenceKind::kVideoDropped), "video_dropped");
  EXPECT_EQ(EvidenceKindName(EvidenceKind::kVideoDisplayed), "video_displayed");
  EXPECT_EQ(EvidenceKindName(EvidenceKind::kAudioRendered), "audio_rendered");
  EXPECT_EQ(EvidenceKindName(EvidenceKind::kAudioSilence), "audio_silence");
  EXPECT_EQ(EvidenceKindName(EvidenceKind::kAudioSkipped), "audio_skipped");
  EXPECT_EQ(EvidenceKindName(EvidenceKind::kAudioLatency), "audio_latency");
  EXPECT_EQ(EvidenceKindName(EvidenceKind::kMediaEvent), "media_event");
  EXPECT_EQ(EvidenceKindName(EvidenceKind::kSeek), "seek");
  EXPECT_EQ(EvidenceKindName(EvidenceKind::kRendition), "rendition");
  EXPECT_EQ(EvidenceKindName(EvidenceKind::kLost), "lost");
  EXPECT_EQ(EvidenceKindName(static_cast<EvidenceKind>(200)), "unknown");
}

TEST(EvidenceFormatTest, PortAttachedCarriesTheContractVersion) {
  EXPECT_EQ(FormatEvidenceRecord(At(penumbra::PortAttachedEvidence(1), 10)),
            R"({"t":10,"kind":"port_attached","ticket":1,"port_api":40})");
}

TEST(EvidenceFormatTest, PlayerStateNamesTheStateAndAnOptionalTrack) {
  EXPECT_EQ(
      FormatEvidenceRecord(
          At(penumbra::PlayerStateEvidence(2, penumbra::PlayerState::kReady,
                                           std::nullopt, MediaTime::Zero()),
             20)),
      R"({"t":20,"kind":"player_state","ticket":2,"state":"ready","clock_us":0})");
  EXPECT_EQ(
      FormatEvidenceRecord(At(
          penumbra::PlayerStateEvidence(2, penumbra::PlayerState::kEndOfStream,
                                        0U, MediaTime::Unknown()),
          21)),
      R"({"t":21,"kind":"player_state","ticket":2,"state":"end_of_stream","track":0})");
  EXPECT_EQ(FormatEvidenceRecord(At(penumbra::PlayerStateEvidence(
                                        2, penumbra::PlayerState::kStarved,
                                        std::nullopt, MediaTime::Unknown()),
                                    22)),
            R"({"t":22,"kind":"player_state","ticket":2,"state":"starved"})");
  EXPECT_EQ(
      FormatEvidenceRecord(At(
          penumbra::PlayerStateEvidence(2, penumbra::PlayerState::kPresenting,
                                        std::nullopt, MediaTime::Unknown()),
          23)),
      R"({"t":23,"kind":"player_state","ticket":2,"state":"presenting"})");
}

TEST(EvidenceFormatTest, ClockCarriesPositionAndRate) {
  EXPECT_EQ(
      FormatEvidenceRecord(
          At(penumbra::ClockEvidence(3, MediaTime::FromMilliseconds(250), 1.5),
             30)),
      R"({"t":30,"kind":"clock","ticket":3,"clock_us":250000,"rate_millionths":1500000})");
}

TEST(EvidenceFormatTest, VideoPresentedDecodesItsStamp) {
  const EvidenceRecord record = penumbra::VideoPresentedEvidence(
      3, 1, MediaTime::FromSeconds(1), TimeDelta::FromMicroseconds(33'333),
      MediaTime::FromMicroseconds(1'000'400),
      penumbra::PackFrameStamp({.stream = 2, .frame = 30}));
  EXPECT_EQ(
      FormatEvidenceRecord(At(record, 40)),
      R"({"t":40,"kind":"video_presented","ticket":3,"track":1,"pts_us":1000000,"clock_us":1000400,"duration_us":33333,"stream":2,"frame":30})");
}

TEST(EvidenceFormatTest, AFrameWithoutAStampOmitsIt) {
  const EvidenceRecord record = penumbra::VideoPresentedEvidence(
      3, 1, MediaTime::FromSeconds(1), TimeDelta::Unknown(),
      MediaTime::Unknown(), std::nullopt);
  EXPECT_EQ(
      FormatEvidenceRecord(At(record, 41)),
      R"({"t":41,"kind":"video_presented","ticket":3,"track":1,"pts_us":1000000})");
  EvidenceRecord invalid = record;
  invalid.value = 12;
  EXPECT_EQ(
      FormatEvidenceRecord(At(invalid, 42)),
      R"({"t":42,"kind":"video_presented","ticket":3,"track":1,"pts_us":1000000})");
}

TEST(EvidenceFormatTest, VideoDroppedGivesTheReason) {
  const EvidenceRecord record = penumbra::VideoDroppedEvidence(
      3, 1, penumbra::VideoDropReason::kLate, MediaTime::FromSeconds(2),
      TimeDelta::FromMilliseconds(40), MediaTime::FromMilliseconds(2100),
      penumbra::PackFrameStamp({.stream = 0, .frame = 50}));
  EXPECT_EQ(
      FormatEvidenceRecord(At(record, 50)),
      R"({"t":50,"kind":"video_dropped","ticket":3,"track":1,"pts_us":2000000,"clock_us":2100000,"duration_us":40000,"stream":0,"frame":50,"reason":"late"})");
  EvidenceRecord skipped = record;
  skipped.detail =
      static_cast<uint8_t>(penumbra::VideoDropReason::kSkippedToKeyframe);
  EXPECT_NE(
      FormatEvidenceRecord(skipped).find(R"("reason":"skipped_to_keyframe")"),
      std::string::npos);
  skipped.detail = static_cast<uint8_t>(penumbra::VideoDropReason::kRefused);
  EXPECT_NE(FormatEvidenceRecord(skipped).find(R"("reason":"refused")"),
            std::string::npos);
  skipped.detail = 77;
  EXPECT_NE(FormatEvidenceRecord(skipped).find(R"("reason":"unknown")"),
            std::string::npos);
}

TEST(EvidenceFormatTest, VideoDisplayedUsesTheDisplayInstant) {
  EXPECT_EQ(
      FormatEvidenceRecord(penumbra::VideoDisplayedEvidence(
          3, 1, MediaTime::FromSeconds(1), 987'654'321)),
      R"({"t":987654321,"kind":"video_displayed","ticket":3,"track":1,"pts_us":1000000})");
}

TEST(EvidenceFormatTest, AudioRecordsCarryFramesAndRate) {
  EXPECT_EQ(
      FormatEvidenceRecord(At(penumbra::AudioRenderedEvidence(
                                  4, 2, MediaTime::FromMilliseconds(500),
                                  TimeDelta::FromMilliseconds(10), 480, 48'000),
                              60)),
      R"({"t":60,"kind":"audio_rendered","ticket":4,"track":2,"pts_us":500000,"duration_us":10000,"frames":480,"sample_rate":48000})");
  EXPECT_EQ(
      FormatEvidenceRecord(At(penumbra::AudioSilenceEvidence(
                                  4, 2, penumbra::AudioSilenceReason::kUnderrun,
                                  MediaTime::Unknown(), 256, 48'000),
                              61)),
      R"({"t":61,"kind":"audio_silence","ticket":4,"track":2,"frames":256,"sample_rate":48000,"reason":"underrun"})");
  EXPECT_EQ(
      FormatEvidenceRecord(At(penumbra::AudioSilenceEvidence(
                                  4, 2, penumbra::AudioSilenceReason::kGap,
                                  MediaTime::FromMilliseconds(510), 96, 44'100),
                              62)),
      R"({"t":62,"kind":"audio_silence","ticket":4,"track":2,"pts_us":510000,"frames":96,"sample_rate":44100,"reason":"gap"})");
  EXPECT_EQ(
      FormatEvidenceRecord(
          At(penumbra::AudioSkippedEvidence(
                 4, 2, MediaTime::FromMilliseconds(520), 48, 48'000),
             63)),
      R"({"t":63,"kind":"audio_skipped","ticket":4,"track":2,"pts_us":520000,"frames":48,"sample_rate":48000})");
  EXPECT_EQ(
      FormatEvidenceRecord(At(
          penumbra::AudioLatencyEvidence(4, 2, TimeDelta::FromMilliseconds(21)),
          64)),
      R"({"t":64,"kind":"audio_latency","ticket":4,"track":2,"latency_us":21000})");
}

template <typename Event>
void ExpectEventName() {
  EXPECT_EQ(FormatEvidenceRecord(At(MediaEventEvidence(Event::kType, 0), 1)),
            absl::StrCat(R"({"t":1,"kind":"media_event","event":")",
                         Event::kName, R"(","current_time_us":0})"));
}

template <typename... Events>
void ExpectEventNames() {
  (ExpectEventName<Events>(), ...);
}

TEST(EvidenceFormatTest, MediaEventsUseTheElementEventNames) {
  EXPECT_EQ(
      FormatEvidenceRecord(
          At(MediaEventEvidence(player::EventType::kWaiting, 1'500'000), 70)),
      R"({"t":70,"kind":"media_event","event":"waiting","current_time_us":1500000})");
  ExpectEventNames<
      player::LoadStartEvent, player::ProgressEvent, player::SuspendEvent,
      player::AbortEvent, player::ErrorEvent, player::EmptiedEvent,
      player::StalledEvent, player::LoadedMetadataEvent,
      player::LoadedDataEvent, player::CanPlayEvent,
      player::CanPlayThroughEvent, player::PlayingEvent, player::WaitingEvent,
      player::SeekingEvent, player::SeekedEvent, player::EndedEvent,
      player::DurationChangeEvent, player::TimeUpdateEvent, player::PlayEvent,
      player::PauseEvent, player::RateChangeEvent, player::ResizeEvent,
      player::VolumeChangeEvent, player::WarningEvent>();
  EXPECT_NE(FormatEvidenceRecord(
                MediaEventEvidence(static_cast<player::EventType>(200), 0))
                .find(R"("event":"unknown")"),
            std::string::npos);
}

TEST(EvidenceFormatTest, TrackListEventsNameTheirList) {
  const auto name = [](player::EventType type) {
    const std::string line = FormatEvidenceRecord(MediaEventEvidence(type, 0));
    const size_t start = line.find(R"("event":")") + 9;
    return line.substr(start, line.find('"', start) - start);
  };
  EXPECT_EQ(name(player::EventType::kAudioTrackAdd), "audiotrackadd");
  EXPECT_EQ(name(player::EventType::kAudioTrackRemove), "audiotrackremove");
  EXPECT_EQ(name(player::EventType::kAudioTracksChange), "audiotrackschange");
  EXPECT_EQ(name(player::EventType::kVideoTrackAdd), "videotrackadd");
  EXPECT_EQ(name(player::EventType::kVideoTrackRemove), "videotrackremove");
  EXPECT_EQ(name(player::EventType::kVideoTracksChange), "videotrackschange");
  EXPECT_EQ(name(player::EventType::kTextTrackAdd), "texttrackadd");
  EXPECT_EQ(name(player::EventType::kTextTrackRemove), "texttrackremove");
  EXPECT_EQ(name(player::EventType::kTextTracksChange), "texttrackschange");
  EXPECT_EQ(name(player::EventType::kLiveEdgeChange), "liveedgechange");
}

TEST(EvidenceFormatTest, SeekCarriesTheNewTicketTheModeAndTheTarget) {
  EXPECT_EQ(
      FormatEvidenceRecord(
          At(SeekEvidence(9, penumbra::EvidenceSeekMode::kAccurate, 3'200'000,
                          3'200'000),
             80)),
      R"({"t":80,"kind":"seek","ticket":9,"mode":"accurate","target_us":3200000,"resolved_us":3200000})");
  EXPECT_EQ(
      FormatEvidenceRecord(
          At(SeekEvidence(10, penumbra::EvidenceSeekMode::kFast, 2'900'000,
                          2'000'000),
             81)),
      R"({"t":81,"kind":"seek","ticket":10,"mode":"fast","target_us":2900000,"resolved_us":2000000})");
  EXPECT_EQ(
      FormatEvidenceRecord(
          At(SeekEvidence(11, penumbra::EvidenceSeekMode::kFast, 0,
                          penumbra::kEvidenceUnknown),
             82)),
      R"({"t":82,"kind":"seek","ticket":11,"mode":"fast","target_us":0})");
}

TEST(EvidenceFormatTest, RenditionCarriesTheIndexAndTheBitrate) {
  EXPECT_EQ(
      FormatEvidenceRecord(
          At(RenditionEvidence(7, 1, 4'000'000, 2, 2'500'000), 90)),
      R"({"t":90,"kind":"rendition","ticket":7,"track":1,"pts_us":4000000,"index":2,"bitrate":2500000})");
}

TEST(EvidenceFormatTest, LostCarriesTheCount) {
  EvidenceRecord record;
  record.kind = EvidenceKind::kLost;
  record.count = 12;
  record.monotonic_ns = 100;
  EXPECT_EQ(FormatEvidenceRecord(record),
            R"({"t":100,"kind":"lost","count":12})");
}

TEST(EvidenceFormatTest, ARecordWithoutATimeOmitsIt) {
  EvidenceRecord record;
  record.kind = EvidenceKind::kLost;
  record.count = 1;
  EXPECT_EQ(FormatEvidenceRecord(record), R"({"kind":"lost","count":1})");
}

}
}
