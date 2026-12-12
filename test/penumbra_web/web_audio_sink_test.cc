#include "penumbra/web/webcodecs/web_audio_sink.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "fake_frame_output.h"
#include "gtest/gtest.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/web/webcodecs/frame_output.h"

namespace penumbra::web {
namespace {

constexpr int32_t kRate = 48'000;
constexpr int32_t kChannels = 2;

class QueueSource final : public AudioSource {
 public:
  void Push(size_t frames, float first = 0.0F) {
    for (size_t i = 0; i < frames * kChannels; ++i) {
      samples_.push_back(first + static_cast<float>(i));
    }
  }

  void SetExtraBytes(size_t extra) { extra_bytes_ = extra; }

  size_t Read(std::span<uint8_t> destination) noexcept override {
    ++reads_;
    last_request_ = destination.size();
    const size_t available = (samples_.size() - cursor_) * sizeof(float);
    const size_t bytes = std::min(destination.size(), available);
    if (bytes > 0) {
      std::memcpy(destination.data(), &samples_[cursor_], bytes);
    }
    cursor_ += bytes / sizeof(float);
    return std::min(destination.size(), bytes + extra_bytes_);
  }

  [[nodiscard]] size_t Reads() const { return reads_; }
  [[nodiscard]] size_t LastRequest() const { return last_request_; }
  [[nodiscard]] size_t QueuedFrames() const {
    return (samples_.size() - cursor_) / kChannels;
  }

 private:
  std::vector<float> samples_;
  size_t cursor_ = 0;
  size_t extra_bytes_ = 0;
  size_t reads_ = 0;
  size_t last_request_ = 0;
};

AudioInfo Format() {
  AudioInfo info;
  info.sample_rate = kRate;
  info.channel_count = kChannels;
  info.sample_format = SampleFormat::kF32;
  return info;
}

AudioDemand MakeDemand(uint64_t epoch, int64_t wanted, int64_t queued,
                       double context_time_s) {
  return AudioDemand{.epoch = epoch,
                     .frames_wanted = wanted,
                     .frames_queued = queued,
                     .context_time_s = context_time_s,
                     .base_latency_s = 0.005,
                     .output_latency_s = 0.012};
}

class WebAudioSinkTest : public testing::Test {
 protected:
  void SetUp() override {
    auto driver = output_.CreateAudioOutputDriver();
    ASSERT_TRUE(driver.ok());
    state_ = output_.Audio().front();
    source_ = std::make_shared<QueueSource>();
    sink_ = std::make_unique<WebAudioSink>(
        std::move(*driver),
        [this](PortError error) { errors_.push_back(std::move(error)); });
  }

  void StartSink() { ASSERT_TRUE(sink_->Start(Format(), source_).ok()); }

  void Send(const AudioDemand& demand) { state_->sink->OnDemand(demand); }

