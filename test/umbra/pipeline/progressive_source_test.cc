#include "umbra/pipeline/progressive_source.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <functional>
#include <ios>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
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
#include "umbra/base/error_catalogue.h"
#include "umbra/base/error_detail.h"
#include "umbra/base/task_runner.h"
#include "umbra/base/test_support/test_task_environment.h"
#include "umbra/base/url_redactor.h"
#include "umbra/observability/category.h"
#include "umbra/observability/log.h"
#include "umbra/pipeline/media_events.h"
#include "umbra/pipeline/playback_state_machine.h"
#include "umbra/pipeline/sample_source.h"
#include "umbra/player/media_state.h"
#include "umbra/player/tracks.h"
#include "umbra/source/source_error.h"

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
    if (on_duration_changed) {
      on_duration_changed();
    }
  }
  void OnSeekableRangeChanged(std::optional<SeekableRange> range) override {
    seekable_range = range;
  }
  void OnSamples(penumbra::SeekTicket ticket, uint32_t track_id,
                 std::vector<penumbra::EncodedSample> values) override {
    static_cast<void>(ticket);
    samples += values.size();
    delivered[track_id] += values.size();
    for (const penumbra::EncodedSample& sample : values) {
      history[track_id].push_back(sample);
    }
    for (const penumbra::EncodedSample& sample : values) {
      if (sample.config_change == nullptr) {
        ++unstated;
      }
      const auto time =
          penumbra::ToMediaTime(sample.pts, penumbra::Rounding::kUp);
      if (sample.key_frame && time.has_value()) {
        key_times[sample.track_id].push_back(*time);
      }
    }
    if (!first_sample.has_value() && !values.empty()) {
      first_sample = std::move(values.front());
    }
    if (on_samples) {
      std::exchange(on_samples, nullptr)();
    }
  }
  void OnEndOfStream(penumbra::SeekTicket ticket, uint32_t track_id) override {
    static_cast<void>(ticket);
    static_cast<void>(track_id);
    ++eos;
  }
  void OnSourceError(base::ErrorDetail value) override {
    error = std::move(value);
    if (on_source_error) {
      on_source_error();
    }
  }

  std::function<void()> on_source_error;
  std::function<void()> on_duration_changed;
  std::function<void()> on_samples;
  std::optional<SourceDescription> description;
  std::optional<base::ErrorDetail> error;
  std::optional<penumbra::EncodedSample> first_sample;
  penumbra::MediaTime duration = penumbra::MediaTime::Unknown();
  std::optional<SeekableRange> seekable_range;
  std::map<uint32_t, std::vector<penumbra::MediaTime>> key_times;
  std::map<uint32_t, size_t> delivered;
  std::map<uint32_t, std::vector<penumbra::EncodedSample>> history;
  size_t samples = 0;
  size_t unstated = 0;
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

  static void PadMdat(std::vector<uint8_t>& bytes, size_t padding) {
    size_t start = 0;
    while (start + 8 <= bytes.size()) {
      const size_t size = (static_cast<size_t>(bytes[start]) << 24) |
                          (static_cast<size_t>(bytes[start + 1]) << 16) |
                          (static_cast<size_t>(bytes[start + 2]) << 8) |
                          static_cast<size_t>(bytes[start + 3]);
      ASSERT_GE(size, 8U);
      if (std::ranges::equal(std::span(bytes).subspan(start + 4, 4),
                             std::string_view("mdat"))) {
        const size_t padded = size + padding;
        for (size_t i = 0; i < 4; ++i) {
          bytes[start + i] = static_cast<uint8_t>(padded >> (24 - 8 * i));
        }
        bytes.insert(bytes.begin() + static_cast<std::ptrdiff_t>(start + size),
                     padding, uint8_t{0});
        return;
      }
      start += size;
    }
    FAIL() << "the fixture has no mdat box";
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
    EXPECT_EQ(sink->unstated, 0U);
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

TEST_F(ProgressiveSourceTest, PlaysATrailingMoovFromASourceThatCannotSeek) {
  for (const bool size_known : {true, false}) {
    for (const size_t padding :
         {size_t{0}, size_t{512} * 1024, size_t{3} * 1024 * 1024}) {
      SCOPED_TRACE(testing::Message()
                   << "size_known " << size_known << " padding " << padding);
      std::vector<uint8_t> bytes = Fixture("progressive_moov_end.mp4");
      PadMdat(bytes, padding);
      source_data_ = std::make_shared<source::test::FakeDataSource>(
          std::move(bytes), false, size_known, runner_);
      auto created =
          ProgressiveSource::Create(source_data_, runner_, redactor_);
      ASSERT_TRUE(created.ok());
      auto source = std::move(*created);
      auto sink = std::make_shared<RecordingSink>();
      ASSERT_TRUE(runner_->PostTask(
          [source = source.get(), sink] { source->Open(sink); }));
      Run(100);
      ASSERT_FALSE(sink->error.has_value());
      ASSERT_TRUE(sink->description.has_value());
      ASSERT_EQ(sink->description->streams.size(), 2U);
      for (const penumbra::StreamConfig& stream : sink->description->streams) {
        ASSERT_TRUE(runner_->PostTask(
            [source = source.get(), id = stream.info.track_id] {
              source->RequestSamples(1, id, 1000);
            }));
        Run();
      }
      EXPECT_GT(sink->samples, 0U);
      EXPECT_EQ(sink->eos, 2U);
      EXPECT_FALSE(sink->error.has_value());
      ASSERT_TRUE(
          runner_->PostTask([source = source.get()] { source->Close(); }));
      Run();
    }
  }
}

TEST_F(ProgressiveSourceTest, PlaysWebmToEndOfStream) {
  PlayFixture("webm_vp8_vorbis.webm", false);
}

TEST_F(ProgressiveSourceTest, PlaysTransportStreamToEndOfStream) {
  PlayFixture("h264_aac.ts", false);
}

TEST_F(ProgressiveSourceTest, PlaysFlvToEndOfStream) {
  PlayFixture("h264_aac.flv", true);
}

TEST_F(ProgressiveSourceTest, PlaysAnFlvStreamThatCannotSeekFromTheStart) {
  source_data_ = std::make_shared<source::test::FakeDataSource>(
      Fixture("h264_aac.flv"), false, false, runner_);
  auto created = ProgressiveSource::Create(source_data_, runner_, redactor_);
  ASSERT_TRUE(created.ok());
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  ASSERT_TRUE(
      runner_->PostTask([source = source.get(), sink] { source->Open(sink); }));
  Run();
  ASSERT_TRUE(sink->description.has_value());
  EXPECT_EQ(sink->description->streams.size(), 2U);
  EXPECT_FALSE(sink->description->seekable_range.has_value());
  for (const penumbra::StreamConfig& stream : sink->description->streams) {
    ASSERT_TRUE(
        runner_->PostTask([source = source.get(), id = stream.info.track_id] {
          source->RequestSamples(1, id, 1000);
        }));
    Run();
  }
  EXPECT_EQ(sink->samples, 58U);
  EXPECT_EQ(sink->eos, 2U);
  EXPECT_FALSE(sink->error.has_value());
  EXPECT_TRUE(std::ranges::all_of(
      source_data_->Log(),
      [](const source::test::ReadLogEntry& read) { return read.offset == 0; }));
}

TEST_F(ProgressiveSourceTest, PlaysMp3ToEndOfStream) {
  PlayFixture("packed_mp3.mp3", false);
}

TEST_F(ProgressiveSourceTest, OpensRawAudioWithADurationAndASeekableRange) {
  for (const std::string_view name : {std::string_view("packed_mp3.mp3"),
                                      std::string_view("packed_aac.aac")}) {
    SCOPED_TRACE(name);
    source_data_ = std::make_shared<source::test::FakeDataSource>(
        Fixture(std::string(name)), true, true, runner_);
    auto created = ProgressiveSource::Create(source_data_, runner_, redactor_);
    ASSERT_TRUE(created.ok());
    auto source = std::move(*created);
    auto sink = std::make_shared<RecordingSink>();
    ASSERT_TRUE(runner_->PostTask(
        [source = source.get(), sink] { source->Open(sink); }));
    Run();
    ASSERT_TRUE(sink->description.has_value());
    ASSERT_TRUE(sink->description->duration.is_finite());
    EXPECT_GT(sink->description->duration, penumbra::MediaTime::Zero());
    ASSERT_TRUE(sink->description->seekable_range.has_value());
    EXPECT_EQ(sink->description->seekable_range->end,
              sink->description->duration);
    EXPECT_TRUE(sink->description->seekable_on_resume);
  }
}

TEST_F(ProgressiveSourceTest, SeeksRawAudioPastAndBehindTheFramesReadSoFar) {
  std::vector<uint8_t> bytes;
  for (size_t index = 0; index < 128; ++index) {
    std::vector<uint8_t> frame(417, 0);
    frame[0] = 0xff;
    frame[1] = 0xfb;
    frame[2] = 0x90;
    frame[3] = 0x64;
    bytes.insert(bytes.end(), frame.begin(), frame.end());
  }
  source_data_ = std::make_shared<source::test::FakeDataSource>(
      std::move(bytes), true, true, runner_);
  auto created = ProgressiveSource::Create(source_data_, runner_, redactor_);
  ASSERT_TRUE(created.ok());
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  ASSERT_TRUE(
      runner_->PostTask([source = source.get(), sink] { source->Open(sink); }));
  Run();
  ASSERT_TRUE(sink->description.has_value());
  const uint32_t track_id = sink->description->streams.front().info.track_id;
  const auto seek_and_read = [&](penumbra::SeekTicket ticket,
                                 penumbra::MediaTime target) {
    sink->first_sample.reset();
    sink->samples = 0;
    ASSERT_TRUE(
        runner_->PostTask([source = source.get(), ticket, target, track_id] {
          source->Seek(ticket, target);
          source->RequestSamples(ticket, track_id, 1000);
        }));
    Run();
  };

  seek_and_read(2, penumbra::MediaTime::FromMilliseconds(2000));
  ASSERT_TRUE(sink->first_sample.has_value());
  EXPECT_EQ(sink->first_sample->pts.value, 31 * 1152);
  EXPECT_EQ(sink->samples, 97U);

  seek_and_read(3, penumbra::MediaTime::FromMilliseconds(500));
  ASSERT_TRUE(sink->first_sample.has_value());
  EXPECT_EQ(sink->first_sample->pts.value, 19 * 1152);
  EXPECT_EQ(sink->samples, 109U);
  EXPECT_FALSE(sink->error.has_value());
}

TEST_F(ProgressiveSourceTest, ReportsRawAudioDurationRefinementsAfterOpening) {
  std::vector<uint8_t> bytes;
  const auto append_frames = [&bytes](uint8_t rate, size_t size, size_t count) {
    for (size_t index = 0; index < count; ++index) {
      std::vector<uint8_t> frame(size, 0);
      frame[0] = 0xff;
      frame[1] = 0xfb;
      frame[2] = rate;
      frame[3] = 0x64;
      bytes.insert(bytes.end(), frame.begin(), frame.end());
    }
  };
  append_frames(0x90, 417, 32);
  append_frames(0xd0, 835, 96);
  source_data_ = std::make_shared<source::test::FakeDataSource>(
      std::move(bytes), true, true, runner_);
  auto created = ProgressiveSource::Create(source_data_, runner_, redactor_);
  ASSERT_TRUE(created.ok());
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  ASSERT_TRUE(
      runner_->PostTask([source = source.get(), sink] { source->Open(sink); }));
  Run();
  ASSERT_TRUE(sink->description.has_value());
  const penumbra::MediaTime estimated = sink->description->duration;
  const uint32_t track_id = sink->description->streams.front().info.track_id;
  ASSERT_TRUE(runner_->PostTask([source = source.get(), track_id] {
    source->RequestSamples(1, track_id, 1000);
  }));
  Run();
  const penumbra::MediaTime exact =
      penumbra::MediaTime::FromMicroseconds(3343673);
  EXPECT_GT(estimated, exact);
  EXPECT_EQ(sink->samples, 128U);
  EXPECT_EQ(sink->duration, exact);
  ASSERT_TRUE(sink->seekable_range.has_value());
  EXPECT_EQ(sink->seekable_range->end, exact);
}

TEST_F(ProgressiveSourceTest, KeepsTheRequestsOfASeekMadeDuringADelivery) {
  source_data_ = std::make_shared<source::test::FakeDataSource>(
      Fixture("progressive_faststart.mp4"), true, true, runner_);
  auto created = ProgressiveSource::Create(source_data_, runner_, redactor_);
  ASSERT_TRUE(created.ok());
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  ASSERT_TRUE(
      runner_->PostTask([raw = source.get(), sink] { raw->Open(sink); }));
  Run();
  ASSERT_TRUE(sink->description.has_value());
  const uint32_t id = sink->description->streams.front().info.track_id;
  size_t before_seek = 0;
  sink->on_samples = [raw = source.get(), recorded = sink.get(), id,
                      &before_seek] {
    before_seek = recorded->samples;
    raw->Seek(2, penumbra::MediaTime::Zero());
    raw->RequestSamples(2, id, 5);
  };

  ASSERT_TRUE(runner_->PostTask(
      [raw = source.get(), id] { raw->RequestSamples(1, id, 3); }));
  Run();

  EXPECT_FALSE(sink->error.has_value());
  EXPECT_GT(before_seek, 0U);
  EXPECT_EQ(sink->samples - before_seek, 5U);
}

class ShortResourceTest : public ProgressiveSourceTest {
 protected:
  static std::vector<uint8_t> CutShort(const std::string& name) {
    std::vector<uint8_t> bytes = Fixture(name);
    bytes.resize(bytes.size() * 3 / 5);
    return bytes;
  }

  void Play(std::vector<uint8_t> bytes,
            std::optional<uint64_t> declared_size = std::nullopt) {
    source_data_ = std::make_shared<source::test::FakeDataSource>(
        std::move(bytes), true, true, runner_);
    if (declared_size.has_value()) {
      source_data_->DeclareSize(declared_size);
    }
    auto created = ProgressiveSource::Create(source_data_, runner_, redactor_);
    ASSERT_TRUE(created.ok());
    source_ = std::move(*created);
    sink_ = std::make_shared<RecordingSink>();
    sink_->on_source_error = [this] { ++errors_; };
    ASSERT_TRUE(runner_->PostTask(
        [source = source_.get(), sink = sink_] { source->Open(sink); }));
    Run();
    Request(1);
  }

  void Request(penumbra::SeekTicket ticket) {
    if (!sink_->description.has_value()) {
      return;
    }
    for (const penumbra::StreamConfig& stream : sink_->description->streams) {
      ASSERT_TRUE(runner_->PostTask(
          [source = source_.get(), ticket, id = stream.info.track_id] {
            source->RequestSamples(ticket, id, 1000);
          }));
      Run();
    }
  }

  void SeekTo(penumbra::SeekTicket ticket, penumbra::MediaTime position) {
    ASSERT_TRUE(runner_->PostTask([source = source_.get(), ticket, position] {
      source->Seek(ticket, position);
    }));
    Run();
    Request(ticket);
  }

  void ExpectFatalMediaCorruption() {
    EXPECT_EQ(sink_->eos, 0U);
    ASSERT_TRUE(sink_->error.has_value());
    EXPECT_EQ(sink_->error->code, base::ErrorCode::kMediaCorrupt);
    EXPECT_EQ(sink_->error->severity, base::ErrorSeverity::kFatal);
    EXPECT_TRUE(source_data_->Closed());
  }

  std::unique_ptr<ProgressiveSource> source_;
  std::shared_ptr<RecordingSink> sink_;
  size_t errors_ = 0;
};

TEST_F(ShortResourceTest, PlaysEveryCompleteSampleThenEndsWithOneWarning) {
  const std::vector<uint8_t> adts = Fixture("packed_aac.aac");
  std::vector<uint8_t> long_adts;
  for (size_t copy = 0; copy < 8; ++copy) {
    long_adts.insert(long_adts.end(), adts.begin(), adts.end());
  }
  long_adts.resize(long_adts.size() - 3);
  const std::array<std::pair<std::string_view, std::vector<uint8_t>>, 6> files =
      {{
          {"faststart mp4", CutShort("progressive_faststart.mp4")},
          {"fragmented mp4", CutShort("fragmented_sidx.mp4")},
          {"webm", CutShort("webm_vp8_vorbis.webm")},
          {"matroska", CutShort("matroska_multi_codec.mkv")},
          {"mp3", CutShort("packed_mp3.mp3")},
          {"adts", long_adts},
      }};
  for (const auto& [name, bytes] : files) {
    SCOPED_TRACE(name);
    errors_ = 0;
    Play(bytes);
    ASSERT_TRUE(sink_->description.has_value());
    EXPECT_GT(sink_->samples, 0U);
    EXPECT_EQ(sink_->eos, sink_->description->streams.size());
    EXPECT_EQ(errors_, 1U);
    ASSERT_TRUE(sink_->error.has_value());
    EXPECT_EQ(sink_->error->code, base::ErrorCode::kMediaCorrupt);
    EXPECT_EQ(sink_->error->severity, base::ErrorSeverity::kDegraded);
    EXPECT_FALSE(source_data_->Closed());
  }
}

TEST_F(ShortResourceTest, ReportsTheDurationThatIsReallyThere) {
  Play(CutShort("progressive_faststart.mp4"));
  ASSERT_TRUE(sink_->description.has_value());
  ASSERT_TRUE(sink_->description->duration.is_finite());
  ASSERT_TRUE(sink_->duration.is_finite());
  EXPECT_LT(sink_->duration, sink_->description->duration);
  ASSERT_TRUE(sink_->seekable_range.has_value());
  EXPECT_EQ(sink_->seekable_range->end, sink_->duration);
}

TEST_F(ShortResourceTest, SeeksPastTheCutToTheEndAndBackToTheStart) {
  Play(CutShort("progressive_faststart.mp4"));
  ASSERT_TRUE(sink_->description.has_value());
  const penumbra::MediaTime played = sink_->duration;
  const size_t first_pass = sink_->samples;
  const size_t streams = sink_->description->streams.size();
  SeekTo(2, sink_->description->duration);
  EXPECT_EQ(sink_->eos, streams * 2);
  EXPECT_EQ(sink_->duration, played);
  SeekTo(3, penumbra::MediaTime::Zero());
  EXPECT_EQ(sink_->eos, streams * 3);
  EXPECT_GT(sink_->samples, first_pass);
  EXPECT_EQ(sink_->duration, played);
  EXPECT_EQ(errors_, 1U);
  EXPECT_FALSE(source_data_->Closed());
}

TEST_F(ShortResourceTest, FailsWhenNoCompleteSampleIsThere) {
  std::vector<uint8_t> bytes = Fixture("progressive_faststart.mp4");
  constexpr std::array<uint8_t, 4> kMdat = {'m', 'd', 'a', 't'};
  const auto mdat = std::ranges::search(bytes, kMdat);
  ASSERT_FALSE(mdat.empty());
  bytes.erase(mdat.end(), bytes.end());
  Play(std::move(bytes));
  ASSERT_TRUE(sink_->description.has_value());
  ExpectFatalMediaCorruption();
}

TEST_F(ShortResourceTest, FailsWhenTheTransferStopsShortOfTheSize) {
  const size_t size = Fixture("progressive_faststart.mp4").size();
  Play(CutShort("progressive_faststart.mp4"), size);
  ASSERT_TRUE(sink_->description.has_value());
  ExpectFatalMediaCorruption();
}

TEST_F(ShortResourceTest, FailsOnDamageBeforeTheEnd) {
  std::vector<uint8_t> bytes = Fixture("progressive_faststart.mp4");
  constexpr std::array<uint8_t, 4> kStsz = {'s', 't', 's', 'z'};
  const auto stsz = std::ranges::search(bytes, kStsz);
  ASSERT_FALSE(stsz.empty());
  constexpr std::ptrdiff_t kFirstEntry = 12;
  constexpr std::ptrdiff_t kDamagedSample = 10;
  *(stsz.end() + kFirstEntry + (kDamagedSample * 4)) = 0x7F;
  Play(std::move(bytes));
  ASSERT_TRUE(sink_->description.has_value());
  ExpectFatalMediaCorruption();
}

TEST_F(ProgressiveSourceTest, AFileWithNoSupportedTrackIsAnUnsupportedCodec) {
  std::vector<uint8_t> bytes = Fixture("audio_priming.m4a");
  ASSERT_FALSE(bytes.empty());
  constexpr std::array<uint8_t, 4> kAac = {'m', 'p', '4', 'a'};
  constexpr std::array<uint8_t, 4> kAlac = {'a', 'l', 'a', 'c'};
  const auto entry = std::ranges::search(bytes, kAac);
  ASSERT_FALSE(entry.empty());
  std::ranges::copy(kAlac, entry.begin());
  source_data_ = std::make_shared<source::test::FakeDataSource>(
      std::move(bytes), true, true, runner_);
  auto created = ProgressiveSource::Create(source_data_, runner_, redactor_);
  ASSERT_TRUE(created.ok());
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  ASSERT_TRUE(
      runner_->PostTask([source = source.get(), sink] { source->Open(sink); }));
  Run();
  EXPECT_FALSE(sink->description.has_value());
  ASSERT_TRUE(sink->error.has_value());
  EXPECT_EQ(sink->error->code, base::ErrorCode::kCodecUnsupported);
  EXPECT_EQ(sink->error->severity, base::ErrorSeverity::kFatal);
}

TEST_F(ProgressiveSourceTest, AReadFailureAfterOpeningIsFatalAndKeepsItsCode) {
  source_data_ = std::make_shared<source::test::FakeDataSource>(
      Fixture("progressive_faststart.mp4"), true, true, runner_);
  auto created = ProgressiveSource::Create(source_data_, runner_, redactor_);
  ASSERT_TRUE(created.ok());
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  ASSERT_TRUE(
      runner_->PostTask([source = source.get(), sink] { source->Open(sink); }));
  Run();
  ASSERT_TRUE(sink->description.has_value());
  for (const penumbra::StreamConfig& stream : sink->description->streams) {
    ASSERT_TRUE(
        runner_->PostTask([source = source.get(), id = stream.info.track_id] {
          source->RequestSamples(1, id, 1000);
        }));
    Run();
  }
  ASSERT_GT(sink->eos, 0U);
  ASSERT_FALSE(sink->error.has_value());
  source_data_->FailNext(source::MakeSourceError(
      base::ErrorCode::kNetworkTimeout, absl::StatusCode::kUnavailable,
      "test read timeout", {}, *redactor_));
  ASSERT_TRUE(runner_->PostTask([source = source.get(), sink] {
    source->Seek(2, penumbra::MediaTime::Zero());
    for (const penumbra::StreamConfig& stream : sink->description->streams) {
      source->RequestSamples(2, stream.info.track_id, 1000);
    }
  }));
  Run();
  ASSERT_TRUE(sink->error.has_value());
  EXPECT_EQ(sink->error->code, base::ErrorCode::kNetworkTimeout);
  EXPECT_EQ(sink->error->severity, base::ErrorSeverity::kFatal);
  EXPECT_TRUE(source_data_->Closed());
}

class ProgressiveSeekResolutionTest : public ProgressiveSourceTest {
 protected:
  std::unique_ptr<ProgressiveSource> OpenBytes(
      std::vector<uint8_t> bytes, size_t grant = 1000, bool seekable = true,
      std::shared_ptr<const penumbra::CapabilityProvider> capabilities =
          nullptr) {
    source_data_ = std::make_shared<source::test::FakeDataSource>(
        std::move(bytes), seekable, seekable, runner_);
    auto created =
        ProgressiveSource::Create(source_data_, runner_, redactor_, {}, {},
                                  nullptr, nullptr, std::move(capabilities));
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
      if (grant != 0) {
        Request(*source, stream.info.track_id, grant);
      }
    }
    return source;
  }

  void Request(ProgressiveSource& source, uint32_t track_id, size_t count) {
    EXPECT_TRUE(runner_->PostTask([&source, track_id, count] {
      source.RequestSamples(1, track_id, count);
    }));
    Run();
  }

  bool Restart(ProgressiveSource& source, uint32_t track_id, int64_t earliest,
               penumbra::SeekTicket ticket = 1) {
    bool restarted = false;
    EXPECT_TRUE(runner_->PostTask([&] {
      restarted = source.RestartTrack(
          ticket, track_id,
          {.earliest = Millis(earliest), .latest = Millis(3000)});
    }));
    Run();
    return restarted;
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

  static demux::test::MkvFileSpec TwoAudioWebm(
      demux::test::MkvTestCodec second_codec =
          demux::test::MkvTestCodec::kOpus) {
    auto second = Opus();
    second.number = 3;
    second.codec = second_codec;
    auto spec = Webm({Video(), Opus(), second}, true);
    size_t index = 0;
    for (demux::test::MkvClusterSpec& cluster : spec.clusters) {
      for (int16_t tick = 0; tick < 1000; tick += 200) {
        demux::test::MkvBlockSpec block;
        block.track = 3;
        block.relative_ticks = tick;
        block.frames = {demux::test::FrameBytes(3, index++, 50)};
        block.frames[0][0] = 0xF8;
        cluster.blocks.push_back(block);
      }
    }
    return spec;
  }

  static std::vector<uint8_t> TwoAudio(demux::test::MkvTestCodec second_codec =
                                           demux::test::MkvTestCodec::kOpus) {
    return demux::test::BuildMkv(TwoAudioWebm(second_codec)).bytes;
  }

  static std::vector<int64_t> Times(
      const std::vector<penumbra::EncodedSample>& samples, size_t from = 0) {
    std::vector<int64_t> times;
    for (size_t i = from; i < samples.size(); ++i) {
      const auto time =
          penumbra::ToMediaTime(samples[i].dts, penumbra::Rounding::kNearest);
      times.push_back(time.has_value() ? time->InMicroseconds() / 1000 : -1);
    }
    return times;
  }

  static std::vector<size_t> Sizes(
      const std::vector<penumbra::EncodedSample>& samples, size_t from = 0) {
    std::vector<size_t> sizes;
    for (size_t i = from; i < samples.size(); ++i) {
      sizes.push_back(samples[i].data.size());
    }
    return sizes;
  }

  std::shared_ptr<RecordingSink> sink_;
};

class AnsweringCapabilities final : public penumbra::CapabilityProvider {
 public:
  explicit AnsweringCapabilities(bool supported) : supported_(supported) {}

  absl::StatusOr<penumbra::DecodingCapability> QueryDecoding(
      const penumbra::CapabilityRequest& request) const override {
    static_cast<void>(request);
    penumbra::DecodingCapability capability;
    capability.supported = supported_;
    return capability;
  }

  absl::StatusOr<bool> CanChangeType(
      const penumbra::StreamConfig& from,
      const penumbra::StreamConfig& to) const override {
    static_cast<void>(from);
    static_cast<void>(to);
    return false;
  }

 private:
  bool supported_;
};

class RefusingCodec final : public penumbra::CapabilityProvider {
 public:
  explicit RefusingCodec(penumbra::CodecId codec) : codec_(codec) {}

  absl::StatusOr<penumbra::DecodingCapability> QueryDecoding(
      const penumbra::CapabilityRequest& request) const override {
    penumbra::DecodingCapability capability;
    capability.supported = request.stream.codec != codec_;
    return capability;
  }

  absl::StatusOr<bool> CanChangeType(
      const penumbra::StreamConfig& from,
      const penumbra::StreamConfig& to) const override {
    static_cast<void>(from);
    static_cast<void>(to);
    return false;
  }

 private:
  penumbra::CodecId codec_;
};

class CountingRefusal final : public penumbra::CapabilityProvider {
 public:
  explicit CountingRefusal(penumbra::CodecId codec) : codec_(codec) {}

  void Allow() { allowed_.store(true); }
  [[nodiscard]] size_t Queries() const { return queries_.load(); }

  absl::StatusOr<penumbra::DecodingCapability> QueryDecoding(
      const penumbra::CapabilityRequest& request) const override {
    queries_.fetch_add(1);
    penumbra::DecodingCapability capability;
    capability.supported = allowed_.load() || request.stream.codec != codec_;
    return capability;
  }

  absl::StatusOr<bool> CanChangeType(
      const penumbra::StreamConfig& from,
      const penumbra::StreamConfig& to) const override {
    static_cast<void>(from);
    static_cast<void>(to);
    return false;
  }

 private:
  penumbra::CodecId codec_;
  std::atomic<bool> allowed_{false};
  mutable std::atomic<size_t> queries_{0};
};

class WarningRecorder final : public observability::Sink {
 public:
  void Write(const observability::LogRecord& record) override {
    if (record.level == observability::Level::kWarning) {
      messages.push_back(record.message);
    }
  }

  std::vector<std::string> messages;
};

TEST_F(ProgressiveSeekResolutionTest, SkipsATrackThePortCannotDecode) {
  auto warnings = std::make_shared<WarningRecorder>();
  observability::SetSink(warnings);
  auto source =
      OpenBytes(Fixture("h264_aac_rebased.flv"), 1000, true,
                std::make_shared<RefusingCodec>(penumbra::CodecId::kAac));
  observability::SetSink(nullptr);
  ASSERT_NE(source, nullptr);
  ASSERT_FALSE(sink_->error.has_value());
  const SourceDescription& description = *sink_->description;
  ASSERT_EQ(description.streams.size(), 1U);
  EXPECT_EQ(description.streams[0].info.codec, penumbra::CodecId::kH264);
  EXPECT_TRUE(description.audio_tracks.empty());
  ASSERT_EQ(description.video_tracks.size(), 1U);
  EXPECT_EQ(source->SelectedAudioTrackId(), "");
  ASSERT_EQ(sink_->delivered.size(), 1U);
  EXPECT_GT(sink_->delivered.begin()->second, 0U);
  ASSERT_EQ(warnings->messages.size(), 1U);
  EXPECT_EQ(warnings->messages[0],
            "skipping a track this device cannot decode");
  ASSERT_TRUE(runner_->PostTask([raw = source.get()] { raw->Close(); }));
  Run();
}

TEST_F(ProgressiveSeekResolutionTest, SkipsVideoThePortCannotDecode) {
  auto source =
      OpenBytes(Fixture("h264_aac_rebased.flv"), 1000, true,
                std::make_shared<RefusingCodec>(penumbra::CodecId::kH264));
  ASSERT_NE(source, nullptr);
  ASSERT_FALSE(sink_->error.has_value());
  const SourceDescription& description = *sink_->description;
  ASSERT_EQ(description.streams.size(), 1U);
  EXPECT_EQ(description.streams[0].info.codec, penumbra::CodecId::kAac);
  EXPECT_TRUE(description.video_tracks.empty());
  ASSERT_EQ(description.audio_tracks.size(), 1U);
  ASSERT_TRUE(runner_->PostTask([raw = source.get()] { raw->Close(); }));
  Run();
}

TEST_F(ProgressiveSeekResolutionTest, DecidesWhichTracksToSkipOnceAtOpening) {
  std::vector<uint8_t> joined = TwoAudio(demux::test::MkvTestCodec::kAc3);
  const std::vector<uint8_t> again = joined;
  joined.insert(joined.end(), again.begin(), again.end());
  auto capabilities =
      std::make_shared<CountingRefusal>(penumbra::CodecId::kAc3);
  auto source = OpenBytes(std::move(joined), 0, true, capabilities);
  ASSERT_NE(source, nullptr);
  ASSERT_FALSE(sink_->error.has_value());
  ASSERT_EQ(sink_->description->audio_tracks.size(), 1U);
  const size_t asked_at_opening = capabilities->Queries();
  EXPECT_GT(asked_at_opening, 0U);
  capabilities->Allow();
  Request(*source, 2, 1000);
  ASSERT_FALSE(sink_->error.has_value());
  EXPECT_GT(sink_->history[2].size(), 15U);
  EXPECT_EQ(capabilities->Queries(), asked_at_opening);
  EXPECT_FALSE(source->SelectAudioTrack("3"));
  EXPECT_EQ(source->SelectedAudioTrackId(), "2");
}

TEST_F(ProgressiveSeekResolutionTest, KeepsEveryTrackWhenThePortDecodesNone) {
  auto warnings = std::make_shared<WarningRecorder>();
  observability::SetSink(warnings);
  auto source = OpenBytes(Fixture("h264_aac_rebased.flv"), 1000, true,
                          std::make_shared<AnsweringCapabilities>(false));
  observability::SetSink(nullptr);
  ASSERT_NE(source, nullptr);
  ASSERT_FALSE(sink_->error.has_value());
  EXPECT_EQ(sink_->description->streams.size(), 2U);
  EXPECT_TRUE(warnings->messages.empty());
  ASSERT_TRUE(runner_->PostTask([raw = source.get()] { raw->Close(); }));
  Run();
}

demux::test::TrackSpec OneChunkOfVideo(size_t count) {
  demux::test::TrackSpec track;
  track.id = 1;
  track.timescale = 30000;
  track.codec = demux::test::TestCodec::kAvc;
  track.samples_per_chunk = static_cast<uint32_t>(count);
  for (size_t index = 0; index < count; ++index) {
    track.samples.push_back(demux::test::MakeSample(
        60 + static_cast<uint32_t>(index), 1001, 0, true));
  }
  return track;
}

demux::test::TrackSpec OneChunkOfAudio(size_t count) {
  demux::test::TrackSpec track;
  track.id = 2;
  track.timescale = 44100;
  track.samples_per_chunk = static_cast<uint32_t>(count);
  for (size_t index = 0; index < count; ++index) {
    track.samples.push_back(demux::test::MakeSample(400, 4096, 0, true));
  }
  return track;
}

demux::test::Bytes AlacSampleEntry() {
  const demux::test::Bytes record = {0,  0, 0x10, 0,   0, 16, 40,   10,
                                     14, 2, 0,    255, 0, 0,  0x40, 0,
                                     0,  1, 0x77, 0,   0, 0,  0xAC, 0x44};
  return demux::test::Box(
      "alac", demux::test::SoundSampleEntryPayload(
                  2, 16, 44100, {demux::test::FullBox("alac", 0, 0, record)}));
}

demux::test::Bytes PcmSampleEntry() {
  return demux::test::Box(
      "sowt", demux::test::SoundSampleEntryPayload(2, 16, 44100, {}));
}

TEST_F(ProgressiveSeekResolutionTest,
       PlaysTheVideoWhenALosslessTrackCannotBeRead) {
  for (const demux::test::Bytes& entry :
       {PcmSampleEntry(), AlacSampleEntry()}) {
    demux::test::TrackSpec audio = OneChunkOfAudio(8);
    audio.sample_entry = entry;
    audio.description_index = 2;
    demux::test::ProgressiveSpec spec;
    spec.tracks = {OneChunkOfVideo(6), audio};
    auto warnings = std::make_shared<WarningRecorder>();
    observability::SetSink(warnings);
    auto source = OpenBytes(demux::test::BuildProgressive(spec).Flatten());
    observability::SetSink(nullptr);
    ASSERT_NE(source, nullptr);
    EXPECT_FALSE(sink_->error.has_value());
    const SourceDescription& description = *sink_->description;
    ASSERT_EQ(description.streams.size(), 1U);
    EXPECT_EQ(description.streams[0].info.codec, penumbra::CodecId::kH264);
    EXPECT_TRUE(description.audio_tracks.empty());
    EXPECT_EQ(sink_->delivered[1], 6U);
    EXPECT_EQ(sink_->delivered.size(), 1U);
    EXPECT_EQ(sink_->eos, 1U);
    ASSERT_EQ(warnings->messages.size(), 1U);
    EXPECT_EQ(warnings->messages[0], "skipping a track that cannot be played");
  }
}

TEST_F(ProgressiveSeekResolutionTest, NeverReadsALosslessTrackThePortRefuses) {
  demux::test::TrackSpec audio = OneChunkOfAudio(8);
  audio.sample_entry = AlacSampleEntry();
  demux::test::ProgressiveSpec spec;
  spec.tracks = {OneChunkOfVideo(6), audio};
  const demux::test::BuiltFile file = demux::test::BuildProgressive(spec);
  const auto first_audio = std::ranges::find(
      file.expected, 2U, &demux::test::ExpectedSample::track_id);
  ASSERT_NE(first_audio, file.expected.end());
  std::vector<uint8_t> bytes = file.Flatten();
  ASSERT_LT(first_audio->offset, bytes.size());
  bytes.resize(first_audio->offset);
  auto warnings = std::make_shared<WarningRecorder>();
  observability::SetSink(warnings);
  auto source =
      OpenBytes(std::move(bytes), 1000, true,
                std::make_shared<RefusingCodec>(penumbra::CodecId::kAlac));
  observability::SetSink(nullptr);
  ASSERT_NE(source, nullptr);
  EXPECT_FALSE(sink_->error.has_value());
  const SourceDescription& description = *sink_->description;
  ASSERT_EQ(description.streams.size(), 1U);
  EXPECT_EQ(description.streams[0].info.codec, penumbra::CodecId::kH264);
  EXPECT_TRUE(description.audio_tracks.empty());
  EXPECT_EQ(sink_->delivered[1], 6U);
  EXPECT_EQ(sink_->eos, 1U);
  ASSERT_EQ(warnings->messages.size(), 1U);
  EXPECT_EQ(warnings->messages[0],
            "skipping a track this device cannot decode");
}

TEST_F(ProgressiveSeekResolutionTest,
       AFaultInATrackThePortRefusesDoesNotFailTheFile) {
  demux::test::TrackSpec audio = OneChunkOfAudio(8);
  audio.description_index = 2;
  demux::test::ProgressiveSpec spec;
  spec.tracks = {OneChunkOfVideo(6), audio};
  std::vector<uint8_t> bytes = demux::test::BuildProgressive(spec).Flatten();
  auto unfiltered = OpenBytes(bytes);
  ASSERT_NE(unfiltered, nullptr);
  ASSERT_TRUE(sink_->error.has_value());
  EXPECT_EQ(sink_->error->severity, base::ErrorSeverity::kFatal);

  auto warnings = std::make_shared<WarningRecorder>();
  observability::SetSink(warnings);
  auto source =
      OpenBytes(std::move(bytes), 1000, true,
                std::make_shared<RefusingCodec>(penumbra::CodecId::kAac));
  observability::SetSink(nullptr);
  ASSERT_NE(source, nullptr);
  EXPECT_FALSE(sink_->error.has_value());
  ASSERT_EQ(sink_->description->streams.size(), 1U);
  EXPECT_EQ(sink_->delivered[1], 6U);
  EXPECT_EQ(sink_->eos, 1U);
  ASSERT_EQ(warnings->messages.size(), 1U);
  EXPECT_EQ(warnings->messages[0],
            "skipping a track this device cannot decode");
}

demux::test::TrackSpec PcmAndAacAudio(
    const std::vector<uint32_t>& chunk_descriptions) {
  demux::test::TrackSpec track;
  track.id = 2;
  track.timescale = 44100;
  track.sample_entry = PcmSampleEntry();
  track.more_sample_entries = {
      demux::test::Box("mp4a", demux::test::AacSampleEntryPayload())};
  track.samples_per_chunk = 4;
  track.chunk_descriptions = chunk_descriptions;
  for (const uint32_t description : chunk_descriptions) {
    for (size_t index = 0; index < 4; ++index) {
      track.samples.push_back(
          description == 1 ? demux::test::MakeSample(400, 100, 0, true)
                           : demux::test::MakeSample(120, 1024, 0, true));
    }
  }
  return track;
}

bool EverySampleIs(const std::vector<penumbra::EncodedSample>& samples,
                   penumbra::CodecId codec) {
  return std::ranges::all_of(samples,
                             [codec](const penumbra::EncodedSample& sample) {
                               return sample.config_change != nullptr &&
                                      sample.config_change->codec == codec;
                             });
}

TEST_F(ProgressiveSeekResolutionTest,
       KeepsTheAudioThePortDecodesThroughADescriptionChange) {
  const std::vector<std::vector<uint32_t>> orders = {
      {1, 1, 2, 2}, {2, 2, 1, 1}, {2, 1, 2, 1}};
  for (const std::vector<uint32_t>& order : orders) {
    demux::test::ProgressiveSpec spec;
    spec.tracks = {OneChunkOfVideo(6), PcmAndAacAudio(order)};
    auto warnings = std::make_shared<WarningRecorder>();
    observability::SetSink(warnings);
    auto source =
        OpenBytes(demux::test::BuildProgressive(spec).Flatten(), 1000, true,
                  std::make_shared<RefusingCodec>(penumbra::CodecId::kPcm));
    observability::SetSink(nullptr);
    ASSERT_NE(source, nullptr);
    EXPECT_FALSE(sink_->error.has_value());
    const SourceDescription& description = *sink_->description;
    ASSERT_EQ(description.streams.size(), 2U);
    EXPECT_EQ(description.streams[1].info.codec, penumbra::CodecId::kAac);
    ASSERT_EQ(description.audio_tracks.size(), 1U);
    EXPECT_EQ(sink_->delivered[1], 6U);
    EXPECT_EQ(sink_->delivered[2], 8U);
    EXPECT_TRUE(EverySampleIs(sink_->history[2], penumbra::CodecId::kAac));
    EXPECT_EQ(sink_->eos, 2U);
    ASSERT_EQ(warnings->messages.size(), 1U);
    EXPECT_EQ(warnings->messages[0],
              "skipping the samples of a sample description this device "
              "cannot decode");
  }
}

TEST_F(ProgressiveSeekResolutionTest,
       PlaysTheDescriptionAFragmentedTrackSelects) {
  struct Case {
    uint32_t trex;
    std::optional<uint32_t> tfhd;
  };
  const std::vector<Case> cases = {{2, std::nullopt}, {1, 2}};
  for (const Case& selected : cases) {
    demux::test::FragmentedSpec spec;
    const demux::test::TrackSpec video = OneChunkOfVideo(12);
    demux::test::TrackSpec audio = OneChunkOfAudio(12);
    audio.sample_entry = PcmSampleEntry();
    audio.more_sample_entries = {
        demux::test::Box("mp4a", demux::test::AacSampleEntryPayload())};
    audio.trex_description = selected.trex;
    audio.tfhd_description = selected.tfhd;
    spec.tracks = {video, audio};
    auto source =
        OpenBytes(demux::test::BuildFragmented(spec).bytes, 1000, true,
                  std::make_shared<RefusingCodec>(penumbra::CodecId::kPcm));
    ASSERT_NE(source, nullptr);
    EXPECT_FALSE(sink_->error.has_value());
    const SourceDescription& description = *sink_->description;
    ASSERT_EQ(description.streams.size(), 2U);
    EXPECT_EQ(description.streams[1].info.codec, penumbra::CodecId::kAac);
    ASSERT_EQ(description.audio_tracks.size(), 1U);
    EXPECT_EQ(sink_->delivered[1], 12U);
    EXPECT_EQ(sink_->delivered[2], 12U);
    EXPECT_TRUE(EverySampleIs(sink_->history[2], penumbra::CodecId::kAac));
  }
}

class RecordingRequests final : public penumbra::CapabilityProvider {
 public:
  absl::StatusOr<penumbra::DecodingCapability> QueryDecoding(
      const penumbra::CapabilityRequest& request) const override {
    requests.push_back(request);
    penumbra::DecodingCapability capability;
    capability.supported = true;
    return capability;
  }

  absl::StatusOr<bool> CanChangeType(
      const penumbra::StreamConfig& from,
      const penumbra::StreamConfig& to) const override {
    static_cast<void>(from);
    static_cast<void>(to);
    return false;
  }

  mutable std::vector<penumbra::CapabilityRequest> requests;
};

TEST_F(ProgressiveSeekResolutionTest,
       AsksThePortWithTheCodecsParameterThePlayerSends) {
  for (const bool mp4 : {true, false}) {
    demux::test::ProgressiveSpec spec;
    spec.tracks = {OneChunkOfVideo(6), OneChunkOfAudio(8)};
    auto capabilities = std::make_shared<RecordingRequests>();
    auto source = OpenBytes(mp4 ? demux::test::BuildProgressive(spec).Flatten()
                                : Fixture("h264_aac_rebased.flv"),
                            1000, true, capabilities);
    ASSERT_NE(source, nullptr);
    EXPECT_FALSE(sink_->error.has_value());
    ASSERT_GE(capabilities->requests.size(), 2U);
    bool video = false;
    bool audio = false;
    for (const penumbra::CapabilityRequest& request : capabilities->requests) {
      EXPECT_FALSE(request.stream.codec_string.empty());
      EXPECT_FALSE(request.encryption_scheme.has_value());
      if (request.stream.type() == penumbra::StreamType::kVideo) {
        video = true;
        EXPECT_EQ(request.mime_type,
                  "video/mp4; codecs=\"" + request.stream.codec_string + "\"");
      } else {
        audio = true;
        EXPECT_EQ(request.mime_type,
                  "audio/mp4; codecs=\"" + request.stream.codec_string + "\"");
      }
    }
    EXPECT_TRUE(video);
    EXPECT_TRUE(audio);
    ASSERT_TRUE(runner_->PostTask([raw = source.get()] { raw->Close(); }));
    Run();
  }
}

TEST_F(ProgressiveSeekResolutionTest, ALateStartingFlvCountsFromPositionZero) {
  auto source = OpenBytes(Fixture("h264_aac_rebased.flv"));
  ASSERT_NE(source, nullptr);
  ASSERT_FALSE(sink_->error.has_value());
  const auto duration = sink_->description->duration;
  ASSERT_TRUE(duration.is_finite());
  EXPECT_GT(duration, Millis(1900));
  EXPECT_LT(duration, Millis(2200));
  ASSERT_TRUE(sink_->description->seekable_range.has_value());
  EXPECT_EQ(sink_->description->seekable_range->start,
            penumbra::MediaTime::Zero());
  EXPECT_EQ(sink_->description->seekable_range->end, duration);
  ASSERT_FALSE(sink_->key_times.empty());
  for (const auto& [track, keys] : sink_->key_times) {
    ASSERT_FALSE(keys.empty());
    EXPECT_LT(keys.front(), Millis(200));
    EXPECT_LT(keys.back(), duration);
  }
  const SeekPoint late = Resolve(*source, 1500);
  EXPECT_GT(late.presentation_time, Millis(800));
  EXPECT_LE(late.presentation_time, Millis(1500));
  sink_->first_sample.reset();
  const uint32_t video = sink_->description->streams.front().info.track_id;
  ASSERT_TRUE(runner_->PostTask(
      [raw = source.get(), target = late.presentation_time, video] {
        raw->Seek(2, target);
        raw->RequestSamples(2, video, 1);
      }));
  Run(200);
  ASSERT_TRUE(runner_->PostTask([raw = source.get()] { raw->Close(); }));
  Run();

  ASSERT_FALSE(sink_->error.has_value());
  ASSERT_TRUE(sink_->first_sample.has_value());
  EXPECT_TRUE(sink_->first_sample->key_frame);
  EXPECT_TRUE(sink_->first_sample->discontinuity);
  const auto pts = penumbra::ToMediaTime(sink_->first_sample->pts,
                                         penumbra::Rounding::kDown);
  ASSERT_TRUE(pts.has_value());
  EXPECT_GE(*pts, Millis(800));
  EXPECT_LE(*pts, Millis(1500));
}

TEST_F(ProgressiveSeekResolutionTest, ListsTheTracksAndPlaysTheFirstOfEach) {
  auto second = Opus();
  second.number = 3;
  auto spec = Webm({Video(), Opus(), second}, true);
  for (demux::test::MkvClusterSpec& cluster : spec.clusters) {
    demux::test::MkvBlockSpec block;
    block.track = 3;
    block.frames = {demux::test::FrameBytes(3, 0, 40)};
    block.frames[0][0] = 0xF8;
    cluster.blocks.push_back(block);
  }
  auto source = OpenBytes(demux::test::BuildMkv(spec).bytes);
  ASSERT_NE(source, nullptr);
  ASSERT_FALSE(sink_->error.has_value());

  const SourceDescription& description = *sink_->description;
  ASSERT_EQ(description.streams.size(), 2U);
  EXPECT_EQ(description.streams[0].info.track_id, 1U);
  EXPECT_EQ(description.streams[1].info.track_id, 2U);
  ASSERT_EQ(description.video_tracks.size(), 1U);
  EXPECT_EQ(description.video_tracks[0].id, "1");
  EXPECT_TRUE(description.video_tracks[0].selected);
  EXPECT_EQ(description.video_tracks[0].height, 90);
  EXPECT_FALSE(description.video_tracks[0].codec.empty());
  ASSERT_EQ(description.audio_tracks.size(), 2U);
  EXPECT_EQ(description.audio_tracks[0].id, "2");
  EXPECT_TRUE(description.audio_tracks[0].enabled);
  EXPECT_EQ(description.audio_tracks[0].kind,
            umbra::player::AudioTrackKind::kMain);
  EXPECT_EQ(description.audio_tracks[1].id, "3");
  EXPECT_FALSE(description.audio_tracks[1].enabled);
  EXPECT_EQ(description.audio_tracks[1].kind,
            umbra::player::AudioTrackKind::kAlternative);
  EXPECT_EQ(source->SelectedAudioTrackId(), "2");
  EXPECT_EQ(source->SelectedVideoTrackId(), "1");
  EXPECT_TRUE(source->SelectAudioTrack("2"));
  EXPECT_TRUE(source->SelectVideoTrack("1"));
  EXPECT_FALSE(source->SelectVideoTrack(""));

  ASSERT_TRUE(runner_->PostTask(
      [raw = source.get()] { raw->RequestSamples(1, 3, 1000); }));
  Run();
  EXPECT_EQ(sink_->delivered[1], 15U);
  EXPECT_EQ(sink_->delivered[2], 15U);
  EXPECT_EQ(sink_->delivered[3], 0U);
}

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

  const auto target = Millis(9200);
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
  EXPECT_NE(first.config_change, nullptr);
  EXPECT_EQ(sink_->unstated, 0U);
  const auto pts = penumbra::ToMediaTime(first.pts, penumbra::Rounding::kDown);
  ASSERT_TRUE(pts.has_value());
  EXPECT_LE(*pts, target);
  EXPECT_GE(*pts, target - penumbra::TimeDelta::FromSeconds(3));
}

