#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "gtest/gtest.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra/interface/stream_info.h"
#include "umbra/pipeline/sample_rendition.h"
#include "umbra/pipeline/sample_store.h"

namespace umbra::pipeline {
namespace {

using penumbra::MediaTime;

constexpr std::uint32_t kVideo = 1;
constexpr std::uint32_t kAudio = 2;
constexpr std::int32_t kLowWidth = 640;
constexpr std::int32_t kHighWidth = 1920;

penumbra::StreamInfo VideoConfiguration(std::int32_t width) {
  penumbra::StreamInfo info;
  info.track_id = kVideo;
  info.time_base = penumbra::Rational::Of(1, 1000);
  penumbra::VideoInfo video;
  video.coded_width = width;
  info.format = video;
  return info;
}

penumbra::StreamInfo AudioConfiguration(std::int32_t sample_rate) {
  penumbra::StreamInfo info;
  info.track_id = kAudio;
  info.time_base = penumbra::Rational::Of(1, 1000);
  penumbra::AudioInfo audio;
  audio.sample_rate = sample_rate;
  info.format = audio;
  return info;
}

std::shared_ptr<const penumbra::StreamInfo> Announce(
    const penumbra::StreamInfo& info) {
  return std::make_shared<const penumbra::StreamInfo>(info);
}

penumbra::EncodedSample Sample(std::uint32_t track_id, std::int64_t start_ms,
                               std::int64_t duration_ms, bool key_frame,
                               std::size_t bytes = 10) {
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

std::vector<penumbra::EncodedSample> Gop(std::int64_t start_ms) {
  std::vector<penumbra::EncodedSample> samples;
  samples.reserve(4);
  for (std::int64_t index = 0; index < 4; ++index) {
    samples.push_back(
        Sample(kVideo, start_ms + (index * 250), 250, index == 0));
  }
  return samples;
}

std::vector<penumbra::EncodedSample> Replacement(std::int64_t start_ms,
                                                 std::int32_t width) {
  std::vector<penumbra::EncodedSample> samples = Gop(start_ms);
  samples.front().config_change = Announce(VideoConfiguration(width));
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

std::vector<std::int32_t> AnnouncedWidths(
    const std::vector<penumbra::EncodedSample>& samples) {
  std::vector<std::int32_t> widths;
  widths.reserve(samples.size());
  for (const penumbra::EncodedSample& sample : samples) {
    widths.push_back(
        sample.config_change == nullptr
            ? 0
            : std::get<penumbra::VideoInfo>(sample.config_change->format)
                  .coded_width);
  }
  return widths;
}

class SampleStoreSpliceTest : public ::testing::Test {
 protected:
  SampleStoreSpliceTest() { store_.SetTracks(Opened()); }

  static std::vector<penumbra::StreamConfig> Opened() {
    penumbra::StreamConfig video;
    video.info = VideoConfiguration(kLowWidth);
    penumbra::StreamConfig audio;
    audio.info = AudioConfiguration(48000);
    return {video, audio};
  }

  void AppendVideoSeconds(std::int64_t seconds) {
    for (std::int64_t second = 0; second < seconds; ++second) {
      ASSERT_TRUE(store_.Append(kVideo, Gop(second * 1000)).ok());
    }
  }

  void AppendAudioSeconds(std::int64_t seconds) {
    for (std::int64_t second = 0; second < seconds; ++second) {
      ASSERT_TRUE(store_
                      .Append(kAudio, {Sample(kAudio, second * 1000, 500, true),
                                       Sample(kAudio, (second * 1000) + 500,
                                              500, true)})
                      .ok());
    }
  }

  SampleStore::Splice Replace(std::uint32_t track_id,
                              std::vector<penumbra::EncodedSample> samples,
                              std::optional<MediaTime> recall_from = {}) {
    const absl::StatusOr<SampleStore::Splice> splice =
        store_.AppendReplacement(track_id, std::move(samples), recall_from);
    EXPECT_TRUE(splice.ok()) << splice.status();
    return splice.ok() ? *splice : SampleStore::Splice{};
  }

  SampleStore store_;
};

TEST_F(SampleStoreSpliceTest, AReplacementJoinsAtItsFirstAccessPoint) {
  AppendVideoSeconds(4);
  ASSERT_EQ(store_.Read(kVideo, 4).size(), 4U);
  ASSERT_TRUE(store_.BeginReplacement(kVideo).ok());
  EXPECT_TRUE(store_.Replacing(kVideo));
  const SampleStore::Splice splice =
      Replace(kVideo, Replacement(2000, kHighWidth));
  EXPECT_TRUE(splice.joined);
  EXPECT_FALSE(splice.recalled);
  EXPECT_EQ(splice.at, MediaTime::FromMilliseconds(2000));
  EXPECT_EQ(splice.dropped, 0U);
  EXPECT_FALSE(store_.Replacing(kVideo));
  const std::vector<penumbra::EncodedSample> read = store_.Read(kVideo, 16);
  EXPECT_EQ(StartsMs(read),
            (std::vector<std::int64_t>{1000, 1250, 1500, 1750, 2000, 2250, 2500,
                                       2750}));
  EXPECT_EQ(AnnouncedWidths(read),
            (std::vector<std::int32_t>{0, 0, 0, 0, kHighWidth, 0, 0, 0}));
}

TEST_F(SampleStoreSpliceTest, TheOldRunIsUntouchedUntilTheReplacementJoins) {
  AppendVideoSeconds(4);
  ASSERT_TRUE(store_.BeginReplacement(kVideo).ok());
  const SampleStore::TrackLevel level = *store_.Level(kVideo);
  EXPECT_TRUE(level.replacing);
  EXPECT_EQ(level.retained_samples, 16U);
  EXPECT_EQ(level.buffered_end, MediaTime::FromMilliseconds(4000));
  EXPECT_EQ(StartsMs(store_.Read(kVideo, 2)),
            (std::vector<std::int64_t>{0, 250}));
}

TEST_F(SampleStoreSpliceTest, AnAccessPointBehindTheCursorIsNeverJoined) {
  AppendVideoSeconds(4);
  ASSERT_EQ(store_.Read(kVideo, 6).size(), 6U);
  ASSERT_TRUE(store_.BeginReplacement(kVideo).ok());
  const SampleStore::Splice late =
      Replace(kVideo, Replacement(1000, kHighWidth));
  EXPECT_FALSE(late.joined);
  EXPECT_EQ(late.dropped, 4U);
  EXPECT_TRUE(store_.Replacing(kVideo));
  EXPECT_EQ(store_.Level(kVideo)->retained_samples, 16U);
  const SampleStore::Splice next = Replace(kVideo, Gop(2000));
  EXPECT_TRUE(next.joined);
  EXPECT_EQ(next.at, MediaTime::FromMilliseconds(2000));
  const std::vector<penumbra::EncodedSample> read = store_.Read(kVideo, 16);
  EXPECT_EQ(StartsMs(read),
            (std::vector<std::int64_t>{1500, 1750, 2000, 2250, 2500, 2750}));
  EXPECT_EQ(AnnouncedWidths(read),
            (std::vector<std::int32_t>{0, 0, kHighWidth, 0, 0, 0}));
}

TEST_F(SampleStoreSpliceTest, SamplesBeforeTheAccessPointAreDropped) {
  AppendVideoSeconds(4);
  ASSERT_TRUE(store_.BeginReplacement(kVideo).ok());
  std::vector<penumbra::EncodedSample> samples;
  samples.push_back(Sample(kVideo, 1500, 250, false));
  samples.push_back(Sample(kVideo, 1750, 250, false));
  samples.front().config_change = Announce(VideoConfiguration(kHighWidth));
  for (penumbra::EncodedSample& sample : Gop(2000)) {
    samples.push_back(std::move(sample));
  }
  const SampleStore::Splice splice = Replace(kVideo, std::move(samples));
  EXPECT_TRUE(splice.joined);
  EXPECT_EQ(splice.dropped, 2U);
  EXPECT_EQ(splice.at, MediaTime::FromMilliseconds(2000));
  const std::vector<penumbra::EncodedSample> read = store_.Read(kVideo, 32);
  ASSERT_EQ(read.size(), 12U);
  EXPECT_TRUE(read[8].key_frame);
  EXPECT_EQ(read[8].pts.value, 2000);
  ASSERT_NE(read[8].config_change, nullptr);
  EXPECT_EQ(
      std::get<penumbra::VideoInfo>(read[8].config_change->format).coded_width,
      kHighWidth);
}

TEST_F(SampleStoreSpliceTest, AReplacementWithoutAConfigurationIsRejected) {
  AppendVideoSeconds(2);
  ASSERT_TRUE(store_.BeginReplacement(kVideo).ok());
  const absl::StatusOr<SampleStore::Splice> splice =
      store_.AppendReplacement(kVideo, Gop(1000), std::nullopt);
  EXPECT_EQ(splice.status().code(), absl::StatusCode::kInvalidArgument);
  EXPECT_TRUE(store_.Replacing(kVideo));
  EXPECT_EQ(store_.Level(kVideo)->retained_samples, 8U);
}

TEST_F(SampleStoreSpliceTest, AnEqualConfigurationIsNotAnnouncedAgain) {
  AppendAudioSeconds(3);
  ASSERT_EQ(store_.Read(kAudio, 1).size(), 1U);
  ASSERT_TRUE(store_.BeginReplacement(kAudio).ok());
  std::vector<penumbra::EncodedSample> samples{Sample(kAudio, 1000, 500, true),
                                               Sample(kAudio, 1500, 500, true)};
  samples.front().config_change = Announce(AudioConfiguration(48000));
  EXPECT_TRUE(Replace(kAudio, std::move(samples)).joined);
  for (const penumbra::EncodedSample& sample : store_.Read(kAudio, 8)) {
    EXPECT_EQ(sample.config_change, nullptr) << sample.pts.value;
  }
}

TEST_F(SampleStoreSpliceTest, ADifferentAudioConfigurationIsAnnouncedOnce) {
  AppendAudioSeconds(3);
  ASSERT_TRUE(store_.BeginReplacement(kAudio).ok());
  std::vector<penumbra::EncodedSample> samples{Sample(kAudio, 1000, 500, true),
                                               Sample(kAudio, 1500, 500, true)};
  samples.front().config_change = Announce(AudioConfiguration(44100));
  EXPECT_TRUE(Replace(kAudio, std::move(samples)).joined);
  const std::vector<penumbra::EncodedSample> read = store_.Read(kAudio, 8);
  ASSERT_EQ(read.size(), 4U);
  EXPECT_EQ(read[0].config_change, nullptr);
  EXPECT_EQ(read[1].config_change, nullptr);
  ASSERT_NE(read[2].config_change, nullptr);
  EXPECT_EQ(
      std::get<penumbra::AudioInfo>(read[2].config_change->format).sample_rate,
      44100);
  EXPECT_EQ(read[3].config_change, nullptr);
}

TEST_F(SampleStoreSpliceTest, TheCutRemovesAnEarlierSwitchInTheOldRun) {
  ASSERT_TRUE(store_.Append(kVideo, Gop(0)).ok());
  ASSERT_TRUE(store_.Append(kVideo, Gop(1000)).ok());
  ASSERT_TRUE(store_.Append(kVideo, Replacement(2000, kHighWidth)).ok());
  ASSERT_TRUE(store_.BeginReplacement(kVideo).ok());
  EXPECT_TRUE(Replace(kVideo, Replacement(1000, kHighWidth)).joined);
  const std::vector<penumbra::EncodedSample> read = store_.Read(kVideo, 16);
  EXPECT_EQ(StartsMs(read), (std::vector<std::int64_t>{0, 250, 500, 750, 1000,
                                                       1250, 1500, 1750}));
  EXPECT_EQ(AnnouncedWidths(read),
            (std::vector<std::int32_t>{0, 0, 0, 0, kHighWidth, 0, 0, 0}));
}

TEST_F(SampleStoreSpliceTest,
       AReplacementBackToTheEarlierConfigurationIsSilent) {
  ASSERT_TRUE(store_.Append(kVideo, Gop(0)).ok());
  ASSERT_TRUE(store_.Append(kVideo, Replacement(1000, kHighWidth)).ok());
  ASSERT_TRUE(store_.BeginReplacement(kVideo).ok());
  EXPECT_TRUE(Replace(kVideo, Replacement(1000, kLowWidth)).joined);
  EXPECT_EQ(AnnouncedWidths(store_.Read(kVideo, 16)),
            (std::vector<std::int32_t>{0, 0, 0, 0, 0, 0, 0, 0}));
}

TEST_F(SampleStoreSpliceTest, TheCutFollowsDecodeOrderForReorderedFrames) {
  ASSERT_TRUE(
      store_
          .Append(
              kVideo,
              {Sample(kVideo, 0, 40, true), Sample(kVideo, 120, 40, false),
               Sample(kVideo, 40, 40, false), Sample(kVideo, 80, 40, false),
               Sample(kVideo, 240, 40, false), Sample(kVideo, 160, 40, false),
               Sample(kVideo, 200, 40, false)})
          .ok());
  ASSERT_TRUE(store_.BeginReplacement(kVideo).ok());
  std::vector<penumbra::EncodedSample> samples{Sample(kVideo, 160, 40, true),
                                               Sample(kVideo, 200, 40, false)};
  samples.front().config_change = Announce(VideoConfiguration(kHighWidth));
  const SampleStore::Splice splice = Replace(kVideo, std::move(samples));
  EXPECT_TRUE(splice.joined);
  EXPECT_EQ(StartsMs(store_.Read(kVideo, 16)),
            (std::vector<std::int64_t>{0, 120, 40, 80, 160, 200}));
}

TEST_F(SampleStoreSpliceTest, AReorderedFrameAlreadyReadBlocksAnEarlierSplice) {
  ASSERT_TRUE(store_
                  .Append(kVideo, {Sample(kVideo, 0, 40, true),
                                   Sample(kVideo, 120, 40, false),
                                   Sample(kVideo, 40, 40, false),
                                   Sample(kVideo, 80, 40, false)})
                  .ok());
  ASSERT_EQ(store_.Read(kVideo, 2).size(), 2U);
  EXPECT_EQ(store_.Level(kVideo)->read_end, MediaTime::FromMilliseconds(160));
  ASSERT_TRUE(store_.BeginReplacement(kVideo).ok());
  std::vector<penumbra::EncodedSample> early{Sample(kVideo, 80, 40, true)};
  early.front().config_change = Announce(VideoConfiguration(kHighWidth));
  EXPECT_FALSE(Replace(kVideo, std::move(early)).joined);
  EXPECT_TRUE(Replace(kVideo, {Sample(kVideo, 160, 40, true)}).joined);
  EXPECT_EQ(StartsMs(store_.Read(kVideo, 16)),
            (std::vector<std::int64_t>{40, 80, 160}));
}

TEST_F(SampleStoreSpliceTest, RecallRemovesReadSamplesFromTheSplice) {
  AppendVideoSeconds(6);
  ASSERT_EQ(store_.Read(kVideo, 24).size(), 24U);
  ASSERT_TRUE(store_.BeginReplacement(kVideo).ok());
  const SampleStore::Splice splice = Replace(
      kVideo, Replacement(3000, kHighWidth), MediaTime::FromMilliseconds(2500));
  EXPECT_TRUE(splice.joined);
  EXPECT_TRUE(splice.recalled);
  EXPECT_EQ(splice.at, MediaTime::FromMilliseconds(3000));
  const SampleStore::TrackLevel level = *store_.Level(kVideo);
  EXPECT_EQ(level.retained_samples, 16U);
  EXPECT_EQ(level.unread_samples, 4U);
  EXPECT_EQ(level.read_end, MediaTime::FromMilliseconds(3000));
  EXPECT_EQ(level.buffered_end, MediaTime::FromMilliseconds(4000));
  const std::vector<penumbra::EncodedSample> read = store_.Read(kVideo, 16);
  EXPECT_EQ(StartsMs(read),
            (std::vector<std::int64_t>{3000, 3250, 3500, 3750}));
  EXPECT_EQ(AnnouncedWidths(read),
            (std::vector<std::int32_t>{kHighWidth, 0, 0, 0}));
}

TEST_F(SampleStoreSpliceTest, RecallRecordsTheRenditionAtTheAcceptedSplice) {
  const auto low = std::make_shared<const SampleRendition>(SampleRendition{
      .id = "low", .index = 0, .bitrate = 200'000, .period = 0});
  const auto high = std::make_shared<const SampleRendition>(SampleRendition{
      .id = "high", .index = 1, .bitrate = 800'000, .period = 0});
  const std::vector<std::shared_ptr<const SampleRendition>> low_gop(4, low);
  const std::vector<std::shared_ptr<const SampleRendition>> high_gop(4, high);
  ASSERT_TRUE(store_.Append(kVideo, Gop(0), low_gop).ok());
  ASSERT_TRUE(store_.Append(kVideo, Gop(1000), low_gop).ok());
  ASSERT_TRUE(store_.Append(kVideo, Gop(2000), high_gop).ok());
  std::vector<SampleRenditionChange> changes;
  ASSERT_EQ(store_.Read(kVideo, 12, &changes).size(), 12U);
  ASSERT_EQ(changes.size(), 2U);
  EXPECT_EQ(changes.back().index, high->index);
  EXPECT_EQ(changes.back().time, MediaTime::FromMilliseconds(2000));

  ASSERT_TRUE(store_.BeginReplacement(kVideo).ok());
  auto replacement = Replacement(1000, kHighWidth);
  replacement[2].key_frame = true;
  const std::vector<std::shared_ptr<const SampleRendition>> renditions{
      low, low, high, high};
  const auto splice =
      store_.AppendReplacement(kVideo, std::move(replacement),
                               MediaTime::FromMilliseconds(1500), renditions);
  ASSERT_TRUE(splice.ok()) << splice.status();
  EXPECT_TRUE(splice->recalled);
  EXPECT_EQ(splice->dropped, 2U);

  changes.clear();
  EXPECT_EQ(StartsMs(store_.Read(kVideo, 4, &changes)),
            (std::vector<std::int64_t>{1500, 1750}));
  ASSERT_EQ(changes.size(), 1U);
  EXPECT_EQ(changes.front().time, MediaTime::FromMilliseconds(1500));
  EXPECT_EQ(changes.front().index, high->index);
  EXPECT_EQ(changes.front().bitrate, high->bitrate);
}

TEST_F(SampleStoreSpliceTest, ARecalledTrackIsAlwaysToldItsConfiguration) {
  AppendAudioSeconds(4);
  ASSERT_EQ(store_.Read(kAudio, 8).size(), 8U);
  ASSERT_TRUE(store_.BeginReplacement(kAudio).ok());
  std::vector<penumbra::EncodedSample> samples{Sample(kAudio, 2000, 500, true),
                                               Sample(kAudio, 2500, 500, true)};
  samples.front().config_change = Announce(AudioConfiguration(48000));
  const SampleStore::Splice splice =
      Replace(kAudio, std::move(samples), MediaTime::FromMilliseconds(1500));
  EXPECT_TRUE(splice.recalled);
  const std::vector<penumbra::EncodedSample> read = store_.Read(kAudio, 8);
  ASSERT_EQ(read.size(), 2U);
  ASSERT_NE(read[0].config_change, nullptr);
  EXPECT_EQ(
      std::get<penumbra::AudioInfo>(read[0].config_change->format).sample_rate,
      48000);
  EXPECT_EQ(read[1].config_change, nullptr);
}

TEST_F(SampleStoreSpliceTest, RecallNeverReachesBehindItsFloor) {
  AppendVideoSeconds(6);
  ASSERT_EQ(store_.Read(kVideo, 24).size(), 24U);
  ASSERT_TRUE(store_.BeginReplacement(kVideo).ok());
  const SampleStore::Splice early = Replace(
      kVideo, Replacement(2000, kHighWidth), MediaTime::FromMilliseconds(2500));
  EXPECT_FALSE(early.joined);
  EXPECT_EQ(store_.Level(kVideo)->retained_samples, 24U);
  EXPECT_EQ(store_.Level(kVideo)->unread_samples, 0U);
}

TEST_F(SampleStoreSpliceTest, ARefusedSpliceMovesToTheNextAccessPoint) {
  AppendAudioSeconds(4);
  ASSERT_EQ(store_.Read(kAudio, 8).size(), 8U);
  ASSERT_TRUE(store_.BeginReplacement(kAudio).ok());
  std::vector<penumbra::EncodedSample> samples{Sample(kAudio, 1500, 500, true),
                                               Sample(kAudio, 2000, 500, true),
                                               Sample(kAudio, 2500, 500, true)};
  samples.front().config_change = Announce(AudioConfiguration(44100));
  std::vector<MediaTime> offered;
  const absl::StatusOr<SampleStore::Splice> splice = store_.AppendReplacement(
      kAudio, std::move(samples), MediaTime::FromMilliseconds(1500), {},
      [&offered](MediaTime at, bool recalled) {
        EXPECT_TRUE(recalled);
        offered.push_back(at);
        return at >= MediaTime::FromMilliseconds(2000);
      });
  ASSERT_TRUE(splice.ok()) << splice.status();
  EXPECT_TRUE(splice->joined);
  EXPECT_EQ(splice->at, MediaTime::FromMilliseconds(2000));
  EXPECT_EQ(splice->dropped, 1U);
  EXPECT_EQ(offered,
            (std::vector<MediaTime>{MediaTime::FromMilliseconds(1500),
                                    MediaTime::FromMilliseconds(2000)}));
  const std::vector<penumbra::EncodedSample> read = store_.Read(kAudio, 8);
  ASSERT_EQ(StartsMs(read), (std::vector<std::int64_t>{2000, 2500}));
  ASSERT_NE(read[0].config_change, nullptr);
  EXPECT_EQ(
      std::get<penumbra::AudioInfo>(read[0].config_change->format).sample_rate,
      44100);
}

TEST_F(SampleStoreSpliceTest, ASpliceRefusedEverywhereChangesNothing) {
  AppendVideoSeconds(6);
  ASSERT_EQ(store_.Read(kVideo, 8).size(), 8U);
  ASSERT_TRUE(store_.BeginReplacement(kVideo).ok());
  const SampleStore::TrackLevel before = *store_.Level(kVideo);
  const absl::StatusOr<SampleStore::Splice> refused = store_.AppendReplacement(
      kVideo, Replacement(3000, kHighWidth), std::nullopt, {},
      [](MediaTime, bool) { return false; });
  ASSERT_TRUE(refused.ok()) << refused.status();
  EXPECT_FALSE(refused->joined);
  EXPECT_TRUE(store_.Replacing(kVideo));
  const SampleStore::TrackLevel after = *store_.Level(kVideo);
  EXPECT_EQ(after.retained_samples, before.retained_samples);
  EXPECT_EQ(after.unread_samples, before.unread_samples);
  EXPECT_EQ(after.buffered_end, before.buffered_end);
  const SampleStore::Splice joined = Replace(kVideo, Gop(4000));
  EXPECT_TRUE(joined.joined);
  EXPECT_EQ(joined.at, MediaTime::FromMilliseconds(4000));
}

TEST_F(SampleStoreSpliceTest, AnInfiniteRecallFloorIsRejected) {
  AppendVideoSeconds(2);
  ASSERT_TRUE(store_.BeginReplacement(kVideo).ok());
  EXPECT_EQ(store_
                .AppendReplacement(kVideo, Replacement(1000, kHighWidth),
                                   MediaTime::Unknown())
                .status()
                .code(),
            absl::StatusCode::kInvalidArgument);
}

TEST_F(SampleStoreSpliceTest, TheOtherTrackIsNotTouched) {
  AppendVideoSeconds(4);
  AppendAudioSeconds(4);
  ASSERT_EQ(store_.Read(kAudio, 3).size(), 3U);
  const SampleStore::TrackLevel before = *store_.Level(kAudio);
  ASSERT_TRUE(store_.BeginReplacement(kVideo).ok());
  EXPECT_TRUE(Replace(kVideo, Replacement(1000, kHighWidth)).joined);
  const SampleStore::TrackLevel after = *store_.Level(kAudio);
  EXPECT_EQ(after.retained_samples, before.retained_samples);
  EXPECT_EQ(after.unread_samples, before.unread_samples);
  EXPECT_EQ(after.buffered_end, before.buffered_end);
  EXPECT_EQ(after.read_end, before.read_end);
  EXPECT_FALSE(after.replacing);
}

TEST_F(SampleStoreSpliceTest, BytesAndTheBufferedEndFollowTheSplice) {
  AppendVideoSeconds(4);
  AppendAudioSeconds(4);
  ASSERT_TRUE(store_.BeginReplacement(kVideo).ok());
  std::vector<penumbra::EncodedSample> samples{
      Sample(kVideo, 1000, 250, true, 500)};
  samples.front().config_change = Announce(VideoConfiguration(kHighWidth));
  EXPECT_TRUE(Replace(kVideo, std::move(samples)).joined);
  const SampleStore::TrackLevel level = *store_.Level(kVideo);
  EXPECT_EQ(level.retained_samples, 5U);
  EXPECT_EQ(level.bytes, 540U);
  EXPECT_EQ(level.buffered_end, MediaTime::FromMilliseconds(1250));
  EXPECT_EQ(store_.Bytes(penumbra::StreamType::kVideo), 540U);
  EXPECT_EQ(store_.Ahead(MediaTime::FromMilliseconds(500)),
            penumbra::TimeDelta::FromMilliseconds(750));
}

TEST_F(SampleStoreSpliceTest, AReplacementMayStartPastTheOldRun) {
  AppendVideoSeconds(1);
  ASSERT_EQ(store_.Read(kVideo, 4).size(), 4U);
  ASSERT_TRUE(store_.BeginReplacement(kVideo).ok());
  const SampleStore::Splice splice =
      Replace(kVideo, Replacement(2000, kHighWidth));
  EXPECT_TRUE(splice.joined);
  EXPECT_FALSE(splice.recalled);
  EXPECT_EQ(store_.Level(kVideo)->retained_samples, 8U);
}

TEST_F(SampleStoreSpliceTest, AppendsAreRoutedByTheReplacementState) {
  AppendVideoSeconds(2);
  EXPECT_EQ(
      store_.AppendReplacement(kVideo, Gop(1000), std::nullopt).status().code(),
      absl::StatusCode::kFailedPrecondition);
  ASSERT_TRUE(store_.BeginReplacement(kVideo).ok());
  EXPECT_EQ(store_.Append(kVideo, Gop(2000)).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(store_.BeginReplacement(99).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(
      store_.AppendReplacement(99, Gop(1000), std::nullopt).status().code(),
      absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(store_
                .AppendReplacement(kVideo, {Sample(kAudio, 1000, 250, true)},
                                   std::nullopt)
                .status()
                .code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_FALSE(store_.Replacing(99));
}

TEST_F(SampleStoreSpliceTest, ASecondReplacementNeedsItsOwnConfiguration) {
  AppendVideoSeconds(4);
  ASSERT_TRUE(store_.BeginReplacement(kVideo).ok());
  EXPECT_FALSE(Replace(kVideo, {Sample(kVideo, 900, 100, false)}).joined);
  std::vector<penumbra::EncodedSample> lead{Sample(kVideo, 950, 50, false)};
  lead.front().config_change = Announce(VideoConfiguration(kHighWidth));
  EXPECT_FALSE(Replace(kVideo, std::move(lead)).joined);
  ASSERT_TRUE(store_.BeginReplacement(kVideo).ok());
  EXPECT_EQ(
      store_.AppendReplacement(kVideo, Gop(1000), std::nullopt).status().code(),
      absl::StatusCode::kInvalidArgument);
  EXPECT_TRUE(Replace(kVideo, Replacement(1000, kHighWidth)).joined);
}

TEST_F(SampleStoreSpliceTest, AJoinedReplacementReopensAnEndedTrack) {
  AppendVideoSeconds(3);
  ASSERT_TRUE(store_.MarkEnded(kVideo).ok());
  ASSERT_TRUE(store_.BeginReplacement(kVideo).ok());
  EXPECT_TRUE(Replace(kVideo, Replacement(1000, kHighWidth)).joined);
  EXPECT_FALSE(store_.Level(kVideo)->ended);
  ASSERT_TRUE(store_.Append(kVideo, Gop(2000)).ok());
  ASSERT_TRUE(store_.MarkEnded(kVideo).ok());
  EXPECT_EQ(store_.Read(kVideo, 32).size(), 12U);
  EXPECT_TRUE(store_.AtEnd(kVideo));
}

TEST_F(SampleStoreSpliceTest, AnEndedRunStandsWhenItsReplacementNeverJoins) {
  AppendVideoSeconds(2);
  ASSERT_TRUE(store_.MarkEnded(kVideo).ok());
  ASSERT_EQ(store_.Read(kVideo, 8).size(), 8U);
  ASSERT_TRUE(store_.BeginReplacement(kVideo).ok());
  EXPECT_TRUE(store_.AtEnd(kVideo));
  EXPECT_FALSE(Replace(kVideo, Replacement(1000, kHighWidth)).joined);
  EXPECT_TRUE(store_.MarkEnded(kVideo).ok());
  EXPECT_FALSE(store_.Replacing(kVideo));
  EXPECT_TRUE(store_.AtEnd(kVideo));
}

TEST_F(SampleStoreSpliceTest, AnOpenRunReportsAReplacementThatEndsUnjoined) {
  AppendVideoSeconds(2);
  ASSERT_EQ(store_.Read(kVideo, 8).size(), 8U);
  ASSERT_TRUE(store_.BeginReplacement(kVideo).ok());
  EXPECT_FALSE(Replace(kVideo, Replacement(1000, kHighWidth)).joined);
  EXPECT_EQ(store_.MarkEnded(kVideo).code(), absl::StatusCode::kAborted);
  EXPECT_TRUE(store_.Replacing(kVideo));
  EXPECT_FALSE(store_.Level(kVideo)->ended);
}

TEST_F(SampleStoreSpliceTest, RewindIsRefusedWhileATrackIsReplacing) {
  AppendVideoSeconds(4);
  AppendAudioSeconds(4);
  ASSERT_EQ(store_.Read(kVideo, 8).size(), 8U);
  ASSERT_EQ(store_.Read(kAudio, 4).size(), 4U);
  ASSERT_TRUE(store_.BeginReplacement(kAudio).ok());
  EXPECT_FALSE(store_.Rewind(MediaTime::FromMilliseconds(500)));
  EXPECT_EQ(store_.Level(kVideo)->unread_samples, 8U);
}

TEST_F(SampleStoreSpliceTest, RewindNeverReturnsToTheSupersededRun) {
  AppendVideoSeconds(4);
  AppendAudioSeconds(4);
  ASSERT_EQ(store_.Read(kVideo, 4).size(), 4U);
  ASSERT_EQ(store_.Read(kAudio, 2).size(), 2U);
  ASSERT_TRUE(store_.BeginReplacement(kAudio).ok());
  std::vector<penumbra::EncodedSample> samples{Sample(kAudio, 2000, 500, true),
                                               Sample(kAudio, 2500, 500, true)};
  samples.front().config_change = Announce(AudioConfiguration(48000));
  ASSERT_TRUE(Replace(kAudio, std::move(samples)).joined);
  ASSERT_EQ(store_.Read(kVideo, 8).size(), 8U);
  ASSERT_EQ(store_.Read(kAudio, 4).size(), 4U);
  EXPECT_FALSE(store_.Rewind(MediaTime::FromMilliseconds(1500)));
  EXPECT_EQ(store_.Level(kAudio)->unread_samples, 0U);
  EXPECT_TRUE(store_.Rewind(MediaTime::FromMilliseconds(2600)));
  EXPECT_EQ(StartsMs(store_.Read(kAudio, 8)),
            (std::vector<std::int64_t>{2500}));
  EXPECT_EQ(StartsMs(store_.Read(kVideo, 2)),
            (std::vector<std::int64_t>{2000, 2250}));
}

TEST_F(SampleStoreSpliceTest, ARewindAnnouncesTheConfigurationInEffectThere) {
  ASSERT_TRUE(store_.Append(kVideo, Gop(0)).ok());
  ASSERT_TRUE(store_.Append(kVideo, Replacement(1000, kHighWidth)).ok());
  AppendAudioSeconds(2);
  EXPECT_EQ(AnnouncedWidths(store_.Read(kVideo, 8)),
            (std::vector<std::int32_t>{0, 0, 0, 0, kHighWidth, 0, 0, 0}));
  ASSERT_EQ(store_.Read(kAudio, 4).size(), 4U);
  ASSERT_TRUE(store_.Rewind(MediaTime::FromMilliseconds(300)));
  EXPECT_EQ(
      AnnouncedWidths(store_.Read(kVideo, 8)),
      (std::vector<std::int32_t>{kLowWidth, 0, 0, 0, kHighWidth, 0, 0, 0}));
  ASSERT_TRUE(store_.Rewind(MediaTime::FromMilliseconds(1300)));
  EXPECT_EQ(AnnouncedWidths(store_.Read(kVideo, 8)),
            (std::vector<std::int32_t>{0, 0, 0, 0}));
}

TEST_F(SampleStoreSpliceTest, ARecreatedPortIsToldWhatDiffersFromItsStart) {
  ASSERT_TRUE(store_.Append(kVideo, Gop(0)).ok());
  ASSERT_TRUE(store_.Append(kVideo, Replacement(1000, kHighWidth)).ok());
  AppendAudioSeconds(2);
  ASSERT_EQ(store_.Read(kVideo, 8).size(), 8U);
  ASSERT_EQ(store_.Read(kAudio, 4).size(), 4U);
  ASSERT_TRUE(store_.Rewind(MediaTime::FromMilliseconds(1300)));
  store_.ResetDeliveredConfigurations(Opened());
  EXPECT_EQ(AnnouncedWidths(store_.Read(kVideo, 8)),
            (std::vector<std::int32_t>{kHighWidth, 0, 0, 0}));
  ASSERT_TRUE(store_.Rewind(MediaTime::FromMilliseconds(300)));
  store_.ResetDeliveredConfigurations(Opened());
  EXPECT_EQ(AnnouncedWidths(store_.Read(kVideo, 4)),
            (std::vector<std::int32_t>{0, 0, 0, 0}));
}

TEST_F(SampleStoreSpliceTest, ClearEndsAReplacementAndForgetsItsConfiguration) {
  AppendVideoSeconds(2);
  ASSERT_TRUE(store_.BeginReplacement(kVideo).ok());
  std::vector<penumbra::EncodedSample> lead{Sample(kVideo, 900, 100, false)};
  lead.front().config_change = Announce(VideoConfiguration(kHighWidth));
  EXPECT_FALSE(Replace(kVideo, std::move(lead)).joined);
  store_.Clear();
  EXPECT_FALSE(store_.Replacing(kVideo));
  EXPECT_EQ(store_.Append(kVideo, Gop(5000)).code(),
            absl::StatusCode::kInvalidArgument);
  std::vector<penumbra::EncodedSample> stated = Gop(5000);
  stated.front().config_change = Announce(VideoConfiguration(kHighWidth));
  ASSERT_TRUE(store_.Append(kVideo, std::move(stated)).ok());
  EXPECT_EQ(AnnouncedWidths(store_.Read(kVideo, 4)),
            (std::vector<std::int32_t>{kHighWidth, 0, 0, 0}));
}

TEST_F(SampleStoreSpliceTest, AStatementOnEverySampleIsAnnouncedOnce) {
  const auto low = Announce(VideoConfiguration(kLowWidth));
  const auto high = Announce(VideoConfiguration(kHighWidth));
  std::vector<penumbra::EncodedSample> first = Gop(0);
  for (penumbra::EncodedSample& sample : first) {
    sample.config_change = low;
  }
  std::vector<penumbra::EncodedSample> second = Gop(1000);
  for (penumbra::EncodedSample& sample : second) {
    sample.config_change = high;
  }
  ASSERT_TRUE(store_.Append(kVideo, std::move(first)).ok());
  ASSERT_TRUE(store_.Append(kVideo, std::move(second)).ok());
  EXPECT_EQ(AnnouncedWidths(store_.Read(kVideo, 8)),
            (std::vector<std::int32_t>{0, 0, 0, 0, kHighWidth, 0, 0, 0}));
}

TEST_F(SampleStoreSpliceTest, ALostSampleCannotMislabelTheOnesThatFollow) {
  const auto high = Announce(VideoConfiguration(kHighWidth));
  AppendVideoSeconds(1);
  ASSERT_EQ(store_.Read(kVideo, 4).size(), 4U);
  store_.Clear();
  std::vector<penumbra::EncodedSample> run = Gop(5000);
  for (penumbra::EncodedSample& sample : run) {
    sample.config_change = high;
  }
  run.erase(run.begin());
  run.front().key_frame = true;
  ASSERT_TRUE(store_.Append(kVideo, std::move(run)).ok());
  EXPECT_EQ(AnnouncedWidths(store_.Read(kVideo, 4)),
            (std::vector<std::int32_t>{kHighWidth, 0, 0}));
}

TEST_F(SampleStoreSpliceTest,
       ARepeatedStatementWithAnEqualValueChangesNothing) {
  std::vector<penumbra::EncodedSample> first = Gop(0);
  for (penumbra::EncodedSample& sample : first) {
    sample.config_change = Announce(VideoConfiguration(kLowWidth));
  }
  ASSERT_TRUE(store_.Append(kVideo, std::move(first)).ok());
  EXPECT_EQ(AnnouncedWidths(store_.Read(kVideo, 4)),
            (std::vector<std::int32_t>{0, 0, 0, 0}));
}

TEST_F(SampleStoreSpliceTest, ReadEndFollowsTheCursor) {
  AppendVideoSeconds(3);
  AppendAudioSeconds(3);
  EXPECT_TRUE(store_.Level(kVideo)->read_end.is_unknown());
  ASSERT_EQ(store_.Read(kVideo, 5).size(), 5U);
  ASSERT_EQ(store_.Read(kAudio, 3).size(), 3U);
  EXPECT_EQ(store_.Level(kVideo)->read_end, MediaTime::FromMilliseconds(1250));
  ASSERT_TRUE(store_.Rewind(MediaTime::FromMilliseconds(1100)));
  EXPECT_EQ(store_.Level(kVideo)->read_end, MediaTime::FromMilliseconds(1000));
  EXPECT_EQ(store_.Level(kAudio)->read_end, MediaTime::FromMilliseconds(1000));
  ASSERT_TRUE(store_.Rewind(MediaTime::FromMilliseconds(100)));
  EXPECT_TRUE(store_.Level(kVideo)->read_end.is_unknown());
}

}
}
