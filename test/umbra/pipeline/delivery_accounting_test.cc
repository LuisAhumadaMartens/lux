#include "umbra/pipeline/delivery_accounting.h"

#include <cstdint>
#include <limits>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "gtest/gtest.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"
#include "umbra/base/error_detail.h"
#include "umbra/observability/metrics.h"
#include "umbra/pipeline/sample_source.h"

namespace umbra::pipeline {
namespace {

constexpr uint32_t kVideoTrack = 1;
constexpr uint32_t kAudioTrack = 2;

DeliveredMedia Segment(penumbra::StreamType type, std::string rendition,
                       int64_t bitrate_bps, uint64_t bytes,
                       int64_t duration_ms) {
  return {.type = type,
          .rendition_id = std::move(rendition),
          .bitrate_bps = bitrate_bps,
          .bytes = bytes,
          .start = penumbra::MediaTime::Zero(),
          .duration = penumbra::TimeDelta::FromMilliseconds(duration_ms)};
}

DeliveredMedia Video(std::string rendition, int64_t bitrate_bps) {
  return Segment(penumbra::StreamType::kVideo, std::move(rendition),
                 bitrate_bps, 1000000, 4000);
}

std::vector<observability::RenditionUpdate> Updates(
    const std::vector<observability::MetricsEvent>& events) {
  std::vector<observability::RenditionUpdate> updates;
  for (const auto& event : events) {
    if (const auto* update =
            std::get_if<observability::RenditionUpdate>(&event);
        update != nullptr) {
      updates.push_back(*update);
    }
  }
  return updates;
}

std::vector<observability::BitrateSample> Bitrates(
    const std::vector<observability::MetricsEvent>& events) {
  std::vector<observability::BitrateSample> samples;
  for (const auto& event : events) {
    if (const auto* sample = std::get_if<observability::BitrateSample>(&event);
        sample != nullptr) {
      samples.push_back(*sample);
    }
  }
  return samples;
}

TEST(DeliveryAccountingTest, TheFirstRenditionOfALoadIsNotASwitch) {
  DeliveryAccounting accounting(true);

  EXPECT_TRUE(
      Updates(accounting.Account(kVideoTrack, Video("low", 400000))).empty());
  EXPECT_TRUE(
      Updates(accounting.Account(kVideoTrack, Video("low", 400000))).empty());
}

TEST(DeliveryAccountingTest, AnotherRenditionOnTheSameTrackIsOneSwitch) {
  DeliveryAccounting accounting(true);
  static_cast<void>(accounting.Account(kVideoTrack, Video("low", 400000)));

  const auto updates =
      Updates(accounting.Account(kVideoTrack, Video("high", 2500000)));

  ASSERT_EQ(updates.size(), 1U);
  EXPECT_EQ(updates[0].from_bitrate_bps, 400000);
  EXPECT_EQ(updates[0].to_bitrate_bps, 2500000);
  EXPECT_TRUE(
      Updates(accounting.Account(kVideoTrack, Video("high", 2500000))).empty());
}

TEST(DeliveryAccountingTest, TracksAreAccountedSeparately) {
  DeliveryAccounting accounting(true);
  static_cast<void>(accounting.Account(kVideoTrack, Video("low", 400000)));

  EXPECT_TRUE(Updates(accounting.Account(
                          kAudioTrack, Segment(penumbra::StreamType::kAudio,
                                               "english", 128000, 64000, 4000)))
                  .empty());
  EXPECT_TRUE(
      Updates(accounting.Account(kVideoTrack, Video("low", 400000))).empty());
}

TEST(DeliveryAccountingTest, VideoSegmentsGiveBitrateSamples) {
  DeliveryAccounting accounting(true);

  const auto samples =
      Bitrates(accounting.Account(kVideoTrack, Video("low", 400000)));

  ASSERT_EQ(samples.size(), 1U);
  EXPECT_EQ(samples[0].bits_played, 8000000);
  EXPECT_EQ(samples[0].media_time_ms, 4000);
}

TEST(DeliveryAccountingTest, AudioGivesBitrateSamplesOnlyWithoutVideo) {
  const DeliveredMedia audio =
      Segment(penumbra::StreamType::kAudio, "english", 128000, 64000, 4000);
  DeliveryAccounting with_video(true);
  DeliveryAccounting audio_only(false);

  EXPECT_TRUE(Bitrates(with_video.Account(kAudioTrack, audio)).empty());
  const auto samples = Bitrates(audio_only.Account(kAudioTrack, audio));
  ASSERT_EQ(samples.size(), 1U);
  EXPECT_EQ(samples[0].bits_played, 512000);
}

TEST(DeliveryAccountingTest, SegmentsWithoutDurationGiveNoBitrateSample) {
  DeliveryAccounting accounting(true);

  EXPECT_TRUE(Bitrates(accounting.Account(kVideoTrack,
                                          Segment(penumbra::StreamType::kVideo,
                                                  "low", 400000, 1000, 0)))
                  .empty());
}

TEST(DeliveryAccountingTest, HugeSegmentsSaturateTheBitCount) {
  DeliveryAccounting accounting(true);

  const auto samples = Bitrates(accounting.Account(
      kVideoTrack, Segment(penumbra::StreamType::kVideo, "low", 400000,
                           std::numeric_limits<uint64_t>::max(), 4000)));

  ASSERT_EQ(samples.size(), 1U);
  EXPECT_EQ(samples[0].bits_played, std::numeric_limits<int64_t>::max());
}

TEST(DeliveryAccountingTest, TextIsIgnored) {
  DeliveryAccounting accounting(false);

  EXPECT_TRUE(accounting
                  .Account(3, Segment(penumbra::StreamType::kText, "subs", 0,
                                      1000, 4000))
                  .empty());
}

TEST(DeliveryAccountingTest, ResetStartsANewLoad) {
  DeliveryAccounting accounting(true);
  static_cast<void>(accounting.Account(kVideoTrack, Video("low", 400000)));
  accounting.Reset(true);

  EXPECT_TRUE(
      Updates(accounting.Account(kVideoTrack, Video("high", 2500000))).empty());
}

class MinimalSink final : public SampleSink {
 public:
  void OnOpened(SourceDescription description) override {
    static_cast<void>(description);
  }
  void OnOpenFailed(base::ErrorDetail detail) override {
    static_cast<void>(detail);
  }
  void OnDurationChanged(penumbra::MediaTime duration) override {
    static_cast<void>(duration);
  }
  void OnSamples(penumbra::SeekTicket ticket, uint32_t track_id,
                 std::vector<penumbra::EncodedSample> samples) override {
    static_cast<void>(ticket);
    static_cast<void>(track_id);
    static_cast<void>(samples);
  }
  void OnEndOfStream(penumbra::SeekTicket ticket, uint32_t track_id) override {
    static_cast<void>(ticket);
    static_cast<void>(track_id);
  }
  void OnSourceError(base::ErrorDetail detail) override {
    static_cast<void>(detail);
  }
};

TEST(DeliveryAccountingTest, ASinkIgnoresDeliveryReportsByDefault) {
  MinimalSink sink;
  SampleSink& base = sink;

  base.OnMediaDelivered(penumbra::SeekTicket{1}, kVideoTrack,
                        Video("low", 400000));

  SUCCEED();
}

}
}