TEST_F(ProgressiveSeekResolutionTest,
       ALateStartingTransportStreamStartsAtPositionZero) {
  demux::test::SyntheticSpec spec;
  spec.start = 9000000;
  spec.frames = 100;
  spec.video_bytes = 4000;
  auto source = OpenBytes(
      demux::test::Flatten(demux::test::BuildSynthetic(spec).packets));
  ASSERT_NE(source, nullptr);
  ASSERT_FALSE(sink_->error.has_value());
  const auto duration = sink_->description->duration;
  ASSERT_TRUE(duration.is_finite());
  EXPECT_GT(duration, Millis(3900));
  EXPECT_LT(duration, Millis(4200));
  ASSERT_TRUE(sink_->description->seekable_range.has_value());
  EXPECT_EQ(sink_->description->seekable_range->start,
            penumbra::MediaTime::Zero());
  EXPECT_EQ(sink_->description->seekable_range->end, duration);
  const auto& keys = sink_->key_times[spec.video_pid];
  ASSERT_FALSE(keys.empty());
  EXPECT_LT(keys.front(), Millis(100));
  EXPECT_LT(keys.back(), duration);
  ASSERT_TRUE(runner_->PostTask([raw = source.get()] { raw->Close(); }));
  Run();
}

TEST_F(ProgressiveSeekResolutionTest, ErrorObserverCanReleaseUnindexedSource) {
  auto source = OpenBytes(Fixture("abr_baseline_160x90.mp4"), 1000, false);
  ASSERT_NE(source, nullptr);
  sink_->on_source_error = [&source] { source.reset(); };
  ASSERT_TRUE(runner_->PostTask([&source] {
    source->Seek(2, penumbra::MediaTime::FromMilliseconds(200));
  }));
  Run();
  EXPECT_TRUE(sink_->error.has_value());
  EXPECT_EQ(source, nullptr);
}

