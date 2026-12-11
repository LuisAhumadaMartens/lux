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
#include "mkv_builder.h"
#include "mp4_builder.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/interface/task_runner.h"
#include "ts_builder.h"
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
    if (!first_sample.has_value() && !values.empty()) {
      first_sample = std::move(values.front());
    }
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
  std::optional<penumbra::EncodedSample> first_sample;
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

  void Run(size_t max_passes = 20) {
    for (size_t i = 0; i < max_passes; ++i) {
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

class ProgressiveSeekResolutionTest : public ProgressiveSourceTest {
 protected:
  std::unique_ptr<ProgressiveSource> OpenBytes(std::vector<uint8_t> bytes) {
    source_data_ = std::make_shared<source::test::FakeDataSource>(
        std::move(bytes), true, true, runner_);
    auto created = ProgressiveSource::Create(source_data_, runner_, redactor_);
    EXPECT_TRUE(created.ok());
    if (!created.ok()) {
      return nullptr;
    }
    auto source = std::move(*created);
    sink_ = std::make_shared<RecordingSink>();
    EXPECT_TRUE(runner_->PostTask(
        [raw = source.get(), sink = sink_] { raw->Open(sink); }));
    Run();
    EXPECT_TRUE(sink_->description.has_value());
    if (!sink_->description.has_value()) {
      return nullptr;
    }
    for (const penumbra::StreamConfig& stream : sink_->description->streams) {
      EXPECT_TRUE(
          runner_->PostTask([raw = source.get(), id = stream.info.track_id] {
            raw->RequestSamples(1, id, 1000);
          }));
      Run();
    }
    return source;
  }

  static SeekPoint Resolve(const ProgressiveSource& source, int64_t millis,
                           FastSeekSnap snap = FastSeekSnap::kPrevious) {
    return source.ResolveSeek(penumbra::MediaTime::FromMilliseconds(millis),
                              SeekMode::kFast, snap);
  }

  static penumbra::MediaTime Millis(int64_t millis) {
    return penumbra::MediaTime::FromMilliseconds(millis);
  }

  static demux::test::MkvTrackSpec Video() {
    demux::test::MkvTrackSpec track;
    track.number = 1;
    track.codec = demux::test::MkvTestCodec::kVp9;
    track.default_duration_ns = 200000000;
    return track;
  }

  static demux::test::MkvTrackSpec Opus() {
    demux::test::MkvTrackSpec track;
    track.number = 2;
    track.codec = demux::test::MkvTestCodec::kOpus;
    track.codec_delay_ns = 6500000;
    track.seek_pre_roll_ns = 80000000;
    return track;
  }

  static demux::test::MkvFileSpec Webm(
      std::vector<demux::test::MkvTrackSpec> tracks, bool cues) {
    demux::test::MkvFileSpec spec;
    spec.duration = 3000;
    spec.tracks = std::move(tracks);
    size_t index = 0;
    for (size_t cluster = 0; cluster < 3; ++cluster) {
      demux::test::MkvClusterSpec item;
      item.timestamp = cluster * 1000;
      for (int16_t tick = 0; tick < 1000; tick += 200) {
        demux::test::MkvBlockSpec video;
        video.track = 1;
        video.relative_ticks = tick;
        video.key = tick == 0;
        video.frames = {demux::test::FrameBytes(1, index, 100 + index)};
        item.blocks.push_back(video);
        demux::test::MkvBlockSpec audio;
        audio.track = 2;
        audio.relative_ticks = tick;
        audio.frames = {demux::test::FrameBytes(2, index, 40)};
        audio.frames[0][0] = 0xF8;
        item.blocks.push_back(audio);
        ++index;
      }
      spec.clusters.push_back(item);
    }
    spec.cues = cues;
    return spec;
  }

  std::shared_ptr<RecordingSink> sink_;
};

TEST_F(ProgressiveSeekResolutionTest,
       TransportStreamSeekProbesBeforeDeliveringVideo) {
  demux::test::SyntheticSpec spec;
  spec.frames = 360;
  spec.video_bytes = 19000;
  auto source = OpenBytes(
      demux::test::Flatten(demux::test::BuildSynthetic(spec).packets));
  ASSERT_NE(source, nullptr);
  ASSERT_FALSE(sink_->error.has_value());
  sink_->first_sample.reset();

  const auto target = Millis(19200);
  ASSERT_TRUE(
      runner_->PostTask([raw = source.get(), target, id = spec.video_pid] {
        raw->Seek(2, target);
        raw->RequestSamples(2, id, 1);
      }));
  Run(200);
  ASSERT_TRUE(runner_->PostTask([raw = source.get()] { raw->Close(); }));
  Run();

  ASSERT_FALSE(sink_->error.has_value());
  ASSERT_TRUE(sink_->first_sample.has_value());
  const auto& first = *sink_->first_sample;
  EXPECT_TRUE(first.key_frame);
  EXPECT_TRUE(first.discontinuity);
  const auto pts = penumbra::ToMediaTime(first.pts, penumbra::Rounding::kDown);
  ASSERT_TRUE(pts.has_value());
  EXPECT_LE(*pts, target);
  EXPECT_GE(*pts, target - penumbra::TimeDelta::FromSeconds(3));
}

TEST_F(ProgressiveSeekResolutionTest,
       AVideoCueIsTheExactPositionDespitePreRoll) {
  auto source =
      OpenBytes(demux::test::BuildMkv(Webm({Video(), Opus()}, true)).bytes);
  ASSERT_NE(source, nullptr);

  const SeekPoint exact = Resolve(*source, 2000);
  EXPECT_EQ(exact.presentation_time, Millis(2000));
  EXPECT_EQ(exact.decode_time, Millis(2000));
  const SeekPoint inside = Resolve(*source, 2600);
  EXPECT_EQ(inside.presentation_time, Millis(2000));
  EXPECT_EQ(inside.decode_time, Millis(2000));
  const SeekPoint nearest = Resolve(*source, 1600, FastSeekSnap::kNearest);
  EXPECT_EQ(nearest.presentation_time, Millis(2000));
  EXPECT_EQ(nearest.decode_time, Millis(2000));
}

TEST_F(ProgressiveSeekResolutionTest, ARestartOfOneTrackIsRefused) {
  auto source =
      OpenBytes(demux::test::BuildMkv(Webm({Video(), Opus()}, true)).bytes);
  ASSERT_NE(source, nullptr);
  const size_t samples = sink_->samples;
  EXPECT_FALSE(source->RestartTrack(
      1, 1, {.earliest = Millis(1000), .latest = Millis(2000)}));
  EXPECT_FALSE(source->RestartTrack(
      1, 2, {.earliest = Millis(1000), .latest = Millis(2000)}));
  Run();
  EXPECT_EQ(sink_->samples, samples);
  EXPECT_FALSE(sink_->error.has_value());
}

TEST_F(ProgressiveSeekResolutionTest, AWebmWithoutCuesSeeksExactly) {
  auto source =
      OpenBytes(demux::test::BuildMkv(Webm({Video(), Opus()}, false)).bytes);
  ASSERT_NE(source, nullptr);

  for (const FastSeekSnap snap :
       {FastSeekSnap::kPrevious, FastSeekSnap::kNearest}) {
    const SeekPoint point = Resolve(*source, 1500, snap);
    EXPECT_EQ(point.presentation_time, Millis(1500));
    EXPECT_EQ(point.decode_time, Millis(1500));
  }
}

TEST_F(ProgressiveSeekResolutionTest, AWebmWithOnlyAudioCuesSeeksExactly) {
  auto source =
      OpenBytes(demux::test::BuildMkv(Webm({Opus(), Video()}, true)).bytes);
  ASSERT_NE(source, nullptr);

  for (const FastSeekSnap snap :
       {FastSeekSnap::kPrevious, FastSeekSnap::kNearest}) {
    const SeekPoint point = Resolve(*source, 1500, snap);
    EXPECT_EQ(point.presentation_time, Millis(1500));
    EXPECT_EQ(point.decode_time, Millis(1500));
  }
}

TEST_F(ProgressiveSeekResolutionTest, AnAccurateSeekIsNeverSnapped) {
  auto source =
      OpenBytes(demux::test::BuildMkv(Webm({Video(), Opus()}, true)).bytes);
  ASSERT_NE(source, nullptr);

  const SeekPoint point = source->ResolveSeek(Millis(2600), SeekMode::kAccurate,
                                              FastSeekSnap::kNearest);
  EXPECT_EQ(point.presentation_time, Millis(2600));
  EXPECT_EQ(point.decode_time, Millis(2600));
}

demux::test::TrackSpec FragmentedVideo(size_t count) {
  demux::test::TrackSpec track;
  track.id = 1;
  track.timescale = 1000;
  track.codec = demux::test::TestCodec::kAvc;
  for (size_t index = 0; index < count; ++index) {
    demux::test::SampleSpec sample;
    sample.size = 200 + static_cast<uint32_t>(index);
    sample.duration = 500;
    sample.sync = index % 4 == 0;
    track.samples.push_back(sample);
  }
  return track;
}

TEST_F(ProgressiveSeekResolutionTest,
       AFragmentWithoutAnAccessPointIsNotSnappedTo) {
  demux::test::FragmentedSpec spec;
  spec.tracks = {FragmentedVideo(12)};
  spec.with_sidx = true;
  spec.fragments_without_sap = {1};
  auto source = OpenBytes(demux::test::BuildFragmented(spec).bytes);
  ASSERT_NE(source, nullptr);

  const SeekPoint previous = Resolve(*source, 2500);
  EXPECT_EQ(previous.presentation_time, Millis(0));
  EXPECT_EQ(previous.decode_time, Millis(0));
  const SeekPoint verified = Resolve(*source, 4500);
  EXPECT_EQ(verified.presentation_time, Millis(4000));
  const SeekPoint nearest = Resolve(*source, 2500, FastSeekSnap::kNearest);
  EXPECT_EQ(nearest.presentation_time, Millis(4000));
}

TEST_F(ProgressiveSeekResolutionTest,
       AFragmentedFileWithNoAccessPointSeeksExactly) {
  demux::test::FragmentedSpec spec;
  spec.tracks = {FragmentedVideo(12)};
  spec.with_sidx = true;
  spec.fragments_without_sap = {0, 1, 2};
  auto source = OpenBytes(demux::test::BuildFragmented(spec).bytes);
  ASSERT_NE(source, nullptr);

  const SeekPoint point = Resolve(*source, 2500, FastSeekSnap::kNearest);
  EXPECT_EQ(point.presentation_time, Millis(2500));
  EXPECT_EQ(point.decode_time, Millis(2500));
}

TEST_F(ProgressiveSeekResolutionTest, APrimingEditNeverMovesASeekBeforeZero) {
  demux::test::ProgressiveSpec spec;
  spec.movie_timescale = 44100;
  demux::test::TrackSpec audio;
  audio.id = 2;
  audio.timescale = 44100;
  audio.codec = demux::test::TestCodec::kAac;
  for (size_t index = 0; index < 40; ++index) {
    demux::test::SampleSpec sample;
    sample.size = 120;
    sample.duration = 1024;
    audio.samples.push_back(sample);
  }
  audio.edits = {demux::test::MakeEdit(8704, 1024)};
  spec.tracks = {audio};
  auto source = OpenBytes(demux::test::BuildProgressive(spec).Flatten());
  ASSERT_NE(source, nullptr);

  for (const FastSeekSnap snap :
       {FastSeekSnap::kPrevious, FastSeekSnap::kNearest}) {
    const SeekPoint start =
        source->ResolveSeek(penumbra::MediaTime::Zero(), SeekMode::kFast, snap);
    EXPECT_EQ(start.presentation_time, penumbra::MediaTime::Zero());
    EXPECT_EQ(start.decode_time, penumbra::MediaTime::Zero());
    const SeekPoint later = Resolve(*source, 100, snap);
    EXPECT_GE(later.presentation_time, penumbra::MediaTime::Zero());
    EXPECT_LE(later.decode_time, later.presentation_time);
  }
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
