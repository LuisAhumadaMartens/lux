#include "umbra/pipeline/sample_store.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "gtest/gtest.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra/interface/stream_info.h"

namespace umbra::pipeline {
namespace {

using penumbra::MediaTime;
using penumbra::TimeDelta;

constexpr std::uint32_t kVideo = 1;
constexpr std::uint32_t kAudio = 2;

penumbra::StreamConfig Stream(std::uint32_t track_id,
                              penumbra::StreamType type) {
  penumbra::StreamConfig stream;
  stream.info.track_id = track_id;
  stream.info.time_base = penumbra::Rational::Of(1, 1000);
  if (type == penumbra::StreamType::kAudio) {
    stream.info.format = penumbra::AudioInfo{};
  }
  return stream;
}

penumbra::EncodedSample Sample(std::uint32_t track_id, std::int64_t start_ms,
                               std::int64_t duration_ms, std::size_t bytes,
                               bool key_frame = false) {
  penumbra::EncodedSample sample;
  sample.track_id = track_id;
  sample.data =
      penumbra::SharedBytes::Adopt(std::vector<std::uint8_t>(bytes, 0));
  sample.pts = {.value = start_ms,
                .time_base = penumbra::Rational::Of(1, 1000)};
  sample.duration = {.value = duration_ms,
                     .time_base = penumbra::Rational::Of(1, 1000)};
  sample.key_frame = key_frame;
  return sample;
}

std::vector<penumbra::EncodedSample> Gop(std::uint32_t track_id,
                                         std::int64_t start_ms) {
  std::vector<penumbra::EncodedSample> samples;
  samples.reserve(4);
  for (std::int64_t index = 0; index < 4; ++index) {
    samples.push_back(
        Sample(track_id, start_ms + (index * 250), 250, 100, index == 0));
  }
  return samples;
}

std::vector<std::int64_t> StartsMs(
    const std::vector<penumbra::EncodedSample>& samples) {
  std::vector<std::int64_t> starts;
  starts.reserve(samples.size());
  for (const penumbra::EncodedSample& sample : samples) {
    starts.push_back(sample.pts.value);
  }
  return starts;
}

std::shared_ptr<const penumbra::StreamInfo> Stated(std::uint32_t track_id) {
  return std::make_shared<const penumbra::StreamInfo>(
      Stream(track_id, track_id == kVideo ? penumbra::StreamType::kVideo
                                          : penumbra::StreamType::kAudio)
          .info);
}

class SampleStoreTest : public ::testing::Test {
 protected:
  SampleStoreTest() {
    store_.SetTracks({Stream(kVideo, penumbra::StreamType::kVideo),
                      Stream(kAudio, penumbra::StreamType::kAudio)});
  }

  void AppendSeconds(std::int64_t seconds) {
    for (std::int64_t second = 0; second < seconds; ++second) {
      ASSERT_TRUE(store_.Append(kVideo, Gop(kVideo, second * 1000)).ok());
      ASSERT_TRUE(
          store_
              .Append(kAudio,
                      {Sample(kAudio, second * 1000, 500, 10, true),
                       Sample(kAudio, (second * 1000) + 500, 500, 10, true)})
              .ok());
    }
  }