TEST_F(ProgressiveSeekResolutionTest,
       PublishesTheLastSampleEndAsAnUnstatedDuration) {
  auto source = OpenBytes(Fixture("abr_baseline_160x90.mp4"));
  ASSERT_NE(source, nullptr);
  EXPECT_FALSE(sink_->description->duration.is_finite());
  EXPECT_FALSE(sink_->description->seekable_range.has_value());
  EXPECT_EQ(sink_->duration, Millis(8000));
  ASSERT_TRUE(sink_->seekable_range.has_value());
  EXPECT_EQ(sink_->seekable_range->start, Millis(0));
  EXPECT_EQ(sink_->seekable_range->end, Millis(8000));
}

TEST_F(ProgressiveSeekResolutionTest,
       ASourceThatCannotSeekGetsADurationButNoSeekableRange) {
  auto source = OpenBytes(Fixture("abr_baseline_160x90.mp4"), 1000, false);
  ASSERT_NE(source, nullptr);
  EXPECT_EQ(sink_->duration, Millis(8000));
  EXPECT_FALSE(sink_->seekable_range.has_value());
}

TEST_F(ProgressiveSeekResolutionTest,
       ADurationListenerCanCloseTheSourceAtTheEnd) {
  source_data_ = std::make_shared<source::test::FakeDataSource>(
      Fixture("abr_baseline_160x90.mp4"), true, true, runner_);
  auto created = ProgressiveSource::Create(source_data_, runner_, redactor_);
  ASSERT_TRUE(created.ok());
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  sink->on_duration_changed = [&source] { source->Close(); };
  ASSERT_TRUE(
      runner_->PostTask([raw = source.get(), sink] { raw->Open(sink); }));
  Run();
  ASSERT_TRUE(sink->description.has_value());
  const uint32_t id = sink->description->streams.front().info.track_id;
  ASSERT_TRUE(runner_->PostTask(
      [raw = source.get(), id] { raw->RequestSamples(1, id, 1000); }));
  Run();
  EXPECT_EQ(sink->duration, Millis(8000));
  EXPECT_EQ(sink->eos, 0U);
  EXPECT_FALSE(sink->seekable_range.has_value());
  EXPECT_FALSE(sink->error.has_value());
}

