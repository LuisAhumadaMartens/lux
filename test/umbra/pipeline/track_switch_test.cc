#include "umbra/pipeline/track_switch.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "fake_sample_source.h"
#include "gtest/gtest.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/stream_info.h"
#include "umbra/base/error_detail.h"
#include "umbra/pipeline/sample_source.h"

namespace umbra::pipeline {
namespace {

using penumbra::MediaTime;
using penumbra::TimeDelta;

constexpr uint32_t kVideo = 1;
constexpr uint32_t kAudio = 2;
constexpr penumbra::SeekTicket kTicket = 1;

MediaTime Ms(int64_t value) { return MediaTime::FromMilliseconds(value); }

SwitchTrackState Track(penumbra::StreamType type, int64_t position_ms,
                       int64_t read_end_ms, int64_t buffered_end_ms) {
  return {.type = type,
          .position = Ms(position_ms),
          .read_end = Ms(read_end_ms),
          .buffered_end = Ms(buffered_end_ms),
          .rate = 1.0,
          .end_written = false};
}

SwitchPolicy Shallow() {
  return {.video_lead = TimeDelta::FromMilliseconds(1000),
          .truncation_guard = std::nullopt};
}

SwitchPolicy Truncating(int64_t guard_ms) {
  return {.video_lead = TimeDelta::FromMilliseconds(1000),
          .truncation_guard = TimeDelta::FromMilliseconds(guard_ms)};
}

TEST(TrackSwitchPlanTest, AudioRestartsWhereThePortStopsHolding) {
  const std::optional<TrackRestart> plan = PlanTrackRestart(
      Track(penumbra::StreamType::kAudio, 10000, 11000, 40000), Shallow());
  ASSERT_TRUE(plan.has_value());
  EXPECT_EQ(plan->earliest, Ms(11000));
  EXPECT_EQ(plan->latest, Ms(40000));
}

TEST(TrackSwitchPlanTest, VideoAddsTheLeadSoAnAccessPointStaysAhead) {
  const std::optional<TrackRestart> plan = PlanTrackRestart(
      Track(penumbra::StreamType::kVideo, 10000, 10320, 40000), Shallow());
  ASSERT_TRUE(plan.has_value());
  EXPECT_EQ(plan->earliest, Ms(11320));
  EXPECT_EQ(plan->latest, Ms(40000));
}

TEST(TrackSwitchPlanTest, TheLeadScalesWithTheRateAndVanishesWhenPaused) {
  SwitchTrackState state =
      Track(penumbra::StreamType::kVideo, 10000, 10320, 40000);
  state.rate = 2.0;
  EXPECT_EQ(PlanTrackRestart(state, Shallow())->earliest, Ms(12320));
  state.rate = 0.0;
  EXPECT_EQ(PlanTrackRestart(state, Shallow())->earliest, Ms(10320));
  state.rate = 64.0;
  EXPECT_EQ(PlanTrackRestart(state, Shallow())->earliest, Ms(26320));
}

TEST(TrackSwitchPlanTest, TheWindowNeverLeavesAHoleAfterTheOldRun) {
  const std::optional<TrackRestart> plan = PlanTrackRestart(
      Track(penumbra::StreamType::kVideo, 10000, 10320, 10800), Shallow());
  ASSERT_TRUE(plan.has_value());
  EXPECT_EQ(plan->earliest, Ms(10800));
  EXPECT_EQ(plan->latest, Ms(10800));
}

TEST(TrackSwitchPlanTest, NothingReadMeansThePlayheadIsTheCommitPoint) {
  SwitchTrackState state = Track(penumbra::StreamType::kAudio, 5000, 0, 20000);
  state.read_end = MediaTime::Unknown();
  EXPECT_EQ(CommitPoint(state, Shallow()), Ms(5000));
  state.read_end = Ms(3000);
  EXPECT_EQ(CommitPoint(state, Shallow()), Ms(5000));
  state.buffered_end = MediaTime::Unknown();
  const std::optional<TrackRestart> plan = PlanTrackRestart(state, Shallow());
  ASSERT_TRUE(plan.has_value());
  EXPECT_EQ(plan->earliest, Ms(5000));
  EXPECT_EQ(plan->latest, Ms(5000));
}

TEST(TrackSwitchPlanTest, ATruncatingPortCommitsOnlyItsGuard) {
  const SwitchTrackState state =
      Track(penumbra::StreamType::kAudio, 10000, 38000, 40000);
  EXPECT_EQ(CommitPoint(state, Truncating(1500)), Ms(11500));
  EXPECT_EQ(RecallFloor(state.position, Truncating(1500)), Ms(11500));
  const std::optional<TrackRestart> audio =
      PlanTrackRestart(state, Truncating(1500));
  ASSERT_TRUE(audio.has_value());
  EXPECT_EQ(audio->earliest, Ms(11500));
  const std::optional<TrackRestart> video =
      PlanTrackRestart(Track(penumbra::StreamType::kVideo, 10000, 38000, 40000),
                       Truncating(1500));
  ASSERT_TRUE(video.has_value());
  EXPECT_EQ(video->earliest, Ms(12500));
  EXPECT_EQ(video->latest, Ms(40000));
}

TEST(TrackSwitchPlanTest, ATruncatingPortThatHoldsLessCommitsWhatItHolds) {
  EXPECT_EQ(
      CommitPoint(Track(penumbra::StreamType::kAudio, 10000, 10400, 40000),
                  Truncating(1500)),
      Ms(10400));
}

TEST(TrackSwitchPlanTest, AWrittenEndCanOnlyBeTakenBackByTruncation) {
  SwitchTrackState state =
      Track(penumbra::StreamType::kAudio, 58000, 60000, 60000);
  state.end_written = true;
  EXPECT_FALSE(PlanTrackRestart(state, Shallow()).has_value());
  EXPECT_FALSE(CommitPoint(state, Shallow()).has_value());
  const std::optional<TrackRestart> plan =
      PlanTrackRestart(state, Truncating(1000));
  ASSERT_TRUE(plan.has_value());
  EXPECT_EQ(plan->earliest, Ms(59000));
  EXPECT_EQ(plan->latest, Ms(60000));
}

TEST(TrackSwitchPlanTest, AShallowPortHasNoRecallFloor) {
  EXPECT_FALSE(RecallFloor(Ms(1000), Shallow()).has_value());
  EXPECT_FALSE(RecallFloor(MediaTime::Unknown(), Truncating(1000)).has_value());
}

TEST(TrackSwitchPlanTest, InvalidInputsPlanNothing) {
  SwitchTrackState state =
      Track(penumbra::StreamType::kVideo, 10000, 10320, 40000);
  state.position = MediaTime::Unknown();
  EXPECT_FALSE(PlanTrackRestart(state, Shallow()).has_value());
  state = Track(penumbra::StreamType::kVideo, 10000, 10320, 40000);
  state.rate = -1.0;
  EXPECT_FALSE(PlanTrackRestart(state, Shallow()).has_value());
  state.rate = std::numeric_limits<double>::quiet_NaN();
  EXPECT_FALSE(PlanTrackRestart(state, Shallow()).has_value());
  state = Track(penumbra::StreamType::kText, 10000, 10320, 40000);
  EXPECT_FALSE(PlanTrackRestart(state, Shallow()).has_value());
  state = Track(penumbra::StreamType::kVideo, 10000, 10320, 40000);
  SwitchPolicy policy = Shallow();
  policy.video_lead = TimeDelta::FromMilliseconds(-1);
  EXPECT_FALSE(ValidSwitchPolicy(policy));
  EXPECT_FALSE(PlanTrackRestart(state, policy).has_value());
  policy.video_lead = TimeDelta::Unknown();
  EXPECT_FALSE(ValidSwitchPolicy(policy));
  policy = Truncating(-5);
  EXPECT_FALSE(ValidSwitchPolicy(policy));
  EXPECT_FALSE(RecallFloor(Ms(1000), policy).has_value());
  policy.truncation_guard = TimeDelta::Infinite();
  EXPECT_FALSE(ValidSwitchPolicy(policy));
  EXPECT_TRUE(ValidSwitchPolicy(Shallow()));
  EXPECT_TRUE(ValidSwitchPolicy(Truncating(0)));
}

class RecordingSink final : public SampleSink {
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
    for (penumbra::EncodedSample& sample : samples) {
      batches[track_id].push_back(std::move(sample));
    }
  }
  void OnEndOfStream(penumbra::SeekTicket ticket, uint32_t track_id) override {
    static_cast<void>(ticket);
    ended.push_back(track_id);
  }
  void OnSourceError(base::ErrorDetail detail) override {
    static_cast<void>(detail);
  }

