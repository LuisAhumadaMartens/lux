#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/time/time.h"
#include "gtest/gtest.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra_conformance/conformance.h"
#include "penumbra_conformance/port_harness.h"
#include "presentation_support.h"

namespace penumbra::conformance {
namespace {

struct Cut {
  size_t index = 0;
  MediaTime from;
};

std::optional<Cut> ChooseCut(const PresentationFixture& fixture, MediaTime now,
                             TimeDelta guard) {
  std::vector<size_t> points = fixture.video_access_points;
  if (points.empty()) {
    points.push_back(0);
  }
  const MediaTime earliest = (now.is_finite() ? now : MediaTime::Zero()) +
                             guard + TimeDelta::FromMilliseconds(1);
  for (const size_t index : points) {
    if (index + 1 >= fixture.video_samples.size()) {
      continue;
    }
    const std::optional<MediaTime> start =
        ToMediaTime(fixture.video_samples[index].pts, Rounding::kNearest);
    if (start.has_value() && start->is_finite() && *start >= earliest) {
      return Cut{.index = index, .from = *start};
    }
  }
  return std::nullopt;
}

std::vector<EncodedSample> Replacement(const PresentationFixture& fixture,
                                       size_t index) {
  std::vector<EncodedSample> samples(
      fixture.video_samples.begin() + static_cast<std::ptrdiff_t>(index),
      fixture.video_samples.end());
  samples.front().key_frame = true;
  samples.front().config_change =
      std::make_shared<const StreamInfo>(fixture.video.info);
  return samples;
}

size_t StateChangesSince(const std::vector<PlayerEvent>& events, size_t from) {
  return static_cast<size_t>(
      std::count_if(events.begin() + static_cast<std::ptrdiff_t>(from),
                    events.end(), [](const PlayerEvent& event) {
                      return std::holds_alternative<StateChanged>(event.detail);
                    }));
}

size_t TrackEndCount(const std::vector<PlayerEvent>& events,
                     uint32_t track_id) {
  return static_cast<size_t>(std::count_if(
      events.begin(), events.end(), [track_id](const auto& event) {
        const auto* state = std::get_if<StateChanged>(&event.detail);
        return state != nullptr && state->state == PlayerState::kEndOfStream &&
               state->track_id == track_id;
      }));
}

}

#define LUX_TRUNCATION_FIXTURE(name, guard)                         \
  LUX_PRESENTATION_FIXTURE(name);                                   \
  const std::optional<TimeDelta> guard##_value = TruncationGuard(); \
  if (!guard##_value.has_value()) {                                 \
    GTEST_SKIP() << "port declares no truncation guard";            \
  }                                                                 \
  const TimeDelta guard = *guard##_value

TEST_P(TruncationConformance, APortWithoutAGuardAnswersUnimplemented) {
  if (TruncationGuard().has_value()) {
    GTEST_SKIP() << "port declares a truncation guard";
  }
  ASSERT_TRUE(Create().ok());
  Settle();
  const size_t seen = Receiver().Events().size();
  EXPECT_EQ(Truncate(Ticket(), kVideoTrack, MediaTime::FromSeconds(10)).code(),
            absl::StatusCode::kUnimplemented);
  Settle();
  EXPECT_EQ(StateChangesSince(Receiver().Events(), seen), 0U);
  EXPECT_TRUE(Snapshot().has_value());
}

TEST_P(TruncationConformance, APortWithoutAGuardKeepsPlayingAfterTheAnswer) {
  LUX_PRESENTATION_FIXTURE(fixture);
  if (TruncationGuard().has_value()) {
    GTEST_SKIP() << "port declares a truncation guard";
  }
  ASSERT_TRUE(CreatePaused(fixture));
  ASSERT_TRUE(SetRate(1).ok());
  size_t video = 0;
  size_t audio = 0;
  ASSERT_TRUE(Feed(VideoId(fixture), fixture.video_samples, &video,
                   fixture.video_samples.size()));
  ASSERT_TRUE(Feed(AudioId(fixture), fixture.audio_samples, &audio,
                   fixture.audio_samples.size()));
  ASSERT_TRUE(
      Elapse(fixture, kLimit, [this](const std::vector<PlayerEvent>& events) {
        return HasState(WholePlayer(events, Ticket()),
                        PlayerState::kPresenting);
      }));
  const size_t seen = Receiver().Events().size();
  EXPECT_EQ(Truncate(Ticket(), VideoId(fixture), fixture.video_end).code(),
            absl::StatusCode::kUnimplemented);
  Settle();
  EXPECT_EQ(StateChangesSince(Receiver().Events(), seen), 0U);
  ASSERT_TRUE(PlayToTheEnd(fixture));
  EXPECT_FALSE(HasState(WholePlayer(Receiver().Events(), Ticket()),
                        PlayerState::kStarved));
}

TEST_P(TruncationConformance, TruncationReplacesATracksMediaFromAnAccessPoint) {
  LUX_TRUNCATION_FIXTURE(fixture, guard);
  ASSERT_TRUE(CreatePaused(fixture));
  size_t video = 0;
  size_t audio = 0;
  ASSERT_TRUE(Feed(VideoId(fixture), fixture.video_samples, &video,
                   fixture.video_samples.size()));
  ASSERT_TRUE(Feed(AudioId(fixture), fixture.audio_samples, &audio,
                   fixture.audio_samples.size()));
  const std::optional<PlaybackSnapshot> snapshot = Snapshot();
  ASSERT_TRUE(snapshot.has_value());
  const std::optional<Cut> cut =
      ChooseCut(fixture, snapshot->media_time, guard);
  ASSERT_TRUE(cut.has_value())
      << "the fixture has no video access point beyond the guard";
  const bool held = TakeGrant(VideoId(fixture), 1).has_value();
  ASSERT_TRUE(Truncate(Ticket(), VideoId(fixture), cut->from).ok());
  Settle();
  const std::vector<EncodedSample> replacement =
      Replacement(fixture, cut->index);
  if (held && Has(Capability::kDataRequestHook)) {
    EXPECT_EQ(WriteSamples(VideoId(fixture), {replacement.data(), 1}).code(),
              absl::StatusCode::kFailedPrecondition)
        << "the grant outstanding at the truncation was kept";
  }
  size_t next = 0;
  ASSERT_TRUE(Feed(VideoId(fixture), replacement, &next, replacement.size()))
      << "no NeedsData followed the truncation";
  ASSERT_TRUE(PlayToTheEnd(fixture));
  EXPECT_EQ(TrackEndCount(Receiver().Events(), VideoId(fixture)), 1U);
  EXPECT_EQ(TrackEndCount(Receiver().Events(), AudioId(fixture)), 1U);
}

TEST_P(TruncationConformance,
       TruncationInsideTheGuardIsRejectedAndChangesNothing) {
  LUX_TRUNCATION_FIXTURE(fixture, guard);
  ASSERT_TRUE(CreatePaused(fixture));
  size_t video = 0;
  size_t audio = 0;
  ASSERT_TRUE(Feed(VideoId(fixture), fixture.video_samples, &video,
                   fixture.video_samples.size() - 1));
  ASSERT_TRUE(Feed(AudioId(fixture), fixture.audio_samples, &audio,
                   fixture.audio_samples.size()));
  const std::optional<PlaybackSnapshot> snapshot = Snapshot();
  ASSERT_TRUE(snapshot.has_value());
  ASSERT_TRUE(TakeGrant(VideoId(fixture), 1).has_value());
  const MediaTime inside =
      (snapshot->media_time.is_finite() ? snapshot->media_time
                                        : MediaTime::Zero()) +
      guard + TimeDelta::FromMicroseconds(-1);
  const size_t seen = Receiver().Events().size();
  EXPECT_EQ(Truncate(Ticket(), VideoId(fixture), inside).code(),
            absl::StatusCode::kOutOfRange);
  Settle();
  EXPECT_EQ(StateChangesSince(Receiver().Events(), seen), 0U);
  const EncodedSample last = fixture.video_samples.back();
  EXPECT_TRUE(WriteSamples(VideoId(fixture), {&last, 1}).ok())
      << "the rejected call withdrew the grant";
  ASSERT_TRUE(PlayToTheEnd(fixture));
}

TEST_P(TruncationConformance, TruncationReportsNoStateAndLeavesTheOtherTrack) {
  LUX_TRUNCATION_FIXTURE(fixture, guard);
  ASSERT_TRUE(CreatePaused(fixture));
  ASSERT_TRUE(SetRate(1).ok());
  size_t video = 0;
  size_t audio = 0;
  ASSERT_TRUE(Feed(VideoId(fixture), fixture.video_samples, &video,
                   fixture.video_samples.size()));
  ASSERT_TRUE(Feed(AudioId(fixture), fixture.audio_samples, &audio,
                   fixture.audio_samples.size()));
  ASSERT_TRUE(
      Elapse(fixture, kLimit, [this](const std::vector<PlayerEvent>& events) {
        return HasState(WholePlayer(events, Ticket()),
                        PlayerState::kPresenting);
      }));
  Pass(fixture, absl::Milliseconds(100));
  ASSERT_TRUE(SetRate(0).ok());
  Settle();
  const std::optional<PlaybackSnapshot> before = Snapshot();
  ASSERT_TRUE(before.has_value());
  const std::optional<Cut> cut = ChooseCut(fixture, before->media_time, guard);
  ASSERT_TRUE(cut.has_value())
      << "the fixture has no video access point beyond the guard";
  const size_t seen = Receiver().Events().size();
  ASSERT_TRUE(Truncate(Ticket(), VideoId(fixture), cut->from).ok());
  Settle();
  EXPECT_EQ(StateChangesSince(Receiver().Events(), seen), 0U)
      << "the truncation reported a state";
  const std::optional<PlaybackSnapshot> after = Snapshot();
  ASSERT_TRUE(after.has_value());
  EXPECT_EQ(after->media_time, before->media_time);
  const size_t resumed = Receiver().Events().size();
  ASSERT_TRUE(SetRate(1).ok());
  Pass(fixture, absl::Milliseconds(200));
  const std::optional<PlaybackSnapshot> later = Snapshot();
  ASSERT_TRUE(later.has_value());
  EXPECT_GT(later->media_time, before->media_time)
      << "the other track stopped presenting";
  const auto events = Receiver().Events();
  const std::vector<PlayerEvent> tail(
      events.begin() + static_cast<std::ptrdiff_t>(resumed), events.end());
  EXPECT_FALSE(HasState(WholePlayer(tail, Ticket()), PlayerState::kStarved));
  EXPECT_EQ(TrackEndCount(events, AudioId(fixture)), 0U);
}

TEST_P(TruncationConformance, TruncationReopensATrackWhoseEndWasNotReported) {
  LUX_TRUNCATION_FIXTURE(fixture, guard);
  ASSERT_TRUE(CreatePaused(fixture));
  size_t video = 0;
  size_t audio = 0;
  ASSERT_TRUE(Feed(VideoId(fixture), fixture.video_samples, &video,
                   fixture.video_samples.size()));
  ASSERT_TRUE(Feed(AudioId(fixture), fixture.audio_samples, &audio,
                   fixture.audio_samples.size()));
  ASSERT_TRUE(EndInput(VideoId(fixture)));
  Settle();
  ASSERT_EQ(TrackEndCount(Receiver().Events(), VideoId(fixture)), 0U)
      << "the end was reported while the clock was held";
  const std::optional<PlaybackSnapshot> snapshot = Snapshot();
  ASSERT_TRUE(snapshot.has_value());
  const std::optional<Cut> cut =
      ChooseCut(fixture, snapshot->media_time, guard);
  ASSERT_TRUE(cut.has_value())
      << "the fixture has no video access point beyond the guard";
  ASSERT_TRUE(Truncate(Ticket(), VideoId(fixture), cut->from).ok());
  Settle();
  ASSERT_TRUE(SetRate(1).ok());
  Pass(fixture, absl::Seconds(1));
  EXPECT_EQ(TrackEndCount(Receiver().Events(), VideoId(fixture)), 0U)
      << "the track ended without a second end of stream";
  const std::vector<EncodedSample> replacement =
      Replacement(fixture, cut->index);
  size_t next = 0;
  ASSERT_TRUE(Feed(VideoId(fixture), replacement, &next, replacement.size()));
  ASSERT_TRUE(EndInput(VideoId(fixture)));
  ASSERT_TRUE(EndInput(AudioId(fixture)));
  const uint32_t video_track = VideoId(fixture);
  ASSERT_TRUE(Elapse(fixture, kLimit,
                     [video_track](const std::vector<PlayerEvent>& events) {
                       return TrackEndCount(events, video_track) != 0;
                     }));
  EXPECT_EQ(TrackEndCount(Receiver().Events(), video_track), 1U);
}

TEST_P(TruncationConformance, ATruncationWithAStaleTicketDiscardsNothing) {
  LUX_TRUNCATION_FIXTURE(fixture, guard);
  ASSERT_TRUE(CreatePaused(fixture));
  size_t video = 0;
  ASSERT_TRUE(Feed(VideoId(fixture), fixture.video_samples, &video,
                   fixture.video_preroll_samples));
  const SeekTicket stale = Ticket();
  ASSERT_TRUE(DoSeek(stale + 1, MediaTime::Zero()).ok());
  ASSERT_GT(Ticket(), stale);
  ASSERT_TRUE(TakeGrant(VideoId(fixture), 1).has_value());
  const size_t seen = Receiver().Events().size();
  const MediaTime far = MediaTime::Zero() + guard + TimeDelta::FromSeconds(10);
  EXPECT_TRUE(Truncate(stale, VideoId(fixture), far).ok());
  Settle();
  EXPECT_EQ(StateChangesSince(Receiver().Events(), seen), 0U);
  const EncodedSample first = fixture.video_samples.front();
  EXPECT_TRUE(WriteSamples(VideoId(fixture), {&first, 1}).ok())
      << "the stale truncation withdrew the grant of the current generation";
}

TEST_P(TruncationConformance, ABadTruncationIsRejectedAndChangesNothing) {
  LUX_TRUNCATION_FIXTURE(fixture, guard);
  ASSERT_TRUE(CreatePaused(fixture));
  size_t video = 0;
  ASSERT_TRUE(Feed(VideoId(fixture), fixture.video_samples, &video,
                   fixture.video_preroll_samples));
  const std::optional<PlaybackSnapshot> snapshot = Snapshot();
  ASSERT_TRUE(snapshot.has_value());
  ASSERT_TRUE(TakeGrant(VideoId(fixture), 1).has_value());
  const MediaTime valid =
      (snapshot->media_time.is_finite() ? snapshot->media_time
                                        : MediaTime::Zero()) +
      guard + TimeDelta::FromSeconds(10);
  const uint32_t unknown = std::max(VideoId(fixture), AudioId(fixture)) + 100;
  EXPECT_EQ(Truncate(Ticket() + 1, VideoId(fixture), valid).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(Truncate(Ticket(), unknown, valid).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(Truncate(Ticket(), VideoId(fixture), MediaTime::Unknown()).code(),
            absl::StatusCode::kInvalidArgument);
  Settle();
  const EncodedSample next = fixture.video_samples[video];
  EXPECT_TRUE(WriteSamples(VideoId(fixture), {&next, 1}).ok())
      << "a rejected call withdrew the grant";
}

TEST_P(TruncationConformance, ATrackWhoseEndWasReportedCannotBeTruncated) {
  LUX_TRUNCATION_FIXTURE(fixture, guard);
  ASSERT_TRUE(CreatePaused(fixture));
  size_t video = 0;
  size_t audio = 0;
  ASSERT_TRUE(Feed(VideoId(fixture), fixture.video_samples, &video,
                   fixture.video_samples.size()));
  ASSERT_TRUE(Feed(AudioId(fixture), fixture.audio_samples, &audio,
                   fixture.audio_samples.size()));
  ASSERT_TRUE(PlayToTheEnd(fixture));
  ASSERT_EQ(TrackEndCount(Receiver().Events(), VideoId(fixture)), 1U);
  const std::optional<PlaybackSnapshot> snapshot = Snapshot();
  ASSERT_TRUE(snapshot.has_value());
  const MediaTime from =
      snapshot->media_time + guard + TimeDelta::FromSeconds(1);
  EXPECT_EQ(Truncate(Ticket(), VideoId(fixture), from).code(),
            absl::StatusCode::kFailedPrecondition);
}

}