TEST_F(ProgressiveSeekResolutionTest, LeavesAStatedDurationAlone) {
  auto source = OpenBytes(Fixture("progressive_faststart.mp4"));
  ASSERT_NE(source, nullptr);
  EXPECT_TRUE(sink_->description->duration.is_finite());
  EXPECT_GT(sink_->eos, 0U);
  EXPECT_FALSE(sink_->duration.is_finite());
  EXPECT_FALSE(sink_->seekable_range.has_value());
}

TEST_F(ProgressiveSeekResolutionTest,
       SeeksAFragmentedFileWithoutAnIndexFromAKeyFrame) {
  auto source = OpenBytes(Fixture("abr_baseline_160x90.mp4"));
  ASSERT_NE(source, nullptr);
  const uint32_t id = sink_->description->streams.front().info.track_id;
  sink_->first_sample.reset();
  ASSERT_TRUE(runner_->PostTask([raw = source.get(), id] {
    raw->Seek(2, penumbra::MediaTime::FromMilliseconds(5000));
    raw->RequestSamples(2, id, 1);
  }));
  Run();

  ASSERT_FALSE(sink_->error.has_value());
  ASSERT_TRUE(sink_->first_sample.has_value());
  EXPECT_TRUE(sink_->first_sample->key_frame);
  const auto pts = penumbra::ToMediaTime(sink_->first_sample->pts,
                                         penumbra::Rounding::kDown);
  ASSERT_TRUE(pts.has_value());
  EXPECT_LE(*pts, Millis(5000));
  EXPECT_GE(*pts, Millis(3000));
}