  test::FakeFrameOutput output_;
  std::shared_ptr<test::FakeAudioState> state_;
  std::shared_ptr<QueueSource> source_;
  std::unique_ptr<WebAudioSink> sink_;
  std::vector<PortError> errors_;
};

TEST_F(WebAudioSinkTest, StartOpensTheDriverAtTheStreamFormat) {
  StartSink();
  ASSERT_TRUE(state_->format.has_value());
  EXPECT_EQ(state_->format->sample_rate, kRate);
  EXPECT_EQ(state_->format->channel_count, kChannels);
  EXPECT_EQ(state_->state, AudioOutputState::kSuspended);
}

TEST_F(WebAudioSinkTest, StartRefusesWhatItCannotPlay) {
  EXPECT_EQ(sink_->Start(Format(), nullptr).code(),
            absl::StatusCode::kInvalidArgument);
  AudioInfo silent = Format();
  silent.sample_rate = 0;
  EXPECT_EQ(sink_->Start(silent, source_).code(),
            absl::StatusCode::kInvalidArgument);
  AudioInfo none = Format();
  none.channel_count = 0;
  EXPECT_EQ(sink_->Start(none, source_).code(),
            absl::StatusCode::kInvalidArgument);
  AudioInfo planar = Format();
  planar.sample_format = SampleFormat::kF32Planar;
  EXPECT_EQ(sink_->Start(planar, source_).code(),
            absl::StatusCode::kUnimplemented);
  AudioInfo integer = Format();
  integer.sample_format = SampleFormat::kS16;
  EXPECT_EQ(sink_->Start(integer, source_).code(),
            absl::StatusCode::kUnimplemented);
  EXPECT_FALSE(state_->format.has_value());
  StartSink();
}

TEST_F(WebAudioSinkTest, StartsOnlyOnce) {
  StartSink();
  EXPECT_EQ(sink_->Start(Format(), source_).code(),
            absl::StatusCode::kFailedPrecondition);
}

TEST_F(WebAudioSinkTest, AFailedOpenClosesTheDriverBeforeRetry) {
  state_->open_status = absl::UnavailableError("the context could not open");
  EXPECT_EQ(sink_->Start(Format(), source_).code(),
            absl::StatusCode::kUnavailable);
  EXPECT_EQ(state_->state, AudioOutputState::kClosed);
  EXPECT_EQ(state_->sink, nullptr);

  state_->open_status = absl::OkStatus();
  StartSink();
  EXPECT_EQ(state_->state, AudioOutputState::kSuspended);
}

TEST_F(WebAudioSinkTest, CannotStartAfterStop) {
  ASSERT_TRUE(sink_->Stop().ok());
  EXPECT_EQ(sink_->Start(Format(), source_).code(),
            absl::StatusCode::kFailedPrecondition);
}

TEST_F(WebAudioSinkTest, LatencyIsUnknownBeforeTheFirstDemand) {
  StartSink();
  const auto latency = sink_->GetOutputLatency();
  ASSERT_TRUE(latency.ok());
  EXPECT_FALSE(latency->is_finite());
}

TEST_F(WebAudioSinkTest, AnswersADemandWithTheQueuedSamplesAndItsEpoch) {
  StartSink();
  source_->Push(2'400);
  state_->context_time_s = 1.02;

  Send(MakeDemand(1, 4'800, 2'400, 1.0));

  ASSERT_EQ(state_->writes.size(), 1U);
  EXPECT_EQ(state_->writes[0].first, 1U);
  EXPECT_EQ(state_->writes[0].second.size(), 2'400U * kChannels);
  EXPECT_EQ(state_->writes[0].second[0], 0.0F);
  EXPECT_EQ(state_->writes[0].second[4'799], 4'799.0F);
  EXPECT_EQ(source_->LastRequest(), size_t{4'800} * kChannels * sizeof(float));
  EXPECT_EQ(source_->QueuedFrames(), 0U);
}

TEST_F(WebAudioSinkTest,
       ReportsTheQueueThatRemainsPlusTheBaseAndOutputLatency) {
  StartSink();
  source_->Push(2'400);
  state_->context_time_s = 1.02;

  Send(MakeDemand(1, 4'800, 2'400, 1.0));

  const auto latency = sink_->GetOutputLatency();
  ASSERT_TRUE(latency.ok());
  EXPECT_EQ(latency->InMicroseconds(), 30'000 + 5'000 + 12'000);
}

TEST_F(WebAudioSinkTest, AReadsLatencyIsTheLatencyOfItsOwnDemand) {
  StartSink();
  source_->Push(4'800);
  state_->context_time_s = 2.0;
  Send(MakeDemand(1, 2'400, 0, 2.0));
  EXPECT_EQ(sink_->GetOutputLatency()->InMicroseconds(), 17'000);

  state_->context_time_s = 2.05;
  Send(MakeDemand(1, 2'400, 4'800, 2.05));
  EXPECT_EQ(sink_->GetOutputLatency()->InMicroseconds(), 100'000 + 17'000);
}

TEST_F(WebAudioSinkTest, AnEmptyRingWritesNothing) {
  StartSink();
  state_->context_time_s = 1.0;

  Send(MakeDemand(1, 4'800, 0, 1.0));

  EXPECT_TRUE(state_->writes.empty());
  EXPECT_EQ(source_->Reads(), 1U);
  EXPECT_TRUE(errors_.empty());
  EXPECT_TRUE(sink_->GetOutputLatency()->is_unknown());
}

TEST_F(WebAudioSinkTest, EmptyDemandsKeepTheLatencyOfTheLastRead) {
  StartSink();
  source_->Push(10);
  state_->context_time_s = 1.02;
  Send(MakeDemand(0, 4'800, 2'400, 1.0));

  Send(MakeDemand(0, 4'800, 0, 2.0));
  EXPECT_EQ(sink_->GetOutputLatency()->InMicroseconds(), 47'000);
  Send(MakeDemand(0, 0, 4'800, 2.0));
  EXPECT_EQ(sink_->GetOutputLatency()->InMicroseconds(), 47'000);
}

TEST_F(WebAudioSinkTest, ADemandForNoFramesDoesNotTouchTheRing) {
  StartSink();
  source_->Push(100);

  Send(MakeDemand(1, 0, 0, 0.0));
  Send(MakeDemand(1, -5, 0, 0.0));

  EXPECT_TRUE(state_->writes.empty());
  EXPECT_EQ(source_->Reads(), 0U);
}

TEST_F(WebAudioSinkTest, ReadsNoMoreThanTheFramesWanted) {
  StartSink();
  source_->Push(6'000);

  Send(MakeDemand(1, 4'800, 0, 0.0));

  ASSERT_EQ(state_->writes.size(), 1U);
  EXPECT_EQ(state_->writes[0].second.size(), 4'800U * kChannels);
  EXPECT_EQ(source_->QueuedFrames(), 1'200U);
}

TEST_F(WebAudioSinkTest, CapsADemandAtOneSecond) {
  StartSink();
  source_->Push(100'000);

  Send(MakeDemand(1, int64_t{1} << 40, 0, 0.0));

  ASSERT_EQ(state_->writes.size(), 1U);
  EXPECT_EQ(state_->writes[0].second.size(),
            static_cast<size_t>(kRate) * kChannels);
}

TEST_F(WebAudioSinkTest, BoundsTheByteCountForWideHighRateOutput) {
  AudioInfo wide = Format();
  wide.sample_rate = 192'000;
  wide.channel_count = 32;
  ASSERT_TRUE(sink_->Start(wide, source_).ok());
  Send(MakeDemand(0, wide.sample_rate, 0, 0.0));
  EXPECT_GT(source_->LastRequest(), 0U);
  EXPECT_LE(source_->LastRequest(), 1024U * 1024U);
  EXPECT_EQ(source_->LastRequest() % (32 * sizeof(float)), 0U);
}

TEST_F(WebAudioSinkTest, WritesOnlyWholeFrames) {
  StartSink();
  source_->Push(3);
  source_->SetExtraBytes(3);
  Send(MakeDemand(0, 8, 0, 0.0));
  ASSERT_EQ(state_->writes.size(), 1U);
  EXPECT_EQ(state_->writes[0].second.size(), 3U * kChannels);
}

TEST_F(WebAudioSinkTest, FlushDiscardsAndDropsDemandsOfTheOldEpoch) {
  StartSink();
  source_->Push(1'000);
  Send(MakeDemand(0, 100, 0, 0.0));
  ASSERT_EQ(state_->writes.size(), 1U);
  EXPECT_EQ(state_->writes[0].first, 0U);

  sink_->Flush();
  EXPECT_EQ(state_->epoch, 1U);
  Send(MakeDemand(0, 100, 0, 0.0));
  EXPECT_EQ(state_->writes.size(), 1U);
  EXPECT_EQ(source_->QueuedFrames(), 900U);

  Send(MakeDemand(1, 100, 0, 0.0));
  ASSERT_EQ(state_->writes.size(), 2U);
  EXPECT_EQ(state_->writes[1].first, 1U);
}

TEST_F(WebAudioSinkTest, AFlushForgetsTheLatencyOfEarlierReads) {
  StartSink();
  source_->Push(100);
  Send(MakeDemand(1, 100, 0, 0.0));
  ASSERT_TRUE(sink_->GetOutputLatency()->is_finite());

  sink_->Flush();

  EXPECT_FALSE(sink_->GetOutputLatency()->is_finite());
}

TEST_F(WebAudioSinkTest, ClampsAContextTimeThatRunsBackwards) {
  StartSink();
  source_->Push(100);
  state_->context_time_s = 0.5;

  Send(MakeDemand(1, 100, 2'400, 1.0));

  EXPECT_EQ(sink_->GetOutputLatency()->InMicroseconds(), 50'000 + 17'000);
}

TEST_F(WebAudioSinkTest, ALatencyThatCannotBeComputedIsUnknown) {
  StartSink();
  source_->Push(100);
  AudioDemand bad = MakeDemand(1, 100, 0, 0.0);
  bad.output_latency_s = std::numeric_limits<double>::quiet_NaN();
  Send(bad);
  EXPECT_FALSE(sink_->GetOutputLatency()->is_finite());
}

TEST_F(WebAudioSinkTest, UnrepresentableLatencyIsUnknown) {
  StartSink();
  source_->Push(10);
  AudioDemand demand = MakeDemand(0, 10, 0, 0.0);
  demand.base_latency_s = std::numeric_limits<double>::max();
  Send(demand);
  EXPECT_TRUE(sink_->GetOutputLatency()->is_unknown());
}

TEST_F(WebAudioSinkTest, ADrainedQueueLeavesTheContextLatencies) {
  StartSink();
  source_->Push(1);
  state_->context_time_s = 1.5;
  Send(MakeDemand(0, 4'800, 960, 1.0));
  EXPECT_EQ(sink_->GetOutputLatency()->InMicroseconds(), 17'000);
}

TEST_F(WebAudioSinkTest, NegativeLatenciesAndQueuesCountAsZero) {
  StartSink();
  source_->Push(1);
  AudioDemand demand = MakeDemand(0, 4'800, -10, 1.0);
  demand.base_latency_s = -1.0;
  demand.output_latency_s = -1.0;
  Send(demand);
  EXPECT_EQ(sink_->GetOutputLatency()->InMicroseconds(), 0);
}

TEST_F(WebAudioSinkTest, ResumeRunsTheDriverOnce) {
  StartSink();
  sink_->Resume();
  EXPECT_EQ(state_->resumes, 1U);
  EXPECT_EQ(state_->state, AudioOutputState::kRunning);

  sink_->Resume();
  EXPECT_EQ(state_->resumes, 1U);
  EXPECT_TRUE(errors_.empty());
}

TEST_F(WebAudioSinkTest, ANotAllowedResumeReachesTheObserverAndALaterOneRuns) {
  StartSink();
  state_->allow_resume = false;
  sink_->Resume();
  ASSERT_EQ(state_->state, AudioOutputState::kNotAllowed);
  state_->sink->OnStateChanged(AudioOutputState::kNotAllowed,
                               "NotAllowedError");

  ASSERT_EQ(errors_.size(), 1U);
  EXPECT_EQ(errors_[0].status.code(), absl::StatusCode::kPermissionDenied);
  EXPECT_EQ(errors_[0].category, PortErrorCategory::kPlatform);
  EXPECT_EQ(errors_[0].recovery, RecoveryHint::kTransient);
  EXPECT_NE(errors_[0].status.message().find("NotAllowedError"),
            std::string::npos);

  state_->allow_resume = true;
  sink_->Resume();
  EXPECT_EQ(state_->resumes, 2U);
  EXPECT_EQ(state_->state, AudioOutputState::kRunning);
  state_->sink->OnStateChanged(AudioOutputState::kRunning, "");
  EXPECT_EQ(errors_.size(), 1U);
}

TEST_F(WebAudioSinkTest, ANotAllowedStateWithoutAMessageStillSaysWhy) {
  StartSink();
  state_->sink->OnStateChanged(AudioOutputState::kNotAllowed, "");
  ASSERT_EQ(errors_.size(), 1U);
  EXPECT_FALSE(errors_[0].status.message().empty());
}

TEST_F(WebAudioSinkTest, AWorkletSetupFailureRequiresRecreatingTheOutput) {
  StartSink();
  state_->sink->OnStateChanged(AudioOutputState::kFailed, "module unavailable");
  ASSERT_EQ(errors_.size(), 1U);
  EXPECT_EQ(errors_[0].status.code(), absl::StatusCode::kUnavailable);
  EXPECT_EQ(errors_[0].category, PortErrorCategory::kOutput);
  EXPECT_EQ(errors_[0].recovery, RecoveryHint::kRecreate);
  EXPECT_EQ(errors_[0].status.message(), "module unavailable");
}

TEST_F(WebAudioSinkTest, OtherStateChangesAreNotErrors) {
  StartSink();
  state_->sink->OnStateChanged(AudioOutputState::kSuspended, "");
  state_->sink->OnStateChanged(AudioOutputState::kRunning, "");
  state_->sink->OnStateChanged(AudioOutputState::kClosed, "");
  EXPECT_TRUE(errors_.empty());
}

TEST_F(WebAudioSinkTest, ResumeAndFlushBeforeStartDoNothing) {
  sink_->Resume();
  sink_->Flush();
  EXPECT_EQ(state_->resumes, 0U);
  EXPECT_EQ(state_->epoch, 0U);
}

TEST_F(WebAudioSinkTest, AFailedWriteIsReportedAsAnOutputError) {
  StartSink();
  source_->Push(100);
  state_->write_status = absl::InternalError("the worklet is gone");

  Send(MakeDemand(1, 100, 0, 0.0));

  ASSERT_EQ(errors_.size(), 1U);
  EXPECT_EQ(errors_[0].status.code(), absl::StatusCode::kInternal);
  EXPECT_EQ(errors_[0].category, PortErrorCategory::kOutput);
  EXPECT_EQ(errors_[0].recovery, RecoveryHint::kRecreate);
}

TEST_F(WebAudioSinkTest, StopClosesTheDriverAndIgnoresLaterCallbacks) {
  StartSink();
  source_->Push(100);
  const std::shared_ptr<AudioOutputSink> handler = state_->sink;

  ASSERT_TRUE(sink_->Stop().ok());
  EXPECT_EQ(state_->state, AudioOutputState::kClosed);
  handler->OnDemand(MakeDemand(1, 100, 0, 0.0));
  handler->OnStateChanged(AudioOutputState::kNotAllowed, "late");

  EXPECT_TRUE(state_->writes.empty());
  EXPECT_TRUE(errors_.empty());
  EXPECT_EQ(source_->Reads(), 0U);
  EXPECT_FALSE(sink_->GetOutputLatency()->is_finite());
  EXPECT_TRUE(sink_->Stop().ok());
}

TEST_F(WebAudioSinkTest, StopReleasesTheSource) {
  StartSink();
  const std::weak_ptr<QueueSource> weak = source_;
  source_.reset();
  EXPECT_FALSE(weak.expired());

  ASSERT_TRUE(sink_->Stop().ok());

  EXPECT_TRUE(weak.expired());
}

TEST_F(WebAudioSinkTest, DestroyingTheSinkClosesTheDriver) {
  StartSink();
  const std::shared_ptr<AudioOutputSink> handler = state_->sink;

  sink_.reset();

  EXPECT_EQ(state_->state, AudioOutputState::kClosed);
  handler->OnDemand(MakeDemand(1, 100, 0, 0.0));
  EXPECT_TRUE(state_->writes.empty());
}

TEST_F(WebAudioSinkTest, ResumeAfterStopDoesNotReachTheDriver) {
  StartSink();
  ASSERT_TRUE(sink_->Stop().ok());
  sink_->Resume();
  sink_->Flush();
  EXPECT_EQ(state_->resumes, 0U);
  EXPECT_EQ(state_->epoch, 0U);
}

}
}