  std::map<uint32_t, std::vector<penumbra::EncodedSample>> batches;
  std::vector<uint32_t> ended;
};

class RestartContractTest : public ::testing::Test {
 protected:
  RestartContractTest() {
    penumbra::StreamConfig video;
    video.info.track_id = kVideo;
    video.info.time_base = penumbra::Rational::Of(1, 1000);
    video.info.format = penumbra::VideoInfo{};
    penumbra::StreamConfig audio;
    audio.info.track_id = kAudio;
    audio.info.time_base = penumbra::Rational::Of(1, 1000);
    audio.info.format = penumbra::AudioInfo{};
    control_->description.streams = {video, audio};
    control_->description.duration = MediaTime::FromMilliseconds(20000);
    control_->sample_ms = 100;
    control_->keyframe_interval_ms = 2000;
    control_->mark_access_points = true;
    control_->restartable = true;
    source_.Open(sink_);
    control_->CompleteOpen();
  }

  std::vector<int64_t> Take(uint32_t track_id) {
    std::vector<int64_t> starts;
    for (const penumbra::EncodedSample& sample : sink_->batches[track_id]) {
      starts.push_back(sample.pts.value);
    }
    sink_->batches[track_id].clear();
    return starts;
  }

  std::shared_ptr<test::SourceControl> control_ =
      std::make_shared<test::SourceControl>();
  std::shared_ptr<RecordingSink> sink_ = std::make_shared<RecordingSink>();
  test::FakeSampleSource source_{control_};
};

TEST_F(RestartContractTest, ASourceThatCannotRestartRefusesAndKeepsItsPlace) {
  control_->restartable = false;
  source_.RequestSamples(kTicket, kAudio, 2);
  EXPECT_FALSE(source_.RestartTrack(
      kTicket, kAudio, {.earliest = Ms(5000), .latest = Ms(9000)}));
  source_.RequestSamples(kTicket, kAudio, 2);
  EXPECT_EQ(Take(kAudio), (std::vector<int64_t>{0, 100, 200, 300}));
  EXPECT_TRUE(control_->restarts.empty());
}

TEST_F(RestartContractTest, TheDefaultSourceRefuses) {
  class Minimal final : public SampleSource {
   public:
    void Open(std::shared_ptr<SampleSink> sink) override {
      static_cast<void>(sink);
    }
    void RequestSamples(penumbra::SeekTicket ticket, uint32_t track_id,
                        size_t max_samples) override {
      static_cast<void>(ticket);
      static_cast<void>(track_id);
      static_cast<void>(max_samples);
    }
    [[nodiscard]] SeekPoint ResolveSeek(penumbra::MediaTime position,
                                        SeekMode mode,
                                        FastSeekSnap snap) const override {
      static_cast<void>(mode);
      static_cast<void>(snap);
      return {.presentation_time = position, .decode_time = position};
    }
    void Seek(penumbra::SeekTicket ticket,
              penumbra::MediaTime decode_position) override {
      static_cast<void>(ticket);
      static_cast<void>(decode_position);
    }
    void Close() override {}
  };
  Minimal source;
  EXPECT_FALSE(source.RestartTrack(kTicket, kVideo,
                                   {.earliest = Ms(0), .latest = Ms(1000)}));
}

TEST_F(RestartContractTest, AudioRestartsInTheUnitThatHoldsTheEarliestTime) {
  source_.RequestSamples(kTicket, kAudio, 3);
  ASSERT_EQ(sink_->batches[kAudio].size(), 3U);
  const auto before = sink_->batches[kAudio][0].config_change;
  ASSERT_NE(before, nullptr);
  for (const penumbra::EncodedSample& sample : sink_->batches[kAudio]) {
    EXPECT_EQ(sample.config_change, before);
  }
  ASSERT_EQ(Take(kAudio), (std::vector<int64_t>{0, 100, 200}));
  ASSERT_TRUE(source_.RestartTrack(kTicket, kAudio,
                                   {.earliest = Ms(5250), .latest = Ms(9000)}));
  source_.RequestSamples(kTicket, kAudio, 3);
  ASSERT_EQ(sink_->batches[kAudio].size(), 3U);
  EXPECT_NE(sink_->batches[kAudio][0].config_change, nullptr);
  EXPECT_NE(sink_->batches[kAudio][0].config_change, before);
  EXPECT_TRUE(sink_->batches[kAudio][0].key_frame);
  EXPECT_EQ(sink_->batches[kAudio][1].config_change,
            sink_->batches[kAudio][0].config_change);
  EXPECT_EQ(Take(kAudio), (std::vector<int64_t>{5200, 5300, 5400}));
}

TEST_F(RestartContractTest, VideoRestartsAtTheFirstAccessPointInTheWindow) {
  ASSERT_TRUE(source_.RestartTrack(kTicket, kVideo,
                                   {.earliest = Ms(5250), .latest = Ms(9000)}));
  source_.RequestSamples(kTicket, kVideo, 2);
  ASSERT_EQ(sink_->batches[kVideo].size(), 2U);
  EXPECT_TRUE(sink_->batches[kVideo][0].key_frame);
  EXPECT_NE(sink_->batches[kVideo][0].config_change, nullptr);
  EXPECT_FALSE(sink_->batches[kVideo][1].key_frame);
  EXPECT_EQ(Take(kVideo), (std::vector<int64_t>{6000, 6100}));
  ASSERT_EQ(control_->restarts.size(), 1U);
  EXPECT_EQ(control_->restarts[0].start, Ms(6000));
  EXPECT_EQ(control_->restarts[0].track_id, kVideo);
}

TEST_F(RestartContractTest,
       VideoNeverRestartsPastTheUnitThatHoldsTheLatestTime) {
  ASSERT_TRUE(source_.RestartTrack(kTicket, kVideo,
                                   {.earliest = Ms(5250), .latest = Ms(5600)}));
  source_.RequestSamples(kTicket, kVideo, 1);
  EXPECT_EQ(Take(kVideo), (std::vector<int64_t>{4000}));
}

TEST_F(RestartContractTest, AnAccessPointAtTheEarliestTimeIsUsed) {
  ASSERT_TRUE(source_.RestartTrack(kTicket, kVideo,
                                   {.earliest = Ms(6000), .latest = Ms(9000)}));
  source_.RequestSamples(kTicket, kVideo, 1);
  EXPECT_EQ(Take(kVideo), (std::vector<int64_t>{6000}));
}

TEST_F(RestartContractTest, ARestartVoidsTheRequestThatWasOutstanding) {
  control_->Hold();
  source_.RequestSamples(kTicket, kAudio, 4);
  source_.RequestSamples(kTicket, kVideo, 4);
  ASSERT_TRUE(source_.RestartTrack(kTicket, kAudio,
                                   {.earliest = Ms(8000), .latest = Ms(9000)}));
  control_->Release();
  EXPECT_TRUE(Take(kAudio).empty());
  EXPECT_EQ(Take(kVideo), (std::vector<int64_t>{0, 100, 200, 300}));
  source_.RequestSamples(kTicket, kAudio, 2);
  EXPECT_EQ(Take(kAudio), (std::vector<int64_t>{8000, 8100}));
}

TEST_F(RestartContractTest, TheOtherTrackKeepsItsPosition) {
  source_.RequestSamples(kTicket, kVideo, 3);
  ASSERT_EQ(sink_->batches[kVideo].size(), 3U);
  const auto before = sink_->batches[kVideo][0].config_change;
  ASSERT_NE(before, nullptr);
  ASSERT_EQ(Take(kVideo), (std::vector<int64_t>{0, 100, 200}));
  ASSERT_TRUE(source_.RestartTrack(kTicket, kAudio,
                                   {.earliest = Ms(8000), .latest = Ms(9000)}));
  source_.RequestSamples(kTicket, kVideo, 2);
  ASSERT_EQ(sink_->batches[kVideo].size(), 2U);
  EXPECT_EQ(sink_->batches[kVideo][0].config_change, before);
  EXPECT_EQ(Take(kVideo), (std::vector<int64_t>{300, 400}));
}

TEST_F(RestartContractTest, ALaterRestartSupersedesAnEarlierOne) {
  ASSERT_TRUE(source_.RestartTrack(kTicket, kAudio,
                                   {.earliest = Ms(8000), .latest = Ms(9000)}));
  ASSERT_TRUE(source_.RestartTrack(kTicket, kAudio,
                                   {.earliest = Ms(3000), .latest = Ms(9000)}));
  source_.RequestSamples(kTicket, kAudio, 2);
  ASSERT_EQ(sink_->batches[kAudio].size(), 2U);
  EXPECT_NE(sink_->batches[kAudio][0].config_change, nullptr);
  EXPECT_EQ(Take(kAudio), (std::vector<int64_t>{3000, 3100}));
}

TEST_F(RestartContractTest, AnInvalidWindowOrTrackIsRefused) {
  EXPECT_FALSE(source_.RestartTrack(kTicket, 99,
                                    {.earliest = Ms(0), .latest = Ms(1000)}));
  EXPECT_FALSE(source_.RestartTrack(
      kTicket, kAudio, {.earliest = Ms(2000), .latest = Ms(1000)}));
  EXPECT_FALSE(source_.RestartTrack(
      kTicket, kAudio, {.earliest = MediaTime::Unknown(), .latest = Ms(1000)}));
  EXPECT_TRUE(control_->restarts.empty());
}

}
}