class TransportStreamScanTest : public ProgressiveSeekResolutionTest {
 protected:
  void SetUp() override {
    spec_.start = 0;
    spec_.frames = 360;
    spec_.video_bytes = 19000;
    source_ = OpenBytes(
        demux::test::Flatten(demux::test::BuildSynthetic(spec_).packets));
    ASSERT_NE(source_, nullptr);
    for (size_t attempt = 0; attempt < 8 && sink_->eos < 2; ++attempt) {
      ASSERT_TRUE(runner_->PostTask([this] {
        source_->RequestSamples(1, spec_.video_pid, 1000);
        source_->RequestSamples(1, spec_.audio_pid, 1000);
      }));
      Run(200);
    }
    ASSERT_FALSE(sink_->error.has_value());
    keys_ = sink_->key_times[spec_.video_pid];
    ASSERT_GT(keys_.size(), 8U);
    samples_before_ = sink_->samples;
  }

  void TearDown() override {
    if (source_ != nullptr) {
      ASSERT_TRUE(runner_->PostTask([this] { source_->Close(); }));
      Run();
    }
  }

  void Scan(penumbra::MediaTime target, FastSeekSnap snap) {
    resolved_.reset();
    ASSERT_TRUE(runner_->PostTask([this, target, snap] {
      EXPECT_TRUE(source_->ResolveSeekByScanning(
          target, snap, [this](SeekPoint point) { resolved_ = point; }));
    }));
    Run(200);
  }

