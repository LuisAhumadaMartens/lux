#include "umbra/pipeline/progressive_source.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <ios>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "fake_data_source.h"
#include "fake_port.h"
#include "gtest/gtest.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/interface/task_runner.h"
#include "umbra/base/error_detail.h"
#include "umbra/base/task_runner.h"
#include "umbra/base/test_support/test_task_environment.h"
#include "umbra/base/url_redactor.h"
#include "umbra/pipeline/media_events.h"
#include "umbra/pipeline/playback_state_machine.h"
#include "umbra/pipeline/sample_source.h"
#include "umbra/player/media_state.h"

namespace umbra::pipeline {
namespace {

class RecordingSink final : public SampleSink {
 public:
  void OnOpened(SourceDescription value) override {
    description = std::move(value);
  }
  void OnOpenFailed(base::ErrorDetail value) override {
    error = std::move(value);
  }
  void OnDurationChanged(penumbra::MediaTime value) override {
    duration = value;
  }
  void OnSamples(penumbra::SeekTicket ticket, uint32_t track_id,
                 std::vector<penumbra::EncodedSample> values) override {
    static_cast<void>(ticket);
    static_cast<void>(track_id);
    samples += values.size();
  }
  void OnEndOfStream(penumbra::SeekTicket ticket, uint32_t track_id) override {
    static_cast<void>(ticket);
    static_cast<void>(track_id);
    ++eos;
  }
  void OnSourceError(base::ErrorDetail value) override {
    error = std::move(value);
  }

  std::optional<SourceDescription> description;
  std::optional<base::ErrorDetail> error;
  penumbra::MediaTime duration = penumbra::MediaTime::Unknown();
  size_t samples = 0;
  size_t eos = 0;
};

class ProgressiveSourceTest : public ::testing::Test {
 protected:
  ProgressiveSourceTest()
      : runner_(environment_.CreateSequencedTaskRunner(
            base::TaskPriority::kControl)),
        redactor_(std::make_shared<const base::UrlRedactor>()) {}

  static std::vector<uint8_t> Fixture(std::string name) {
    const std::string path =
        std::string(LUX_PROGRESSIVE_FIXTURE_DIR) + "/" + std::move(name);
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file),
            std::istreambuf_iterator<char>()};
  }

  void PlayFixture(std::string name, bool finite_duration,
                   bool expects_range_seek = false) {
    source_data_ = std::make_shared<source::test::FakeDataSource>(
        Fixture(std::move(name)), true, true, runner_);
    auto created = ProgressiveSource::Create(source_data_, runner_, redactor_);
    ASSERT_TRUE(created.ok());
    auto source = std::move(*created);
    auto sink = std::make_shared<RecordingSink>();
    ASSERT_TRUE(runner_->PostTask(
        [source = source.get(), sink] { source->Open(sink); }));
    Run();
    ASSERT_TRUE(sink->description.has_value());
    ASSERT_FALSE(sink->description->streams.empty());
    if (finite_duration) {
      EXPECT_TRUE(sink->description->duration.is_finite());
    }
    for (const penumbra::StreamConfig& stream : sink->description->streams) {
      ASSERT_TRUE(
          runner_->PostTask([source = source.get(), id = stream.info.track_id] {
            source->RequestSamples(1, id, 1000);
          }));
      Run();
    }
    EXPECT_GT(sink->samples, 0U);
    EXPECT_GT(sink->eos, 0U);
    EXPECT_FALSE(sink->error.has_value());
    if (expects_range_seek) {
      EXPECT_TRUE(std::ranges::any_of(
          source_data_->Log(), [](const source::test::ReadLogEntry& read) {
            return read.offset != 0;
          }));
    }
  }

  void Run() {
    for (size_t i = 0; i < 20; ++i) {
      source_data_->DeliverAll();
      environment_.RunUntilIdle();
    }
  }

  base::TestTaskEnvironment environment_;
  std::shared_ptr<base::SequencedTaskRunner> runner_;
  std::shared_ptr<const base::UrlRedactor> redactor_;
  std::shared_ptr<source::test::FakeDataSource> source_data_;
};

TEST_F(ProgressiveSourceTest, PlaysProgressiveMp4ToEndOfStream) {
  PlayFixture("progressive_faststart.mp4", true);
}

TEST_F(ProgressiveSourceTest, ReadsTheTailRangeForAnMp4WithTrailingMoov) {
  PlayFixture("progressive_moov_end.mp4", true, true);
}

TEST_F(ProgressiveSourceTest, PlaysWebmToEndOfStream) {
  PlayFixture("webm_vp8_vorbis.webm", false);
}

TEST_F(ProgressiveSourceTest, PlaysTransportStreamToEndOfStream) {
  PlayFixture("h264_aac.ts", false);
}

TEST_F(ProgressiveSourceTest, PlaysMp3ToEndOfStream) {
  PlayFixture("packed_mp3.mp3", false);
}

class ProgressivePortFactory final : public penumbra::PlayerFactory {
 public:
  explicit ProgressivePortFactory(
      std::shared_ptr<penumbra::ControlTaskRunner> runner)
      : port_(std::move(runner)) {}

  absl::StatusOr<penumbra::PortLimits> GetLimits() const override {
    return port_.GetLimits();
  }