  SampleStore store_;
};

TEST_F(SampleStoreTest, StartsEmpty) {
  const std::optional<SampleStore::TrackLevel> level = store_.Level(kVideo);
  ASSERT_TRUE(level.has_value());
  EXPECT_TRUE(level->buffered_start.is_unknown());
  EXPECT_TRUE(level->buffered_end.is_unknown());
  EXPECT_EQ(level->retained_samples, 0U);
  EXPECT_EQ(level->unread_samples, 0U);
  EXPECT_FALSE(level->ended);
  EXPECT_FALSE(store_.HasUnread(kVideo));
  EXPECT_FALSE(store_.AtEnd(kVideo));
  EXPECT_EQ(store_.Ahead(MediaTime::Zero()), TimeDelta::Zero());
  EXPECT_FALSE(store_.BufferedRange().has_value());
  EXPECT_FALSE(store_.Level(99).has_value());
}

TEST_F(SampleStoreTest, AppendExtendsTheRangeAndCountsBytes) {
  AppendSeconds(2);
  const SampleStore::TrackLevel video = *store_.Level(kVideo);
  EXPECT_EQ(video.buffered_start, MediaTime::Zero());
  EXPECT_EQ(video.buffered_end, MediaTime::FromMilliseconds(2000));
  EXPECT_EQ(video.retained_samples, 8U);
  EXPECT_EQ(video.unread_samples, 8U);
  EXPECT_EQ(video.bytes, 800U);
  EXPECT_EQ(store_.Bytes(penumbra::StreamType::kVideo), 800U);
  EXPECT_EQ(store_.Bytes(penumbra::StreamType::kAudio), 40U);
}

TEST_F(SampleStoreTest, RejectsUnknownTracksAndForeignSamples) {
  EXPECT_EQ(store_.Append(99, Gop(99, 0)).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(store_.Append(kVideo, Gop(kAudio, 0)).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(store_.MarkEnded(99).code(), absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(store_.Level(kVideo)->retained_samples, 0U);
  EXPECT_TRUE(store_.Read(99, 4).empty());
}

TEST_F(SampleStoreTest, ReorderedTimestampsKeepTheLatestEnd) {
  ASSERT_TRUE(
      store_
          .Append(kVideo,
                  {Sample(kVideo, 0, 40, 10, true), Sample(kVideo, 120, 40, 10),
                   Sample(kVideo, 40, 40, 10), Sample(kVideo, 80, 40, 10)})
          .ok());
  EXPECT_EQ(store_.Level(kVideo)->buffered_end,
            MediaTime::FromMilliseconds(160));
}

TEST_F(SampleStoreTest, SamplesWithoutATimestampDoNotMoveTheRange) {
  penumbra::EncodedSample untimed = Sample(kVideo, 0, 40, 10);
  untimed.pts = {};
  ASSERT_TRUE(store_.Append(kVideo, {untimed}).ok());
  const SampleStore::TrackLevel level = *store_.Level(kVideo);
  EXPECT_TRUE(level.buffered_end.is_unknown());
  EXPECT_EQ(level.retained_samples, 1U);
  EXPECT_EQ(level.bytes, 10U);
}

TEST_F(SampleStoreTest, ReadFollowsDecodeOrderWithinTheGrant) {
  AppendSeconds(1);
  EXPECT_EQ(StartsMs(store_.Read(kVideo, 3)),
            (std::vector<std::int64_t>{0, 250, 500}));
  EXPECT_EQ(store_.Level(kVideo)->unread_samples, 1U);
  EXPECT_EQ(StartsMs(store_.Read(kVideo, 3)), (std::vector<std::int64_t>{750}));
  EXPECT_TRUE(store_.Read(kVideo, 3).empty());
  EXPECT_FALSE(store_.HasUnread(kVideo));
  EXPECT_TRUE(store_.HasUnread(kAudio));
}

TEST_F(SampleStoreTest, ReadSamplesStayRetainedAndShareTheirBytes) {
  AppendSeconds(1);
  const std::vector<penumbra::EncodedSample> read = store_.Read(kVideo, 4);
  ASSERT_EQ(read.size(), 4U);
  const SampleStore::TrackLevel level = *store_.Level(kVideo);
  EXPECT_EQ(level.retained_samples, 4U);
  EXPECT_EQ(level.bytes, 400U);
  EXPECT_EQ(level.buffered_end, MediaTime::FromMilliseconds(1000));
  EXPECT_EQ(read.front().data.size(), 100U);
}

TEST_F(SampleStoreTest, EndIsReachedAfterTheLastSampleIsRead) {
  AppendSeconds(1);
  ASSERT_TRUE(store_.MarkEnded(kVideo).ok());
  EXPECT_TRUE(store_.Level(kVideo)->ended);
  EXPECT_FALSE(store_.AtEnd(kVideo));
  EXPECT_EQ(store_.Append(kVideo, Gop(kVideo, 1000)).code(),
            absl::StatusCode::kFailedPrecondition);
  static_cast<void>(store_.Read(kVideo, 4));
  EXPECT_TRUE(store_.AtEnd(kVideo));
  EXPECT_FALSE(store_.AtEnd(kAudio));
}

TEST_F(SampleStoreTest, AheadIsTheShortestOpenTrack) {
  ASSERT_TRUE(store_.Append(kVideo, Gop(kVideo, 0)).ok());
  EXPECT_EQ(store_.Ahead(MediaTime::Zero()), TimeDelta::Zero());
  ASSERT_TRUE(store_.Append(kAudio, {Sample(kAudio, 0, 400, 10, true)}).ok());
  EXPECT_EQ(store_.Ahead(MediaTime::Zero()), TimeDelta::FromMilliseconds(400));
  EXPECT_EQ(store_.Ahead(MediaTime::FromMilliseconds(100)),
            TimeDelta::FromMilliseconds(300));
  EXPECT_EQ(store_.Ahead(MediaTime::FromMilliseconds(900)), TimeDelta::Zero());
  EXPECT_EQ(store_.Ahead(MediaTime::Unknown()), TimeDelta::Zero());
}

TEST_F(SampleStoreTest, AheadDoesNotDependOnWhatWasRead) {
  AppendSeconds(4);
  static_cast<void>(store_.Read(kVideo, 2));
  static_cast<void>(store_.Read(kAudio, 1));
  EXPECT_EQ(store_.Ahead(MediaTime::Zero()), TimeDelta::FromSeconds(4));
}

TEST_F(SampleStoreTest, AnEndedTrackCountsAsUnlimited) {
  AppendSeconds(1);
  ASSERT_TRUE(store_.MarkEnded(kAudio).ok());
  ASSERT_TRUE(store_.Append(kVideo, Gop(kVideo, 1000)).ok());
  EXPECT_EQ(store_.Ahead(MediaTime::Zero()), TimeDelta::FromSeconds(2));
  ASSERT_TRUE(store_.MarkEnded(kVideo).ok());
  EXPECT_EQ(store_.Ahead(MediaTime::Zero()), TimeDelta::Infinite());
}

TEST_F(SampleStoreTest, BufferedRangeIsTheIntersection) {
  ASSERT_TRUE(store_.Append(kVideo, Gop(kVideo, 0)).ok());
  EXPECT_FALSE(store_.BufferedRange().has_value());
  ASSERT_TRUE(store_.Append(kAudio, {Sample(kAudio, 100, 500, 10, true)}).ok());
  std::optional<SampleStore::Range> range = store_.BufferedRange();
  ASSERT_TRUE(range.has_value());
  EXPECT_EQ(range->start, MediaTime::FromMilliseconds(100));
  EXPECT_EQ(range->end, MediaTime::FromMilliseconds(600));
  ASSERT_TRUE(store_.MarkEnded(kAudio).ok());
  range = store_.BufferedRange();
  ASSERT_TRUE(range.has_value());
  EXPECT_EQ(range->end, MediaTime::FromMilliseconds(1000));
  ASSERT_TRUE(store_.MarkEnded(kVideo).ok());
  range = store_.BufferedRange();
  ASSERT_TRUE(range.has_value());
  EXPECT_EQ(range->end, MediaTime::FromMilliseconds(1000));
}

TEST_F(SampleStoreTest, EvictionKeepsTheKeyframeAtOrBeforeTheCutoff) {
  AppendSeconds(4);
  static_cast<void>(store_.Read(kVideo, 12));
  static_cast<void>(store_.Read(kAudio, 6));
  const std::uint64_t evicted =
      store_.EvictBefore(MediaTime::FromMilliseconds(2400));
  EXPECT_EQ(evicted, 800U + 40U);
  const SampleStore::TrackLevel video = *store_.Level(kVideo);
  EXPECT_EQ(video.buffered_start, MediaTime::FromMilliseconds(2000));
  EXPECT_EQ(video.buffered_end, MediaTime::FromMilliseconds(4000));
  EXPECT_EQ(video.retained_samples, 8U);
  EXPECT_EQ(video.unread_samples, 4U);
  EXPECT_EQ(video.bytes, 800U);
  EXPECT_EQ(store_.Level(kAudio)->buffered_start,
            MediaTime::FromMilliseconds(2000));
  EXPECT_EQ(StartsMs(store_.Read(kVideo, 1)),
            (std::vector<std::int64_t>{3000}));
}

TEST_F(SampleStoreTest, EvictionNeverRemovesUnreadSamples) {
  AppendSeconds(4);
  static_cast<void>(store_.Read(kVideo, 2));
  EXPECT_EQ(store_.EvictBefore(MediaTime::FromMilliseconds(3900)), 0U);
  EXPECT_EQ(store_.Level(kVideo)->retained_samples, 16U);
  EXPECT_EQ(store_.Level(kAudio)->retained_samples, 8U);
  EXPECT_EQ(store_.EvictBefore(MediaTime::Unknown()), 0U);
}

TEST_F(SampleStoreTest, RewindRestartsEveryTrackAtAKeyframe) {
  AppendSeconds(4);
  static_cast<void>(store_.Read(kVideo, 14));
  static_cast<void>(store_.Read(kAudio, 7));
  ASSERT_TRUE(store_.Rewind(MediaTime::FromMilliseconds(1600)));
  EXPECT_EQ(StartsMs(store_.Read(kVideo, 2)),
            (std::vector<std::int64_t>{1000, 1250}));
  EXPECT_EQ(StartsMs(store_.Read(kAudio, 1)),
            (std::vector<std::int64_t>{1500}));
  EXPECT_EQ(store_.Level(kVideo)->buffered_end,
            MediaTime::FromMilliseconds(4000));
}

TEST_F(SampleStoreTest, RewindCanMoveForwardInsideBufferedData) {
  AppendSeconds(4);
  static_cast<void>(store_.Read(kVideo, 1));
  ASSERT_TRUE(store_.Rewind(MediaTime::FromMilliseconds(3200)));
  EXPECT_EQ(StartsMs(store_.Read(kVideo, 1)),
            (std::vector<std::int64_t>{3000}));
  EXPECT_EQ(StartsMs(store_.Read(kAudio, 1)),
            (std::vector<std::int64_t>{3000}));
}

TEST_F(SampleStoreTest, RewindOutsideRetainedDataChangesNothing) {
  AppendSeconds(4);
  static_cast<void>(store_.Read(kVideo, 12));
  static_cast<void>(store_.Read(kAudio, 6));
  static_cast<void>(store_.EvictBefore(MediaTime::FromMilliseconds(2400)));
  EXPECT_FALSE(store_.Rewind(MediaTime::FromMilliseconds(1500)));
  EXPECT_FALSE(store_.Rewind(MediaTime::FromMilliseconds(4000)));
  EXPECT_FALSE(store_.Rewind(MediaTime::FromMilliseconds(9000)));
  EXPECT_FALSE(store_.Rewind(MediaTime::Unknown()));
  EXPECT_EQ(StartsMs(store_.Read(kVideo, 1)),
            (std::vector<std::int64_t>{3000}));
  EXPECT_EQ(StartsMs(store_.Read(kAudio, 1)),
            (std::vector<std::int64_t>{3000}));
}

TEST_F(SampleStoreTest, RewindFailsAsAWholeWhenOneTrackCannotRestart) {
  ASSERT_TRUE(store_.Append(kVideo, Gop(kVideo, 0)).ok());
  ASSERT_TRUE(store_.Append(kVideo, Gop(kVideo, 1000)).ok());
  ASSERT_TRUE(store_.Append(kAudio, {Sample(kAudio, 0, 600, 10, true)}).ok());
  static_cast<void>(store_.Read(kVideo, 8));
  static_cast<void>(store_.Read(kAudio, 1));
  EXPECT_FALSE(store_.Rewind(MediaTime::FromMilliseconds(1200)));
  EXPECT_FALSE(store_.HasUnread(kVideo));
  EXPECT_FALSE(store_.HasUnread(kAudio));
}

TEST_F(SampleStoreTest,
       VideoAccessPointsAroundAPositionAreTheKeyFramesOnEitherSide) {
  AppendSeconds(4);
  const auto inside =
      store_.VideoAccessPointsAround(MediaTime::FromMilliseconds(1600));
  ASSERT_TRUE(inside.has_value());
  EXPECT_EQ(inside->before, MediaTime::FromMilliseconds(1000));
  EXPECT_EQ(inside->after, MediaTime::FromMilliseconds(2000));
  const auto on_key =
      store_.VideoAccessPointsAround(MediaTime::FromMilliseconds(2000));
  ASSERT_TRUE(on_key.has_value());
  EXPECT_EQ(on_key->before, MediaTime::FromMilliseconds(2000));
  EXPECT_EQ(on_key->after, MediaTime::FromMilliseconds(3000));
}

TEST_F(SampleStoreTest, RetainedAccessPointsRoundUpToTheFirstPresentableTime) {
  auto fractional = Sample(kVideo, 0, 40, 10, true);
  fractional.pts = {.value = 1, .time_base = penumbra::Rational::Of(1, 90000)};
  ASSERT_TRUE(
      store_.Append(kVideo, {Sample(kVideo, 0, 10, 10, true), fractional})
          .ok());
  ASSERT_TRUE(store_.Append(kAudio, {Sample(kAudio, 0, 40, 10, true)}).ok());
  const auto points =
      store_.VideoAccessPointsAround(MediaTime::FromMicroseconds(11));
  ASSERT_TRUE(points.has_value());
  EXPECT_EQ(points->before, MediaTime::Zero());
  EXPECT_EQ(points->after, MediaTime::FromMicroseconds(12));
  ASSERT_TRUE(store_.Rewind(MediaTime::FromMicroseconds(11)));
  EXPECT_EQ(StartsMs(store_.Read(kVideo, 1)), (std::vector<std::int64_t>{0}));
  ASSERT_TRUE(store_.Rewind(MediaTime::FromMicroseconds(12)));
  const auto samples = store_.Read(kVideo, 1);
  ASSERT_EQ(samples.size(), 1U);
  EXPECT_EQ(samples.front().pts.value, fractional.pts.value);
}

TEST_F(SampleStoreTest, RetainedAccessPointsUsePresentationOrder) {
  ASSERT_TRUE(store_
                  .Append(kVideo, {Sample(kVideo, 0, 100, 10, true),
                                   Sample(kVideo, 200, 100, 10, true),
                                   Sample(kVideo, 100, 100, 10, true)})
                  .ok());
  ASSERT_TRUE(store_.Append(kAudio, {Sample(kAudio, 0, 300, 10, true)}).ok());
  const auto points =
      store_.VideoAccessPointsAround(MediaTime::FromMilliseconds(150));
  ASSERT_TRUE(points.has_value());
  EXPECT_EQ(points->before, MediaTime::FromMilliseconds(100));
  EXPECT_EQ(points->after, MediaTime::FromMilliseconds(200));
  ASSERT_TRUE(store_.Rewind(*points->after));
  EXPECT_EQ(StartsMs(store_.Read(kVideo, 1)), (std::vector<std::int64_t>{200}));
}

TEST_F(SampleStoreTest, AGapInRetainedVideoDoesNotResolveAFastSeek) {
  ASSERT_TRUE(store_
                  .Append(kVideo, {Sample(kVideo, 0, 100, 10, true),
                                   Sample(kVideo, 300, 100, 10, true)})
                  .ok());
  ASSERT_TRUE(store_.Append(kAudio, {Sample(kAudio, 0, 400, 10, true)}).ok());
  EXPECT_FALSE(store_.VideoAccessPointsAround(MediaTime::FromMilliseconds(200))
                   .has_value());
}

TEST_F(SampleStoreTest, VideoAccessPointsHaveNoKeyFrameAfterTheLastOne) {
  AppendSeconds(4);
  const auto last =
      store_.VideoAccessPointsAround(MediaTime::FromMilliseconds(3600));
  ASSERT_TRUE(last.has_value());
  EXPECT_EQ(last->before, MediaTime::FromMilliseconds(3000));
  EXPECT_FALSE(last->after.has_value());
}

TEST_F(SampleStoreTest, VideoAccessPointsNeedBufferedDataAtThePosition) {
  AppendSeconds(4);
  EXPECT_FALSE(store_.VideoAccessPointsAround(MediaTime::FromMilliseconds(9000))
                   .has_value());
  EXPECT_FALSE(
      store_.VideoAccessPointsAround(MediaTime::Unknown()).has_value());
  static_cast<void>(store_.Read(kVideo, 12));
  static_cast<void>(store_.Read(kAudio, 6));
  static_cast<void>(store_.EvictBefore(MediaTime::FromMilliseconds(2400)));
  EXPECT_FALSE(store_.VideoAccessPointsAround(MediaTime::FromMilliseconds(1500))
                   .has_value());
}

TEST_F(SampleStoreTest, AStoreWithoutVideoHasNoVideoAccessPoints) {
  SampleStore audio_only;
  audio_only.SetTracks({Stream(kAudio, penumbra::StreamType::kAudio)});
  ASSERT_TRUE(
      audio_only.Append(kAudio, {Sample(kAudio, 0, 500, 10, true)}).ok());
  EXPECT_FALSE(
      audio_only.VideoAccessPointsAround(MediaTime::Zero()).has_value());
}

TEST_F(SampleStoreTest, RewindReachesTheEndOfAnEndedTrack) {
  AppendSeconds(1);
  ASSERT_TRUE(store_.MarkEnded(kVideo).ok());
  ASSERT_TRUE(store_.MarkEnded(kAudio).ok());
  static_cast<void>(store_.Read(kVideo, 4));
  static_cast<void>(store_.Read(kAudio, 2));
  ASSERT_TRUE(store_.Rewind(MediaTime::FromMilliseconds(1000)));
  EXPECT_EQ(StartsMs(store_.Read(kVideo, 1)), (std::vector<std::int64_t>{0}));
  EXPECT_EQ(StartsMs(store_.Read(kAudio, 1)), (std::vector<std::int64_t>{500}));
}

TEST_F(SampleStoreTest, CoversPositionsEveryTrackRetains) {
  AppendSeconds(4);
  EXPECT_TRUE(store_.Covers(MediaTime::Zero()));
  EXPECT_TRUE(store_.Covers(MediaTime::FromMilliseconds(2500)));
  EXPECT_FALSE(store_.Covers(MediaTime::FromMilliseconds(4000)));
  EXPECT_FALSE(store_.Covers(MediaTime::FromMilliseconds(4100)));
  EXPECT_FALSE(store_.Covers(MediaTime::Unknown()));
  static_cast<void>(store_.Read(kVideo, 12));
  static_cast<void>(store_.Read(kAudio, 6));
  static_cast<void>(store_.EvictBefore(MediaTime::FromMilliseconds(2400)));
  EXPECT_FALSE(store_.Covers(MediaTime::FromMilliseconds(1500)));
  EXPECT_TRUE(store_.Covers(MediaTime::FromMilliseconds(2000)));
}

TEST_F(SampleStoreTest, CoversTheEndOnlyOfAnEndedTrack) {
  AppendSeconds(2);
  ASSERT_TRUE(store_.MarkEnded(kVideo).ok());
  EXPECT_FALSE(store_.Covers(MediaTime::FromMilliseconds(2000)));
  ASSERT_TRUE(store_.MarkEnded(kAudio).ok());
  EXPECT_TRUE(store_.Covers(MediaTime::FromMilliseconds(2000)));
  EXPECT_FALSE(store_.Covers(MediaTime::FromMilliseconds(2001)));
}

TEST_F(SampleStoreTest, CoversNothingWhileATrackIsEmpty) {
  ASSERT_TRUE(store_.Append(kVideo, Gop(kVideo, 0)).ok());
  EXPECT_FALSE(store_.Covers(MediaTime::FromMilliseconds(100)));
  store_.SetTracks({});
  EXPECT_FALSE(store_.Covers(MediaTime::FromMilliseconds(100)));
}

TEST_F(SampleStoreTest, ClearStartsANewGeneration) {
  AppendSeconds(2);
  ASSERT_TRUE(store_.MarkEnded(kAudio).ok());
  static_cast<void>(store_.Read(kVideo, 3));
  store_.Clear();
  const SampleStore::TrackLevel audio = *store_.Level(kAudio);
  EXPECT_EQ(audio.retained_samples, 0U);
  EXPECT_EQ(audio.bytes, 0U);
  EXPECT_FALSE(audio.ended);
  EXPECT_TRUE(audio.buffered_end.is_unknown());
  EXPECT_EQ(store_.Ahead(MediaTime::Zero()), TimeDelta::Zero());
  std::vector<penumbra::EncodedSample> stated = {
      Sample(kAudio, 0, 500, 10, true)};
  stated.front().config_change = Stated(kAudio);
  EXPECT_TRUE(store_.Append(kAudio, std::move(stated)).ok());
  EXPECT_TRUE(store_.HasUnread(kAudio));
}

TEST_F(SampleStoreTest, TheOpeningDescriptionLabelsSamplesThatStateNothing) {
  EXPECT_TRUE(store_.Append(kAudio, {Sample(kAudio, 0, 500, 10, true)}).ok());
  EXPECT_EQ(store_.Read(kAudio, 1).size(), 1U);
}

TEST_F(SampleStoreTest, ClearForgetsTheConfigurationLastStated) {
  std::vector<penumbra::EncodedSample> first = {
      Sample(kAudio, 0, 500, 10, true)};
  first.front().config_change = Stated(kAudio);
  ASSERT_TRUE(store_.Append(kAudio, std::move(first)).ok());
  store_.Clear();
  const absl::Status status =
      store_.Append(kAudio, {Sample(kAudio, 0, 500, 10, true)});
  EXPECT_EQ(status.code(), absl::StatusCode::kInvalidArgument);
  const SampleStore::TrackLevel audio = *store_.Level(kAudio);
  EXPECT_EQ(audio.retained_samples, 0U);
  EXPECT_EQ(audio.bytes, 0U);
  EXPECT_FALSE(store_.HasUnread(kAudio));
}

TEST_F(SampleStoreTest, ABatchWhoseFirstSampleStatesNothingIsRejectedWhole) {
  store_.Clear();
  std::vector<penumbra::EncodedSample> batch = {
      Sample(kAudio, 0, 500, 10, true), Sample(kAudio, 500, 500, 10, true)};
  batch.back().config_change = Stated(kAudio);
  EXPECT_EQ(store_.Append(kAudio, std::move(batch)).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(store_.Level(kAudio)->retained_samples, 0U);
}

TEST_F(SampleStoreTest, StatementsInOneGenerationCarryToLaterSamples) {
  store_.Clear();
  std::vector<penumbra::EncodedSample> first = {
      Sample(kAudio, 0, 500, 10, true)};
  first.front().config_change = Stated(kAudio);
  ASSERT_TRUE(store_.Append(kAudio, std::move(first)).ok());
  EXPECT_TRUE(store_.Append(kAudio, {Sample(kAudio, 500, 500, 10, true)}).ok());
  const std::vector<penumbra::EncodedSample> read = store_.Read(kAudio, 2);
  ASSERT_EQ(read.size(), 2U);
  EXPECT_EQ(read[1].config_change, nullptr);
}

TEST_F(SampleStoreTest, ARewindKeepsTheConfigurationInEffect) {
  AppendSeconds(2);
  ASSERT_TRUE(store_.Rewind(MediaTime::Zero()));
  EXPECT_TRUE(
      store_.Append(kAudio, {Sample(kAudio, 2000, 500, 10, true)}).ok());
}

TEST(SampleStoreTracksTest, SetTracksReplacesTheTrackSetAndIgnoresDuplicates) {
  SampleStore store;
  EXPECT_EQ(store.Ahead(MediaTime::Zero()), TimeDelta::Zero());
  EXPECT_FALSE(store.Rewind(MediaTime::Zero()));
  store.SetTracks({Stream(kVideo, penumbra::StreamType::kVideo),
                   Stream(kVideo, penumbra::StreamType::kVideo)});
  ASSERT_TRUE(store.Append(kVideo, Gop(kVideo, 0)).ok());
  EXPECT_EQ(store.Bytes(penumbra::StreamType::kVideo), 400U);
  store.SetTracks({Stream(kAudio, penumbra::StreamType::kAudio)});
  EXPECT_FALSE(store.Level(kVideo).has_value());
  EXPECT_EQ(store.Bytes(penumbra::StreamType::kVideo), 0U);
}

std::shared_ptr<const penumbra::StreamInfo> VideoOfHeight(
    std::uint32_t track_id, std::int32_t height) {
  auto info = std::make_shared<penumbra::StreamInfo>();
  info->track_id = track_id;
  info->time_base = penumbra::Rational::Of(1, 1000);
  penumbra::VideoInfo video;
  video.coded_width = video.display_width = height * 16 / 9;
  video.coded_height = video.display_height = height;
  info->format = video;
  return info;
}

TEST(SampleStoreHeightTest, FindsVideoOfAtLeastAHeightFromAPosition) {
  SampleStore store;
  store.SetTracks({Stream(kVideo, penumbra::StreamType::kVideo),
                   Stream(kAudio, penumbra::StreamType::kAudio)});
  std::vector<penumbra::EncodedSample> low = Gop(kVideo, 0);
  low.front().config_change = VideoOfHeight(kVideo, 360);
  ASSERT_TRUE(store.Append(kVideo, std::move(low)).ok());
  std::vector<penumbra::EncodedSample> high = Gop(kVideo, 1000);
  high.front().config_change = VideoOfHeight(kVideo, 1080);
  ASSERT_TRUE(store.Append(kVideo, std::move(high)).ok());
  EXPECT_TRUE(
      store.HasVideoHeightAtLeast(kVideo, 720, MediaTime::FromMilliseconds(0)));
  EXPECT_TRUE(store.HasVideoHeightAtLeast(kVideo, 1080,
                                          MediaTime::FromMilliseconds(1750)));
  EXPECT_FALSE(store.HasVideoHeightAtLeast(kVideo, 1081,
                                           MediaTime::FromMilliseconds(0)));
  EXPECT_FALSE(store.HasVideoHeightAtLeast(kVideo, 720,
                                           MediaTime::FromMilliseconds(2000)));
  EXPECT_TRUE(store.HasVideoHeightAtLeast(kVideo, 360,
                                          MediaTime::FromMilliseconds(500)));
}

TEST(SampleStoreHeightTest, OnlyLooksAtVideoOfAKnownTrackAtAKnownPosition) {
  SampleStore store;
  store.SetTracks({Stream(kVideo, penumbra::StreamType::kVideo),
                   Stream(kAudio, penumbra::StreamType::kAudio)});
  std::vector<penumbra::EncodedSample> video = Gop(kVideo, 0);
  video.front().config_change = VideoOfHeight(kVideo, 1080);
  ASSERT_TRUE(store.Append(kVideo, std::move(video)).ok());
  ASSERT_TRUE(store.Append(kAudio, {Sample(kAudio, 0, 500, 10, true)}).ok());
  EXPECT_FALSE(
      store.HasVideoHeightAtLeast(kAudio, 1, MediaTime::FromMilliseconds(0)));
  EXPECT_FALSE(
      store.HasVideoHeightAtLeast(99, 1, MediaTime::FromMilliseconds(0)));
  EXPECT_FALSE(store.HasVideoHeightAtLeast(kVideo, 1, MediaTime::Unknown()));
}

}
}