  demux::test::SyntheticSpec spec_;
  std::unique_ptr<ProgressiveSource> source_;
  std::vector<penumbra::MediaTime> keys_;
  std::optional<SeekPoint> resolved_;
  size_t samples_before_ = 0;
};

TEST_F(TransportStreamScanTest, ScansToTheLastKeyFrameBeforeTheTarget) {
  for (const size_t index : {size_t{3}, size_t{5}, size_t{8}}) {
    Scan(keys_[index] + penumbra::TimeDelta::FromMilliseconds(370),
         FastSeekSnap::kPrevious);
    ASSERT_TRUE(resolved_.has_value()) << index;
    EXPECT_EQ(resolved_->presentation_time, keys_[index]);
    EXPECT_EQ(resolved_->decode_time, keys_[index]);
  }
  EXPECT_FALSE(sink_->error.has_value());
}

TEST_F(TransportStreamScanTest, ScansToTheNearestKeyFrameOnEitherSide) {
  const int64_t gap = (keys_[5] - keys_[4]).InMicroseconds();
  Scan(keys_[4] + penumbra::TimeDelta::FromMicroseconds(gap / 4),
       FastSeekSnap::kNearest);
  ASSERT_TRUE(resolved_.has_value());
  EXPECT_EQ(resolved_->presentation_time, keys_[4]);
  Scan(keys_[4] + penumbra::TimeDelta::FromMicroseconds(gap * 3 / 4),
       FastSeekSnap::kNearest);
  ASSERT_TRUE(resolved_.has_value());
  EXPECT_EQ(resolved_->presentation_time, keys_[5]);
}

TEST_F(TransportStreamScanTest, ATargetOnAKeyFrameResolvesToThatKeyFrame) {
  for (const FastSeekSnap snap :
       {FastSeekSnap::kPrevious, FastSeekSnap::kNearest}) {
    Scan(keys_[6], snap);
    ASSERT_TRUE(resolved_.has_value());
    EXPECT_EQ(resolved_->presentation_time, keys_[6]);
  }
}

TEST_F(TransportStreamScanTest, ATargetAfterTheLastKeyFrameResolvesToIt) {
  const auto target = keys_.back() + penumbra::TimeDelta::FromMilliseconds(300);
  for (const FastSeekSnap snap :
       {FastSeekSnap::kPrevious, FastSeekSnap::kNearest}) {
    Scan(target, snap);
    ASSERT_TRUE(resolved_.has_value());
    EXPECT_EQ(resolved_->presentation_time, keys_.back());
  }
}

TEST_F(TransportStreamScanTest, ATargetAtTheStartResolvesToTheFirstKeyFrame) {
  Scan(keys_.front() + penumbra::TimeDelta::FromMilliseconds(100),
       FastSeekSnap::kPrevious);
  ASSERT_TRUE(resolved_.has_value());
  EXPECT_EQ(resolved_->presentation_time, keys_.front());
}

TEST_F(TransportStreamScanTest, OnlyNearestCanSnapForwardBeforeTheFirstKey) {
  const auto target = penumbra::MediaTime::Zero();
  ASSERT_GT(keys_.front(), target);
  Scan(target, FastSeekSnap::kPrevious);
  ASSERT_TRUE(resolved_.has_value());
  EXPECT_EQ(resolved_->presentation_time, target);
  Scan(target, FastSeekSnap::kNearest);
  ASSERT_TRUE(resolved_.has_value());
  EXPECT_EQ(resolved_->presentation_time, keys_.front());
}

TEST_F(TransportStreamScanTest, ScanningDeliversNoSamplesAndNoEndOfStream) {
  const size_t eos = sink_->eos;
  ASSERT_TRUE(runner_->PostTask([this] {
    EXPECT_TRUE(source_->ResolveSeekByScanning(
        keys_[7], FastSeekSnap::kPrevious,
        [this](SeekPoint point) { resolved_ = point; }));
    source_->RequestSamples(1, spec_.video_pid, 32);
  }));
  Run(200);
  ASSERT_TRUE(resolved_.has_value());
  ASSERT_TRUE(runner_->PostTask(
      [this] { source_->RequestSamples(1, spec_.video_pid, 32); }));
  Run(200);
  EXPECT_EQ(sink_->samples, samples_before_);
  EXPECT_EQ(sink_->eos, eos);
}

TEST_F(TransportStreamScanTest, AFailedProbeReadReportsASourceError) {
  source_data_->FailNext(absl::UnavailableError("test read failure"));
  Scan(keys_[4], FastSeekSnap::kPrevious);
  EXPECT_FALSE(resolved_.has_value());
  EXPECT_TRUE(sink_->error.has_value());
  EXPECT_TRUE(source_data_->Closed());
  EXPECT_EQ(sink_->samples, samples_before_);
}

TEST_F(TransportStreamScanTest, ASeekAfterAScanStillDeliversFromTheKeyFrame) {
  Scan(keys_[7] + penumbra::TimeDelta::FromMilliseconds(100),
       FastSeekSnap::kPrevious);
  ASSERT_TRUE(resolved_.has_value());
  sink_->first_sample.reset();
  const penumbra::MediaTime key = resolved_->decode_time;
  ASSERT_TRUE(runner_->PostTask([this, key] {
    source_->Seek(2, key);
    source_->RequestSamples(2, spec_.video_pid, 400);
  }));
  Run(200);
  ASSERT_FALSE(sink_->error.has_value());
  ASSERT_TRUE(sink_->first_sample.has_value());
  const auto pts =
      penumbra::ToMediaTime(sink_->first_sample->pts, penumbra::Rounding::kUp);
  ASSERT_TRUE(pts.has_value());
  EXPECT_LE(*pts, key);
  EXPECT_GE(sink_->samples, samples_before_ + 1);
  EXPECT_NE(sink_->first_sample->config_change, nullptr);
  EXPECT_EQ(sink_->unstated, 0U);
}

TEST_F(TransportStreamScanTest, ASeekCancelsAScanInFlight) {
  bool called = false;
  ASSERT_TRUE(runner_->PostTask([this, &called] {
    EXPECT_TRUE(source_->ResolveSeekByScanning(
        keys_[7], FastSeekSnap::kPrevious,
        [&called](SeekPoint) { called = true; }));
    source_->Seek(2, keys_[2]);
  }));
  Run(200);
  EXPECT_FALSE(called);
}

TEST_F(TransportStreamScanTest, ANewScanSupersedesTheEarlierOne) {
  bool first_called = false;
  std::optional<SeekPoint> second;
  ASSERT_TRUE(runner_->PostTask([this, &first_called, &second] {
    EXPECT_TRUE(source_->ResolveSeekByScanning(
        keys_[7], FastSeekSnap::kPrevious,
        [&first_called](SeekPoint) { first_called = true; }));
    EXPECT_TRUE(source_->ResolveSeekByScanning(
        keys_[4], FastSeekSnap::kPrevious,
        [&second](SeekPoint point) { second = point; }));
  }));
  Run(200);
  EXPECT_FALSE(first_called);
  ASSERT_TRUE(second.has_value());
  EXPECT_EQ(second->presentation_time, keys_[4]);
}

TEST_F(TransportStreamScanTest, ClosingTheSourceDropsAScanInFlight) {
  bool called = false;
  ASSERT_TRUE(runner_->PostTask([this, &called] {
    EXPECT_TRUE(source_->ResolveSeekByScanning(
        keys_[7], FastSeekSnap::kPrevious,
        [&called](SeekPoint) { called = true; }));
    source_->Close();
  }));
  Run(200);
  EXPECT_FALSE(called);
}