  absl::StatusOr<std::unique_ptr<penumbra::Player>> CreatePlayer(
      penumbra::PlayerConfig config,
      std::shared_ptr<penumbra::PlayerCallbacks> callbacks) override {
    for (auto& stream : config.streams) {
      if (stream.info.type() == penumbra::StreamType::kAudio) {
        auto& audio = std::get<penumbra::AudioInfo>(stream.info.format);
        audio.channel_count = 2;
        audio.sample_format = penumbra::SampleFormat::kF32;
      }
    }
    return port_.CreatePlayer(std::move(config), std::move(callbacks));
  }

  penumbra::test::FakePlayer* Player() { return port_.LatestPlayer(); }

 private:
  penumbra::test::FakePort port_;
};

class ProgressivePlaybackTest : public ProgressiveSourceTest {
 protected:
  ProgressivePlaybackTest()
      : control_(std::make_shared<penumbra::test::RunnerAdapter>(runner_)),
        factory_(control_) {}

  void TearDown() override {
    EXPECT_TRUE(
        control_->PostTask([this] { machine_.reset(); }, absl::ZeroDuration())
            .ok());
    environment_.RunUntilIdle();
  }

  void PlayAndCount(std::string name, int video_count, int audio_count);

  std::shared_ptr<penumbra::ControlTaskRunner> control_;
  ProgressivePortFactory factory_;
  std::unique_ptr<PlaybackStateMachine> machine_;
};

void ProgressivePlaybackTest::PlayAndCount(std::string name, int video_count,
                                           int audio_count) {
  const auto bytes = Fixture(std::move(name));
  ASSERT_FALSE(bytes.empty());
  source_data_ = std::make_shared<source::test::FakeDataSource>(bytes, true,
                                                                true, runner_);
  auto created = ProgressiveSource::Create(source_data_, runner_, redactor_);
  ASSERT_TRUE(created.ok());
  auto source = std::move(*created);
  ASSERT_TRUE(control_
                  ->PostTask(
                      [this, &source] {
                        machine_ = std::make_unique<PlaybackStateMachine>(
                            factory_, control_, PlaybackStateMachine::Config{});
                        machine_->SetPreload(player::Preload::kAuto);
                        machine_->Load([&source] { return std::move(source); });
                      },
                      absl::ZeroDuration())
                  .ok());
  Run();
  ASSERT_NE(factory_.Player(), nullptr);
  ASSERT_FALSE(machine_->GetError().has_value());
  const auto& streams = machine_->GetSourceDescription().streams;
  const auto video = std::ranges::find_if(streams, [](const auto& stream) {
    return stream.info.type() == penumbra::StreamType::kVideo;
  });
  const auto audio = std::ranges::find_if(streams, [](const auto& stream) {
    return stream.info.type() == penumbra::StreamType::kAudio;
  });
  ASSERT_EQ(video != streams.end(), video_count != 0);
  ASSERT_EQ(audio != streams.end(), audio_count != 0);
  size_t written = 0;
  for (size_t i = 0; i < 200; ++i) {
    ASSERT_TRUE(
        control_
            ->PostTask(
                [this, &streams] {
                  for (const auto& stream : streams) {
                    const size_t count =
                        stream.info.type() == penumbra::StreamType::kVideo ? 8
                                                                           : 16;
                    const auto status = factory_.Player()->RequestData(
                        stream.info.track_id, count);
                    EXPECT_TRUE(status.ok() ||
                                status.code() ==
                                    absl::StatusCode::kFailedPrecondition);
                  }
                },
                absl::ZeroDuration())
            .ok());
    Run();
    ASSERT_NE(factory_.Player(), nullptr);
    ASSERT_FALSE(machine_->GetError().has_value());
    const size_t now = factory_.Player()->Samples().size();
    if (machine_->GetNetworkState() == NetworkState::kIdle && now == written) {
      break;
    }
    written = now;
  }
  const auto& samples = factory_.Player()->Samples();
  if (video != streams.end()) {
    EXPECT_EQ(std::ranges::count_if(samples,
                                    [video](const auto& sample) {
                                      return sample.track_id ==
                                             video->info.track_id;
                                    }),
              video_count);
  }
  if (audio != streams.end()) {
    EXPECT_EQ(std::ranges::count_if(samples,
                                    [audio](const auto& sample) {
                                      return sample.track_id ==
                                             audio->info.track_id;
                                    }),
              audio_count);
  }
  EXPECT_EQ(machine_->GetNetworkState(), NetworkState::kIdle);
}

TEST_F(ProgressivePlaybackTest, DeliversEveryFaststartSampleToPort) {
  PlayAndCount("progressive_faststart.mp4", 50, 88);
}

TEST_F(ProgressivePlaybackTest, DeliversEveryTrailingMoovSampleToPort) {
  PlayAndCount("progressive_moov_end.mp4", 50, 88);
}

TEST_F(ProgressivePlaybackTest, DeliversEveryWebmSampleToPort) {
  PlayAndCount("webm_vp8_vorbis.webm", 50, 88);
}

TEST_F(ProgressivePlaybackTest, DeliversEveryTransportStreamSampleToPort) {
  PlayAndCount("h264_aac.ts", 50, 95);
}

TEST_F(ProgressivePlaybackTest, DeliversEveryMp3SampleToPort) {
  PlayAndCount("packed_mp3.mp3", 0, 13);
}

}
}