TEST_F(ProgressiveSeekResolutionTest, OnlyAScanningSeekMapIsScanned) {
  auto webm =
      OpenBytes(demux::test::BuildMkv(Webm({Video(), Opus()}, true)).bytes);
  ASSERT_NE(webm, nullptr);
  EXPECT_FALSE(webm->ResolveSeekByScanning(
      Millis(1500), FastSeekSnap::kPrevious, [](SeekPoint) {}));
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

TEST_F(ProgressiveSeekResolutionTest,
       ASelectedAudioTrackIsReadAgainUnderThePipelineTrack) {
  auto source = OpenBytes(TwoAudio());
  ASSERT_NE(source, nullptr);
  ASSERT_EQ(sink_->history[2].size(), 15U);

  EXPECT_TRUE(source->SelectAudioTrack("3"));
  EXPECT_EQ(source->SelectedAudioTrackId(), "3");
  ASSERT_TRUE(Restart(*source, 2, 1400));
  Request(*source, 2, 1000);

  ASSERT_FALSE(sink_->error.has_value());
  ASSERT_GT(sink_->history[2].size(), 15U);
  const std::vector<size_t> sizes = Sizes(sink_->history[2], 15);
  EXPECT_TRUE(
      std::ranges::all_of(sizes, [](size_t size) { return size == 50; }));
  const std::vector<int64_t> times = Times(sink_->history[2], 15);
  EXPECT_LE(times.front(), 1400);
  EXPECT_EQ(times.back(), 2793);
  EXPECT_TRUE(std::ranges::is_sorted(times));
  const penumbra::EncodedSample& joined = sink_->history[2][15];
  EXPECT_EQ(joined.track_id, 2U);
  ASSERT_NE(joined.config_change, nullptr);
  EXPECT_EQ(joined.config_change->track_id, 2U);
  EXPECT_EQ(sink_->history[1].size(), 15U);
}

TEST_F(ProgressiveSeekResolutionTest,
       ASwitchInTheMiddleOfReadingNeverRepeatsVideo) {
  auto source = OpenBytes(TwoAudio(), 0);
  ASSERT_NE(source, nullptr);
  Request(*source, 1, 6);
  Request(*source, 2, 6);
  const size_t audio_before = sink_->history[2].size();

  EXPECT_TRUE(source->SelectAudioTrack("3"));
  ASSERT_TRUE(Restart(*source, 2, 600));
  Request(*source, 1, 1000);
  Request(*source, 2, 1000);

  ASSERT_FALSE(sink_->error.has_value());
  const std::vector<int64_t> video = Times(sink_->history[1]);
  ASSERT_EQ(video.size(), 15U);
  EXPECT_EQ(std::ranges::adjacent_find(video, std::greater_equal<>{}),
            video.end());
  const std::vector<int64_t> audio = Times(sink_->history[2], audio_before);
  ASSERT_FALSE(audio.empty());
  EXPECT_LE(audio.front(), 600);
  EXPECT_EQ(audio.back(), 2793);
  EXPECT_GE(sink_->eos, 2U);
}

TEST_F(ProgressiveSeekResolutionTest, SwitchingBackPlaysTheFirstTrackAgain) {
  auto source = OpenBytes(TwoAudio());
  ASSERT_NE(source, nullptr);
  EXPECT_TRUE(source->SelectAudioTrack("3"));
  ASSERT_TRUE(Restart(*source, 2, 1000));
  Request(*source, 2, 1000);
  const size_t before = sink_->history[2].size();

  EXPECT_TRUE(source->SelectAudioTrack("2"));
  ASSERT_TRUE(Restart(*source, 2, 2000));
  Request(*source, 2, 1000);

  const std::vector<size_t> sizes = Sizes(sink_->history[2], before);
  ASSERT_FALSE(sizes.empty());
  EXPECT_TRUE(
      std::ranges::all_of(sizes, [](size_t size) { return size == 40; }));
  EXPECT_EQ(sink_->history[1].size(), 15U);
}

TEST_F(ProgressiveSeekResolutionTest,
       AnUnseekableSourceSwitchesFromWhereItHasRead) {
  auto source = OpenBytes(TwoAudio(), 0, false);
  ASSERT_NE(source, nullptr);
  Request(*source, 1, 5);
  Request(*source, 2, 5);
  const size_t before = sink_->history[2].size();

  EXPECT_TRUE(source->SelectAudioTrack("3"));
  EXPECT_FALSE(Restart(*source, 2, 600));
  Request(*source, 1, 1000);
  Request(*source, 2, 1000);

  ASSERT_FALSE(sink_->error.has_value());
  EXPECT_EQ(sink_->history[1].size(), 15U);
  const std::vector<int64_t> times = Times(sink_->history[2]);
  EXPECT_EQ(std::ranges::adjacent_find(times, std::greater_equal<>{}),
            times.end());
  EXPECT_EQ(times.back(), 2793);
  EXPECT_EQ(sink_->history[2].back().data.size(), 50U);
  EXPECT_GT(sink_->history[2].size(), before);
}

TEST_F(ProgressiveSeekResolutionTest,
       ASeekAfterASwitchStaysOnTheSelectedAudioTrack) {
  auto source = OpenBytes(TwoAudio());
  ASSERT_NE(source, nullptr);
  EXPECT_TRUE(source->SelectAudioTrack("3"));
  const size_t before = sink_->history[2].size();
  ASSERT_TRUE(
      runner_->PostTask([raw = source.get()] { raw->Seek(1, Millis(1000)); }));
  Run();
  Request(*source, 1, 1000);
  Request(*source, 2, 1000);

  const std::vector<size_t> sizes = Sizes(sink_->history[2], before);
  ASSERT_FALSE(sizes.empty());
  EXPECT_TRUE(
      std::ranges::all_of(sizes, [](size_t size) { return size == 50; }));
}

TEST_F(ProgressiveSeekResolutionTest, ATrackThePortCannotDecodeIsNotSelected) {
  auto source = OpenBytes(TwoAudio(demux::test::MkvTestCodec::kAc3), 0, true,
                          std::make_shared<const AnsweringCapabilities>(false));
  ASSERT_NE(source, nullptr);
  ASSERT_EQ(sink_->description->audio_tracks.size(), 2U);
  EXPECT_FALSE(source->SelectAudioTrack("3"));
  EXPECT_EQ(source->SelectedAudioTrackId(), "2");
}

TEST_F(ProgressiveSeekResolutionTest, ATrackThePortDecodesCanChangeCodec) {
  auto source = OpenBytes(TwoAudio(demux::test::MkvTestCodec::kAc3), 0, true,
                          std::make_shared<const AnsweringCapabilities>(true));
  ASSERT_NE(source, nullptr);
  EXPECT_TRUE(source->SelectAudioTrack("3"));
}

TEST_F(ProgressiveSeekResolutionTest,
       AnUnseekableSourceRefusesATrackThePortCannotChangeTo) {
  auto source = OpenBytes(TwoAudio(demux::test::MkvTestCodec::kAc3), 0, false,
                          std::make_shared<const AnsweringCapabilities>(true));
  ASSERT_NE(source, nullptr);
  EXPECT_FALSE(source->SelectAudioTrack("3"));
  EXPECT_EQ(source->SelectedAudioTrackId(), "2");
}

TEST_F(ProgressiveSeekResolutionTest,
       ATrackThatDiffersOnlyByLanguageKeepsTheConfiguration) {
  auto spec = TwoAudioWebm();
  spec.tracks[1].language = "eng";
  spec.tracks[2].language = "spa";
  auto source = OpenBytes(demux::test::BuildMkv(spec).bytes);
  ASSERT_NE(source, nullptr);
  ASSERT_NE(sink_->history[2][0].config_change, nullptr);
  const std::string first = sink_->history[2][0].config_change->language;
  ASSERT_EQ(first, "eng");

  EXPECT_TRUE(source->SelectAudioTrack("3"));
  ASSERT_TRUE(Restart(*source, 2, 1400));
  Request(*source, 2, 1000);

  ASSERT_GT(sink_->history[2].size(), 15U);
  ASSERT_NE(sink_->history[2][15].config_change, nullptr);
  EXPECT_EQ(sink_->history[2][15].config_change->language, first);
}

TEST_F(ProgressiveSeekResolutionTest, ASecondVideoTrackStartsOnItsOwnKeyFrame) {
  auto second = Video();
  second.number = 3;
  auto spec = Webm({Video(), Opus(), second}, true);
  size_t index = 0;
  for (demux::test::MkvClusterSpec& cluster : spec.clusters) {
    for (int16_t tick = 0; tick < 1000; tick += 200) {
      demux::test::MkvBlockSpec block;
      block.track = 3;
      block.relative_ticks = tick;
      block.key = tick == 600;
      block.frames = {demux::test::FrameBytes(3, index++, 70)};
      cluster.blocks.push_back(block);
    }
  }
  auto source = OpenBytes(demux::test::BuildMkv(spec).bytes);
  ASSERT_NE(source, nullptr);
  const size_t before = sink_->history[1].size();

  EXPECT_TRUE(source->SelectVideoTrack("3"));
  ASSERT_TRUE(Restart(*source, 1, 1000));
  Request(*source, 1, 1000);

  ASSERT_GT(sink_->history[1].size(), before);
  const penumbra::EncodedSample& joined = sink_->history[1][before];
  EXPECT_TRUE(joined.key_frame);
  EXPECT_EQ(joined.data.size(), 70U);
}

TEST_F(ProgressiveSeekResolutionTest,
       ASecondVideoTrackDoesNotRepeatAudioTimedInRoundedTicks) {
  auto audio = Opus();
  audio.codec = demux::test::MkvTestCodec::kAac;
  audio.codec_delay_ns = 0;
  audio.seek_pre_roll_ns = 0;
  audio.default_duration_ns = 21333333;
  auto second = Video();
  second.number = 3;
  demux::test::MkvFileSpec spec;
  spec.duration = 3000;
  spec.tracks = {Video(), audio, second};
  spec.cues = true;
  size_t frame = 0;
  for (uint64_t start = 0; start < 3000; start += 1000) {
    demux::test::MkvClusterSpec cluster;
    cluster.timestamp = start;
    for (int16_t tick = 0; tick < 1000; tick += 200) {
      for (const uint64_t number : {uint64_t{1}, uint64_t{3}}) {
        demux::test::MkvBlockSpec video;
        video.track = number;
        video.relative_ticks = tick;
        video.key = tick == 0;
        video.frames = {demux::test::FrameBytes(number, frame, 40)};
        cluster.blocks.push_back(video);
      }
      while ((frame * 64 + 1) / 3 < start + static_cast<uint64_t>(tick) + 200) {
        demux::test::MkvBlockSpec block;
        block.track = 2;
        block.relative_ticks =
            static_cast<int16_t>(((frame * 64 + 1) / 3) - start);
        block.frames = {demux::test::FrameBytes(2, frame, 100 + frame)};
        cluster.blocks.push_back(block);
        ++frame;
      }
    }
    spec.clusters.push_back(cluster);
  }
  auto source = OpenBytes(demux::test::BuildMkv(spec).bytes);
  ASSERT_NE(source, nullptr);
  Request(*source, 2, 140);
  Request(*source, 1, 8);

  EXPECT_TRUE(source->SelectVideoTrack("3"));
  ASSERT_TRUE(Restart(*source, 1, 2600));
  Request(*source, 1, 1000);
  Request(*source, 2, 1000);

  ASSERT_FALSE(sink_->error.has_value());
  const std::vector<size_t> sizes = Sizes(sink_->history[2]);
  EXPECT_EQ(sizes.size(), frame);
  EXPECT_EQ(std::ranges::adjacent_find(sizes, std::greater_equal<>{}),
            sizes.end());
}

TEST_F(ProgressiveSeekResolutionTest,
       ASourceWithNoSeekIndexRefusesATrackThePortCannotChangeTo) {
  demux::test::TsWriter writer;
  std::vector<demux::test::Bytes> packets = writer.Pat({{1, 0x100}});
  const auto append = [&packets](const std::vector<demux::test::Bytes>& more) {
    packets.insert(packets.end(), more.begin(), more.end());
  };
  append(writer.Pmt(0x100, 1, 0x101,
                    {{.stream_type = 0x1B, .pid = 0x101, .descriptors = {}},
                     {.stream_type = 0x0F, .pid = 0x102, .descriptors = {}},
                     {.stream_type = 0x81, .pid = 0x104, .descriptors = {}}}));
  demux::test::PesOptions video;
  demux::test::PesOptions audio;
  audio.stream_id = 0xC0;
  for (uint64_t frame = 0; frame < 50; ++frame) {
    video.pts = 900000 + (frame * 3600);
    audio.pts = video.pts;
    append(writer.Pes(0x101, demux::test::H264AccessUnit(frame % 25 == 0, 200),
                      video));
    append(writer.Pes(0x102, demux::test::AdtsFrames(2, 40), audio));
    append(writer.Pes(0x104, demux::test::Ac3Frames(1), audio));
  }
  source_data_ = std::make_shared<source::test::FakeDataSource>(
      demux::test::Flatten(packets), true, false, runner_);
  auto created = ProgressiveSource::Create(
      source_data_, runner_, redactor_, {}, {}, nullptr, nullptr,
      std::make_shared<const AnsweringCapabilities>(true));
  ASSERT_TRUE(created.ok());
  auto source = std::move(*created);
  sink_ = std::make_shared<RecordingSink>();
  ASSERT_TRUE(
      runner_->PostTask([raw = source.get(), this] { raw->Open(sink_); }));
  Run();
  ASSERT_TRUE(sink_->description.has_value());
  ASSERT_EQ(sink_->description->audio_tracks.size(), 2U);
  for (const penumbra::StreamConfig& stream : sink_->description->streams) {
    Request(*source, stream.info.track_id, 8);
  }
  const std::string other = sink_->description->audio_tracks[1].id;
  const std::string first = source->SelectedAudioTrackId();

  EXPECT_FALSE(source->SelectAudioTrack(other));
  EXPECT_EQ(source->SelectedAudioTrackId(), first);
  EXPECT_FALSE(sink_->error.has_value());
}

TEST_F(ProgressiveSeekResolutionTest, AnUnknownTrackOrTicketIsRefused) {
  auto source = OpenBytes(TwoAudio());
  ASSERT_NE(source, nullptr);
  EXPECT_FALSE(source->SelectAudioTrack("1"));
  EXPECT_FALSE(source->SelectAudioTrack("9"));
  EXPECT_FALSE(source->SelectAudioTrack(""));
  EXPECT_FALSE(source->SelectVideoTrack("3"));
  EXPECT_FALSE(Restart(*source, 2, 1000, 2));
  EXPECT_FALSE(Restart(*source, 3, 1000));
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

TEST_F(ProgressiveSeekResolutionTest,
       EverySampleAfterASeekStatesTheConfigurationInEffect) {
  auto source =
      OpenBytes(demux::test::BuildMkv(Webm({Video(), Opus()}, true)).bytes);
  ASSERT_NE(source, nullptr);
  ASSERT_GT(sink_->samples, 0U);
  ASSERT_EQ(sink_->unstated, 0U);

  sink_->samples = 0;
  sink_->first_sample.reset();
  ASSERT_TRUE(runner_->PostTask([raw = source.get(), sink = sink_] {
    raw->Seek(2, Millis(2000));
    for (const penumbra::StreamConfig& stream : sink->description->streams) {
      raw->RequestSamples(2, stream.info.track_id, 1000);
    }
  }));
  Run(200);
  ASSERT_TRUE(runner_->PostTask([raw = source.get()] { raw->Close(); }));
  Run();

  ASSERT_FALSE(sink_->error.has_value());
  ASSERT_GT(sink_->samples, 0U);
  EXPECT_EQ(sink_->unstated, 0U);
  ASSERT_TRUE(sink_->first_sample.has_value());
  const auto& first = *sink_->first_sample;
  ASSERT_NE(first.config_change, nullptr);
  EXPECT_EQ(first.config_change->track_id, first.track_id);
  EXPECT_NE(first.config_change->codec, penumbra::CodecId::kUnknown);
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
  penumbra::test::FakePort& Port() { return port_; }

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

  void PlayAndCount(std::string name, int video_count, int audio_count,
                    bool seekable = true);

  std::shared_ptr<penumbra::ControlTaskRunner> control_;
  ProgressivePortFactory factory_;
  std::unique_ptr<PlaybackStateMachine> machine_;
};

void ProgressivePlaybackTest::PlayAndCount(std::string name, int video_count,
                                           int audio_count, bool seekable) {
  const auto bytes = Fixture(std::move(name));
  ASSERT_FALSE(bytes.empty());
  source_data_ = std::make_shared<source::test::FakeDataSource>(
      bytes, seekable, seekable, runner_);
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

class ProgressiveSwitchTest : public ProgressiveSeekResolutionTest {
 protected:
  ProgressiveSwitchTest()
      : control_(std::make_shared<penumbra::test::RunnerAdapter>(runner_)),
        factory_(control_) {}

  void TearDown() override {
    OnControl([this] { machine_.reset(); });
    environment_.RunUntilIdle();
  }

  template <typename Task>
  void OnControl(Task task) {
    EXPECT_TRUE(control_->PostTask(std::move(task), absl::ZeroDuration()).ok());
  }

  void Load(std::vector<uint8_t> bytes) {
    source_data_ = std::make_shared<source::test::FakeDataSource>(
        std::move(bytes), true, true, runner_);
    auto created = ProgressiveSource::Create(source_data_, runner_, redactor_);
    ASSERT_TRUE(created.ok());
    auto source = std::move(*created);
    OnControl([this, &source] {
      machine_ = std::make_unique<PlaybackStateMachine>(
          factory_, control_, PlaybackStateMachine::Config{});
      machine_->SetPreload(player::Preload::kAuto);
      machine_->Load([&source] { return std::move(source); });
    });
    Run();
    ASSERT_NE(factory_.Player(), nullptr);
  }

  void Feed(size_t passes) {
    for (size_t pass = 0; pass < passes; ++pass) {
      for (const uint32_t track_id : {1U, 2U}) {
        OnControl([this, track_id] {
          factory_.Player()->RequestData(track_id, 4).IgnoreError();
        });
      }
      OnControl([this] { EXPECT_FALSE(machine_->GetError().has_value()); });
      Run();
    }
  }

  std::vector<penumbra::EncodedSample> Written(uint32_t track_id) {
    std::vector<penumbra::EncodedSample> written;
    for (const penumbra::EncodedSample& sample : factory_.Player()->Samples()) {
      if (sample.track_id == track_id) {
        written.push_back(sample);
      }
    }
    return written;
  }

  bool Select(const std::string& id) {
    bool selected = false;
    OnControl(
        [this, &selected, id] { selected = machine_->SelectAudioTrack(id); });
    Run();
    return selected;
  }

  std::shared_ptr<penumbra::ControlTaskRunner> control_;
  ProgressivePortFactory factory_;
  std::unique_ptr<PlaybackStateMachine> machine_;
};

TEST_F(ProgressiveSwitchTest, TheNewAudioTrackReplacesWhatThePortHasNotPlayed) {
  factory_.Port().SetTruncationGuard(
      penumbra::TimeDelta::FromMilliseconds(300));
  Load(TwoAudio());
  Feed(3);
  ASSERT_GT(Written(2).size(), 4U);
  const size_t video = Written(1).size();

  ASSERT_TRUE(Select("3"));
  OnControl([this] { EXPECT_EQ(machine_->SelectedAudioTrackId(), "3"); });
  Feed(10);

  const std::vector<penumbra::EncodedSample> audio = Written(2);
  const std::vector<int64_t> times = Times(audio);
  ASSERT_EQ(times.size(), 15U);
  EXPECT_EQ(std::ranges::adjacent_find(times, std::greater_equal<>{}),
            times.end());
  EXPECT_EQ(audio.front().data.size(), 40U);
  EXPECT_EQ(audio[2].data.size(), 50U);
  EXPECT_EQ(audio.back().data.size(), 50U);
  EXPECT_GT(Written(1).size(), video - 1);
  const std::vector<int64_t> video_times = Times(Written(1));
  EXPECT_EQ(video_times.size(), 15U);
  EXPECT_EQ(std::ranges::adjacent_find(video_times, std::greater_equal<>{}),
            video_times.end());
  EXPECT_EQ(factory_.Player()->Truncations().size(), 1U);
}

TEST_F(ProgressiveSwitchTest, ASwitchThatCannotSpliceIsHeardAfterASeek) {
  Load(TwoAudio());
  Feed(8);
  ASSERT_EQ(Written(2).size(), 15U);
  ASSERT_TRUE(Select("3"));

  OnControl([this] {
    EXPECT_TRUE(machine_->Seek(penumbra::MediaTime::Zero()).ok());
  });
  Run();
  Feed(8);

  const std::vector<penumbra::EncodedSample> written = Written(2);
  ASSERT_FALSE(written.empty());
  const std::vector<size_t> sizes = Sizes(written);
  EXPECT_TRUE(
      std::ranges::all_of(sizes, [](size_t size) { return size == 50; }));
}

TEST_F(ProgressiveSwitchTest,
       APortThatCannotChangeCodecIsRebuiltWithTheNewOne) {
  factory_.Port().SetRejectsCodecChange(true);
  Load(TwoAudio(demux::test::MkvTestCodec::kAc3));
  Feed(2);
  const std::vector<penumbra::EncodedSample> first = Written(2);
  ASSERT_FALSE(first.empty());
  EXPECT_EQ(first.front().data.size(), 40U);

  ASSERT_TRUE(Select("3"));
  Feed(12);

  std::vector<penumbra::StreamConfig> streams;
  OnControl([this, &streams] {
    EXPECT_FALSE(machine_->GetError().has_value());
    streams = machine_->GetSourceDescription().streams;
  });
  Run();
  const auto audio = std::ranges::find_if(streams, [](const auto& stream) {
    return stream.info.type() == penumbra::StreamType::kAudio;
  });
  ASSERT_NE(audio, streams.end());
  EXPECT_EQ(audio->info.codec, penumbra::CodecId::kAc3);
  EXPECT_EQ(audio->info.track_id, 2U);
  const std::vector<penumbra::EncodedSample> written = Written(2);
  ASSERT_FALSE(written.empty());
  EXPECT_TRUE(std::ranges::all_of(
      written, [](const auto& sample) { return sample.data.size() == 50; }));
}

TEST_F(ProgressivePlaybackTest, AShortSourceWarnsAndNeverStalls) {
  std::vector<uint8_t> bytes = Fixture("progressive_faststart.mp4");
  ASSERT_FALSE(bytes.empty());
  bytes.resize(bytes.size() / 2);
  source_data_ = std::make_shared<source::test::FakeDataSource>(
      std::move(bytes), true, true, runner_);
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
  bool warned = false;
  for (size_t i = 0; i < 200; ++i) {
    ASSERT_NE(factory_.Player(), nullptr);
    ASSERT_TRUE(control_
                    ->PostTask(
                        [this] {
                          for (const auto& stream :
                               machine_->GetSourceDescription().streams) {
                            static_cast<void>(factory_.Player()->RequestData(
                                stream.info.track_id, 16));
                          }
                        },
                        absl::ZeroDuration())
                    .ok());
    Run();
    for (const QueueEntry& entry : machine_->Events().Drain()) {
      const auto* event = std::get_if<MediaEvent>(&entry);
      warned = warned ||
               (event != nullptr && event->type == MediaEventType::kWarning &&
                event->detail.has_value() &&
                event->detail->code == base::ErrorCode::kMediaCorrupt);
    }
  }
  EXPECT_TRUE(warned);
  EXPECT_FALSE(machine_->GetError().has_value());
  EXPECT_EQ(machine_->GetNetworkState(), NetworkState::kIdle);
  EXPECT_FALSE(factory_.Player()->Samples().empty());
}

TEST_F(ProgressivePlaybackTest, DeliversEveryFaststartSampleToPort) {
  PlayAndCount("progressive_faststart.mp4", 50, 88);
}

TEST_F(ProgressivePlaybackTest,
       AnUnindexedFragmentedFileGainsADurationAndSeeksBackToTheStart) {
  PlayAndCount("abr_baseline_160x90.mp4", 200, 0);
  ASSERT_TRUE(control_
                  ->PostTask(
                      [this] {
                        EXPECT_EQ(machine_->GetDuration(),
                                  penumbra::MediaTime::FromMilliseconds(8000));
                        EXPECT_TRUE(
                            machine_->Seek(penumbra::MediaTime::Zero()).ok());
                      },
                      absl::ZeroDuration())
                  .ok());
  Run();
  EXPECT_FALSE(machine_->GetError().has_value());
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

TEST_F(ProgressivePlaybackTest, DeliversEveryFlvSampleToPort) {
  PlayAndCount("h264_aac.flv", 10, 48);
}

TEST_F(ProgressivePlaybackTest,
       DeliversEveryFlvSampleFromAStreamThatCannotSeek) {
  PlayAndCount("h264_aac.flv", 10, 48, false);
}

}
}
