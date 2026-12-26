#include "penumbra/desktop/ffmpeg_decoder.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <ios>
#include <iterator>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "penumbra/desktop/decode_session.h"
#include "penumbra/desktop/decode_test_util.h"
#include "penumbra/desktop/decoder_config.h"
#include "penumbra/desktop/decoder_probe.h"
#include "penumbra/desktop/desktop_component_factory.h"
#include "penumbra/desktop/worker_decoder.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/decoder_types.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/encryption_info.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra/interface/stream_info.h"
#include "test_support.h"
#include "umbra/codec/avc.h"
#include "umbra/codec/flac.h"
#include "umbra/codec/hevc.h"
#include "umbra/codec/nal_unit.h"
#include "umbra/demux/ts_demuxer.h"

extern "C" {
#include "libavcodec/codec.h"
#include "libavcodec/codec_id.h"
#include "libavutil/log.h"
}

namespace penumbra::desktop {
namespace {

using decode_test::ClipStream;
using decode_test::ConfigOf;
using decode_test::DecodeOutput;
using decode_test::Digests;
using decode_test::EventCollector;
using decode_test::Load;
using decode_test::Session;
using ::testing::HasSubstr;
using ::testing::IsEmpty;

class BlockingDrainDecoder final : public WorkerDecoder {
 public:
  explicit BlockingDrainDecoder(std::shared_ptr<DecoderCallbacks> callbacks)
      : WorkerDecoder(StreamInfo{}, 1, std::move(callbacks), 1) {
    Start();
  }

  BlockingDrainDecoder(const BlockingDrainDecoder&) = delete;
  BlockingDrainDecoder& operator=(const BlockingDrainDecoder&) = delete;

  ~BlockingDrainDecoder() override {
    ReleaseDrain();
    (void)Stop();
  }

  bool WaitForDrain() {
    std::unique_lock lock(mutex_);
    return condition_.wait_for(lock, std::chrono::seconds(5),
                               [this] { return draining_; });
  }

  void ReleaseDrain() {
    const std::scoped_lock lock(mutex_);
    released_ = true;
    condition_.notify_all();
  }

 private:
  absl::Status Decode([[maybe_unused]] const EncodedSample& sample) override {
    return absl::OkStatus();
  }

  absl::Status Drain() override {
    std::unique_lock lock(mutex_);
    draining_ = true;
    condition_.notify_all();
    condition_.wait(lock, [this] { return released_; });
    return absl::OkStatus();
  }

  void Reset() override {}

  absl::Status CheckConfigChange(
      [[maybe_unused]] const StreamInfo& from,
      [[maybe_unused]] const StreamInfo& to) const override {
    return absl::OkStatus();
  }

  std::mutex mutex_;
  std::condition_variable condition_;
  bool draining_ = false;
  bool released_ = false;
};

class GatedDecodeDecoder final : public WorkerDecoder {
 public:
  explicit GatedDecodeDecoder(std::shared_ptr<DecoderCallbacks> callbacks)
      : WorkerDecoder(StreamInfo{}, 1, std::move(callbacks), 2) {
    Start();
  }

  GatedDecodeDecoder(const GatedDecodeDecoder&) = delete;
  GatedDecodeDecoder& operator=(const GatedDecodeDecoder&) = delete;

  ~GatedDecodeDecoder() override {
    ReleaseDecode();
    (void)Stop();
  }

  bool WaitForDecode() {
    std::unique_lock lock(mutex_);
    return condition_.wait_for(lock, std::chrono::seconds(5),
                               [this] { return decoding_; });
  }

  void ReleaseDecode() {
    const std::scoped_lock lock(mutex_);
    released_ = true;
    condition_.notify_all();
  }

 private:
  absl::Status Decode([[maybe_unused]] const EncodedSample& sample) override {
    std::unique_lock lock(mutex_);
    decoding_ = true;
    condition_.notify_all();
    condition_.wait(lock, [this] { return released_; });
    return absl::OkStatus();
  }

  absl::Status Drain() override { return absl::OkStatus(); }

  void Reset() override {}

  absl::Status CheckConfigChange(
      [[maybe_unused]] const StreamInfo& from,
      [[maybe_unused]] const StreamInfo& to) const override {
    return absl::OkStatus();
  }

  std::mutex mutex_;
  std::condition_variable condition_;
  bool decoding_ = false;
  bool released_ = false;
};

bool NextIsGrant(EventCollector& events, SeekTicket ticket) {
  const auto event = events.Next(std::chrono::seconds(5));
  return event.has_value() && event->ticket == ticket &&
         std::holds_alternative<NeedsData>(event->detail);
}

bool NextIsEndOfStream(EventCollector& events, SeekTicket ticket) {
  const auto event = events.Next(std::chrono::seconds(5));
  if (!event.has_value() || event->ticket != ticket) {
    return false;
  }
  const auto* state = std::get_if<StateChanged>(&event->detail);
  return state != nullptr && state->state == PlayerState::kEndOfStream;
}

TEST(WorkerDecoderTest, RejectsAWriteOnceTheGrantIsConsumed) {
  auto events = std::make_shared<EventCollector>();
  GatedDecodeDecoder decoder(events);
  ASSERT_TRUE(NextIsGrant(*events, 1));
  const std::vector<EncodedSample> samples(2);
  ASSERT_TRUE(decoder.WriteSamples(1, samples).ok());
  ASSERT_TRUE(decoder.WaitForDecode());
  EXPECT_EQ(decoder.WriteSamples(1, std::span(samples).first(1)).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(decoder.EndOfStream(1).code(),
            absl::StatusCode::kFailedPrecondition);
  decoder.ReleaseDecode();
  ASSERT_TRUE(NextIsGrant(*events, 1));
  EXPECT_TRUE(decoder.WriteSamples(1, std::span(samples).first(1)).ok());
}

TEST(WorkerDecoderTest, FlushDuringDrainDoesNotSuppressNewEndOfStream) {
  auto events = std::make_shared<EventCollector>();
  BlockingDrainDecoder decoder(events);
  ASSERT_TRUE(NextIsGrant(*events, 1));
  ASSERT_TRUE(decoder.EndOfStream(1).ok());
  ASSERT_TRUE(decoder.WaitForDrain());

  absl::Status flush_status;
  std::thread flush([&] { flush_status = decoder.Flush(2); });
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(5);
  absl::Status probe;
  do {
    probe = decoder.EndOfStream(2);
    if (probe.code() != absl::StatusCode::kInvalidArgument) {
      break;
    }
    std::this_thread::yield();
  } while (std::chrono::steady_clock::now() < deadline);
  decoder.ReleaseDrain();
  flush.join();
  ASSERT_EQ(probe.code(), absl::StatusCode::kFailedPrecondition);
  ASSERT_TRUE(flush_status.ok());

  ASSERT_TRUE(NextIsEndOfStream(*events, 1));
  ASSERT_TRUE(NextIsGrant(*events, 2));
  ASSERT_TRUE(decoder.EndOfStream(2).ok());
  EXPECT_TRUE(NextIsEndOfStream(*events, 2));
}

bool SilenceFfmpegLogs() {
  av_log_set_level(AV_LOG_QUIET);
  return true;
}

[[maybe_unused]] const bool kLogsSilenced = SilenceFfmpegLogs();

struct VideoFixture {
  std::string_view file;
  std::string_view decoder;
  PixelFormat format;
};

const std::array<VideoFixture, 7> kVideoFixtures = {{
    {.file = "h264_high_bframes.mp4",
     .decoder = "ffmpeg.h264",
     .format = PixelFormat::kI420},
    {.file = "h264_baseline.h264",
     .decoder = "ffmpeg.h264",
     .format = PixelFormat::kI420},
    {.file = "hevc_main_bframes.mp4",
     .decoder = "ffmpeg.hevc",
     .format = PixelFormat::kI420},
    {.file = "hevc_main10_bframes.mp4",
     .decoder = "ffmpeg.hevc",
     .format = PixelFormat::kI010},
    {.file = "vp9_profile0.webm",
     .decoder = "ffmpeg.vp9",
     .format = PixelFormat::kI420},
    {.file = "vp8_vorbis.webm",
     .decoder = "ffmpeg.vp8",
     .format = PixelFormat::kI420},
    {.file = "vp9_profile2.webm",
     .decoder = "ffmpeg.vp9",
     .format = PixelFormat::kI010},
}};

struct AudioFixture {
  std::string_view file;
  std::string_view decoder;
};

const std::array<AudioFixture, 8> kAudioFixtures = {{
    {.file = "aac_lc.m4a", .decoder = "ffmpeg.aac"},
    {.file = "opus.ogg", .decoder = "ffmpeg.opus"},
    {.file = "vp8_vorbis.webm", .decoder = "ffmpeg.vorbis"},
    {.file = "mp3.mp3", .decoder = "ffmpeg.mp3float"},
    {.file = "ac3.ac3", .decoder = "ffmpeg.ac3"},
    {.file = "eac3.eac3", .decoder = "ffmpeg.eac3"},
    {.file = "flac.flac", .decoder = "ffmpeg.flac"},
    {.file = "alac.m4a", .decoder = "ffmpeg.alac"},
}};

DesktopDecoderOptions Threads(int32_t threads) {
  DesktopDecoderOptions options;
  options.video_threads = threads;
  return options;
}

int64_t TotalSamples(const std::vector<DecodedAudioBuffer>& audio) {
  int64_t total = 0;
  for (const auto& buffer : audio) {
    total += buffer.frame_count;
  }
  return total;
}

std::string FixtureName(std::string_view file) {
  std::string name(file);
  std::ranges::replace(name, '.', '_');
  return name;
}

void ExpectTickets(const DecodeOutput& output, SeekTicket ticket) {
  for (const SeekTicket seen : output.frame_tickets) {
    EXPECT_EQ(seen, ticket);
  }
}

std::vector<std::string> NamesOf(const std::vector<DecoderCandidate>& list) {
  std::vector<std::string> names;
  names.reserve(list.size());
  for (const DecoderCandidate& candidate : list) {
    names.push_back(candidate.name);
  }
  return names;
}

TEST(FactoryTest, ListsTheBundledSoftwareCandidatesForEachStreamType) {
  const DesktopComponentFactory factory;
  const auto video = factory.GetDecoderCandidates(StreamType::kVideo);
  ASSERT_TRUE(video.ok());
  for (const DecoderCandidate& candidate : *video) {
    EXPECT_EQ(candidate.kind, DecoderKind::kBundledSoftware);
    EXPECT_EQ(candidate.output, DecoderOutput::kCpuBuffer);
    EXPECT_FALSE(candidate.secure);
    EXPECT_EQ(candidate.codecs.size(), 1U);
    EXPECT_EQ(candidate.max_width, 0);
  }
  EXPECT_THAT(NamesOf(*video), ::testing::IsSupersetOf(
                                   {"ffmpeg.h264", "ffmpeg.hevc", "ffmpeg.vp9",
                                    "ffmpeg.vp8", "ffmpeg.theora"}));
  const auto audio = factory.GetDecoderCandidates(StreamType::kAudio);
  ASSERT_TRUE(audio.ok());
  EXPECT_THAT(NamesOf(*audio),
              ::testing::UnorderedElementsAre(
                  "ffmpeg.aac", "ffmpeg.opus", "ffmpeg.mp3float", "ffmpeg.ac3",
                  "ffmpeg.eac3", "ffmpeg.flac", "ffmpeg.vorbis", "ffmpeg.pcm",
                  "ffmpeg.alac"));
  const auto text = factory.GetDecoderCandidates(StreamType::kText);
  ASSERT_TRUE(text.ok());
  EXPECT_THAT(*text, IsEmpty());
}

class MissingDecoderProbe final : public DecoderProbe {
 public:
  [[nodiscard]] absl::StatusOr<bool> IsCompiledIn(
      std::string_view decoder_name) const override {
    return decoder_name != "hevc";
  }
};

TEST(FactoryTest, OmitsDecodersThatAreNotCompiledIn) {
  const DesktopComponentFactory factory(
      {}, std::make_shared<MissingDecoderProbe>());
  const auto video = factory.GetDecoderCandidates(StreamType::kVideo);
  ASSERT_TRUE(video.ok());
  EXPECT_THAT(NamesOf(*video),
              ::testing::Not(::testing::Contains("ffmpeg.hevc")));
}

TEST(FactoryTest, RejectsUnknownCandidatesAndMismatchedCodecs) {
  const ClipStream stream = Load("h264_high_bframes.mp4", StreamType::kVideo);
  DesktopComponentFactory factory;
  const auto events = std::make_shared<EventCollector>();
  DecoderCandidate unknown;
  unknown.name = "ffmpeg.unknown";
  EXPECT_EQ(factory.CreateDecoder(unknown, ConfigOf(stream), 1, events)
                .status()
                .code(),
            absl::StatusCode::kNotFound);
  const DecoderCandidate hevc =
      decode_test::FindCandidate(factory, StreamType::kVideo, "ffmpeg.hevc");
  EXPECT_EQ(
      factory.CreateDecoder(hevc, ConfigOf(stream), 1, events).status().code(),
      absl::StatusCode::kInvalidArgument);
  const DecoderCandidate h264 =
      decode_test::FindCandidate(factory, StreamType::kVideo, "ffmpeg.h264");
  EXPECT_EQ(
      factory.CreateDecoder(h264, ConfigOf(stream), 1, nullptr).status().code(),
      absl::StatusCode::kInvalidArgument);
  StreamConfig protected_stream = ConfigOf(stream);
  protected_stream.encryption_scheme = EncryptionScheme::kCenc;
  EXPECT_EQ(
      factory.CreateDecoder(h264, protected_stream, 1, events).status().code(),
      absl::StatusCode::kFailedPrecondition);
}

TEST(FactoryTest, ValidatesTheThreadCount) {
  const ClipStream stream = Load("h264_high_bframes.mp4", StreamType::kVideo);
  for (const int32_t threads : {-1, 65}) {
    const Session session("ffmpeg.h264", stream, Threads(threads));
    EXPECT_EQ(session.Status().code(), absl::StatusCode::kInvalidArgument)
        << threads;
  }
  for (const int32_t threads : {0, 1, 64}) {
    const Session session("ffmpeg.h264", stream, Threads(threads));
    EXPECT_TRUE(session.Status().ok()) << threads << session.Status();
  }
}

TEST(FactoryTest, HasNoSinksYet) {
  DesktopComponentFactory factory;
  EXPECT_EQ(factory.CreateVideoSink(OutputMode::kTexture).status().code(),
            absl::StatusCode::kUnimplemented);
  EXPECT_EQ(factory.CreateAudioSink().status().code(),
            absl::StatusCode::kUnimplemented);
}

class VideoDecodeTest : public ::testing::TestWithParam<VideoFixture> {};

TEST_P(VideoDecodeTest, MatchesTheFramemd5ReferenceForAnyThreadCount) {
  const VideoFixture fixture = GetParam();
  const ClipStream stream = Load(fixture.file, StreamType::kVideo);
  const std::vector<std::string> expected =
      decode_test::ReadFrameMd5(absl::StrCat(fixture.file, ".framemd5"));
  ASSERT_FALSE(expected.empty());
  for (const int32_t threads : {1, 0, 4}) {
    const Session session(fixture.decoder, stream, Threads(threads));
    ASSERT_TRUE(session.Status().ok()) << session.Status();
    const DecodeOutput output = session.Run(stream.samples);
    EXPECT_FALSE(output.timed_out) << threads;
    EXPECT_TRUE(output.end_of_stream) << threads;
    EXPECT_THAT(output.errors, IsEmpty()) << threads;
    EXPECT_EQ(Digests(output.video), expected) << "threads " << threads;
    for (const DecodedVideoFrame& frame : output.video) {
      EXPECT_EQ(frame.format, fixture.format);
      EXPECT_EQ(frame.width, 160);
      EXPECT_EQ(frame.height, 96);
    }
  }
}

constexpr int64_t kClipPixels = int64_t{160} * 96;

constexpr std::array<uint8_t, 36> kHugeH264 = {
    0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0xC0, 0x3E, 0xD8, 0x46, 0x00, 0xFD,
    0xC0, 0x1F, 0xBE, 0x40, 0x00, 0x00, 0x00, 0x01, 0x68, 0xCE, 0x38, 0x80,
    0x00, 0x00, 0x00, 0x01, 0x61, 0x9A, 0xE2, 0x00, 0x00, 0x3E, 0xE1, 0x4A};

constexpr std::array<uint8_t, 94> kHugeHevc = {
    0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0x0C, 0x01, 0xFF, 0xFF, 0x01, 0x60,
    0x00, 0x00, 0x03, 0x00, 0xB0, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00,
    0xBA, 0xF0, 0x24, 0x00, 0x00, 0x00, 0x01, 0x42, 0x01, 0x01, 0x01, 0x60,
    0x00, 0x00, 0x03, 0x00, 0xB0, 0x00, 0x00, 0x03, 0x00, 0x00, 0x03, 0x00,
    0xBA, 0xA0, 0x00, 0x7E, 0xF2, 0x00, 0x0F, 0xDE, 0x5F, 0xEA, 0xF2, 0x82,
    0x00, 0x00, 0x00, 0x01, 0x44, 0x01, 0xC0, 0x71, 0x80, 0x12, 0x00, 0x00,
    0x00, 0x01, 0x26, 0x01, 0xAF, 0xC0, 0x9A, 0x3C, 0x5E, 0x7F, 0x1B, 0x2D,
    0x4C, 0x6E, 0x7E, 0x5D, 0x3C, 0x1B, 0x9A, 0x8F, 0x6E, 0x4D};

constexpr std::array<uint8_t, 92> kWideStripH264 = {
    0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0x00, 0x3E, 0xDA, 0x01, 0x03, 0x90,
    0x00, 0x00, 0x00, 0x01, 0x68, 0xCE, 0x3C, 0x80, 0x00, 0x00, 0x00, 0x01,
    0x65, 0x88, 0x84, 0xA2, 0x72, 0x72, 0x72, 0x72, 0x72, 0x72, 0x72, 0x72,
    0x72, 0x72, 0x72, 0x72, 0x72, 0x72, 0x72, 0x72, 0x72, 0x72, 0x72, 0x72,
    0x72, 0x72, 0x72, 0x72, 0x72, 0x72, 0x72, 0x72, 0x72, 0x72, 0x72, 0x72,
    0x72, 0x72, 0x72, 0x72, 0x72, 0x72, 0x72, 0x72, 0x72, 0x72, 0x72, 0x72,
    0x72, 0x72, 0x72, 0x72, 0x72, 0x72, 0x72, 0x72, 0x72, 0x72, 0x72, 0x72,
    0x72, 0x72, 0x72, 0x72, 0x72, 0x72, 0x72, 0x78};
constexpr int32_t kWideStripWidth = 1024;
constexpr int32_t kWideStripHeight = 16;
constexpr int64_t kWideStripPixels =
    int64_t{kWideStripWidth} * kWideStripHeight;
constexpr int64_t kWideStripLimit =
    int64_t{kWideStripWidth} * kWideStripWidth / 8;

ClipStream AnnexBStream(CodecId codec, std::span<const uint8_t> access_unit) {
  ClipStream stream;
  stream.info.track_id = 1;
  stream.info.codec = codec;
  stream.info.nal_unit_framing = NalUnitFraming::kAnnexB;
  stream.info.time_base = Rational::Of(1, 90000);
  VideoInfo video;
  video.coded_width = 16;
  video.coded_height = 16;
  video.display_width = 16;
  video.display_height = 16;
  video.frame_rate = Rational::Of(30, 1);
  stream.info.format = video;
  EncodedSample sample{};
  sample.track_id = 1;
  sample.key_frame = true;
  sample.data = SharedBytes::Copy(
      std::vector<uint8_t>(access_unit.begin(), access_unit.end()));
  stream.samples.push_back(std::move(sample));
  return stream;
}

absl::StatusOr<DecodeOutput> DecodeWithPixelLimit(
    const ClipStream& stream, int64_t limit,
    AVCodecID codec_id = AV_CODEC_ID_H264) {
  const AVCodec* codec = avcodec_find_decoder(codec_id);
  if (codec == nullptr) {
    return absl::NotFoundError("the decoder is not built");
  }
  FfmpegDecoderOptions options;
  options.video_threads = 1;
  options.max_video_pixels = limit;
  auto events = std::make_shared<EventCollector>();
  auto created =
      FfmpegDecoder::Create(*codec, ConfigOf(stream), 1, events, options);
  if (!created.ok()) {
    return created.status();
  }
  DecodeOutput output = decode_test::RunDecode({.decoder = created->get(),
                                                .events = events.get(),
                                                .ticket = 1,
                                                .samples = stream.samples,
                                                .end_stream = true,
                                                .stop_after_writes = 0});
  EXPECT_TRUE((*created)->Stop().ok());
  return output;
}

struct PixelLimitFixture {
  std::string_view file;
  AVCodecID codec;
  bool configured;
};

const std::array<PixelLimitFixture, 2> kPixelLimitFixtures = {{
    {.file = "h264_baseline.h264",
     .codec = AV_CODEC_ID_H264,
     .configured = false},
    {.file = "hevc_main_bframes.mp4",
     .codec = AV_CODEC_ID_HEVC,
     .configured = true},
}};

ClipStream UnderstatingItsSize(ClipStream stream) {
  auto& video = std::get<VideoInfo>(stream.info.format);
  video.coded_width = 16;
  video.coded_height = 16;
  video.display_width = 16;
  video.display_height = 16;
  return stream;
}

TEST(VideoPixelLimitTest, RefusesToOpenAStreamDeclaredLargerThanTheLimit) {
  for (const PixelLimitFixture& fixture : kPixelLimitFixtures) {
    SCOPED_TRACE(fixture.file);
    const ClipStream stream = Load(fixture.file, StreamType::kVideo);
    const auto limited =
        DecodeWithPixelLimit(stream, kClipPixels - 1, fixture.codec);
    ASSERT_FALSE(limited.ok());
    EXPECT_EQ(limited.status().code(), absl::StatusCode::kUnimplemented);
    EXPECT_THAT(limited.status().message(), HasSubstr("LUX-4001"));
  }
}

void ExpectRefusedAtCreation(const absl::StatusOr<DecodeOutput>& limited) {
  ASSERT_FALSE(limited.ok());
  EXPECT_EQ(limited.status().code(), absl::StatusCode::kUnimplemented);
  EXPECT_THAT(limited.status().message(), HasSubstr("LUX-4001"));
}

void ExpectRefusedAtItsParameterSets(
    const absl::StatusOr<DecodeOutput>& limited) {
  ASSERT_TRUE(limited.ok()) << limited.status();
  EXPECT_THAT(limited->video, IsEmpty());
  ASSERT_FALSE(limited->errors.empty());
  EXPECT_THAT(limited->errors.front().status.message(), HasSubstr("LUX-4001"));
  EXPECT_EQ(limited->errors.front().recovery, RecoveryHint::kFatal);
}

void ExpectDecoded(const absl::StatusOr<DecodeOutput>& exact) {
  ASSERT_TRUE(exact.ok()) << exact.status();
  EXPECT_THAT(exact->errors, IsEmpty());
  EXPECT_FALSE(exact->video.empty());
}

TEST(VideoPixelLimitTest, RefusesAStreamWhoseContainerUnderstatesTheSize) {
  for (const PixelLimitFixture& fixture : kPixelLimitFixtures) {
    SCOPED_TRACE(fixture.file);
    const ClipStream stream =
        UnderstatingItsSize(Load(fixture.file, StreamType::kVideo));
    ASSERT_EQ(stream.info.codec_config.empty(), !fixture.configured);
    const auto limited =
        DecodeWithPixelLimit(stream, kClipPixels - 1, fixture.codec);
    if (fixture.configured) {
      ExpectRefusedAtCreation(limited);
    } else {
      ExpectRefusedAtItsParameterSets(limited);
    }
    ExpectDecoded(DecodeWithPixelLimit(stream, kClipPixels, fixture.codec));
  }
}

TEST(VideoPixelLimitTest, RefusesAnAv1StreamBeforeFfmpegReadsIt) {
  const ClipStream stream =
      UnderstatingItsSize(Load("av1_main.mp4", StreamType::kVideo));
  ASSERT_FALSE(stream.info.codec_config.empty());
  ExpectRefusedAtCreation(
      DecodeWithPixelLimit(stream, kClipPixels - 1, AV_CODEC_ID_AV1));
  ClipStream unconfigured = stream;
  unconfigured.info.codec_config = {};
  ExpectRefusedAtItsParameterSets(
      DecodeWithPixelLimit(unconfigured, kClipPixels - 1, AV_CODEC_ID_AV1));
}

TEST(VideoPixelLimitTest, RefusesAConfigurationChangeLargerThanTheLimit) {
  ClipStream stream = Load("h264_baseline.h264", StreamType::kVideo);
  ASSERT_GT(stream.samples.size(), 1U);
  StreamInfo larger = stream.info;
  std::get<VideoInfo>(larger.format).coded_width = 320;
  stream.samples[1].config_change =
      std::make_shared<const StreamInfo>(std::move(larger));
  const auto output = DecodeWithPixelLimit(stream, kClipPixels);
  ASSERT_TRUE(output.ok()) << output.status();
  ASSERT_FALSE(output->errors.empty());
  EXPECT_THAT(output->errors.front().status.message(), HasSubstr("LUX-4001"));
}

TEST(VideoPixelLimitTest, DecodesAStreamExactlyAtTheLimit) {
  for (const PixelLimitFixture& fixture : kPixelLimitFixtures) {
    SCOPED_TRACE(fixture.file);
    const ClipStream stream = Load(fixture.file, StreamType::kVideo);
    const auto exact = DecodeWithPixelLimit(stream, kClipPixels, fixture.codec);
    ASSERT_TRUE(exact.ok()) << exact.status();
    EXPECT_THAT(exact->errors, IsEmpty());
    EXPECT_FALSE(exact->video.empty());
  }
}

TEST(VideoPixelLimitTest, RefusesAnH264StreamThatDeclaresAHugePicture) {
  const ClipStream stream = AnnexBStream(CodecId::kH264, kHugeH264);
  const auto refused =
      DecodeWithPixelLimit(stream, kDefaultMaxVideoPixels, AV_CODEC_ID_H264);
  ASSERT_TRUE(refused.ok()) << refused.status();
  EXPECT_THAT(refused->video, IsEmpty());
  ASSERT_EQ(refused->errors.size(), 1U);
  EXPECT_THAT(refused->errors.front().status.message(), HasSubstr("LUX-4001"));
  EXPECT_THAT(refused->errors.front().status.message(),
              HasSubstr("16240 by 16240"));
  EXPECT_EQ(refused->errors.front().recovery, RecoveryHint::kFatal);
}

TEST(VideoPixelLimitTest, RefusesAnHevcStreamThatDeclaresAHugePicture) {
  const ClipStream stream = AnnexBStream(CodecId::kHevc, kHugeHevc);
  const auto refused =
      DecodeWithPixelLimit(stream, kDefaultMaxVideoPixels, AV_CODEC_ID_HEVC);
  ASSERT_TRUE(refused.ok()) << refused.status();
  EXPECT_THAT(refused->video, IsEmpty());
  ASSERT_EQ(refused->errors.size(), 1U);
  EXPECT_THAT(refused->errors.front().status.message(), HasSubstr("LUX-4001"));
  EXPECT_THAT(refused->errors.front().status.message(),
              HasSubstr("16248 by 16248"));
  EXPECT_EQ(refused->errors.front().recovery, RecoveryHint::kFatal);
}

TEST(VideoPixelLimitTest, RejectsALimitOutsideTheRange) {
  const ClipStream stream = Load("h264_baseline.h264", StreamType::kVideo);
  for (const int64_t limit : {int64_t{0}, FfmpegDecoder::kMaxPixelLimit + 1}) {
    SCOPED_TRACE(limit);
    const auto rejected = DecodeWithPixelLimit(stream, limit);
    ASSERT_FALSE(rejected.ok());
    EXPECT_EQ(rejected.status().code(), absl::StatusCode::kInvalidArgument);
  }
}

TEST(VideoPixelLimitTest, DerivesTheDimensionLimitFromTheLevelRule) {
  EXPECT_EQ(MaxVideoDimension(kDefaultMaxVideoPixels), 16888);
  EXPECT_EQ(MaxVideoDimension(2097152), 4096);
  EXPECT_EQ(MaxVideoDimension(1), 2);
  EXPECT_EQ(MaxVideoDimension(0), 0);
  EXPECT_EQ(MaxVideoDimension(FfmpegDecoder::kMaxPixelLimit), 185363);
  EXPECT_TRUE(WithinVideoPictureLimit(8192, 4352, kDefaultMaxVideoPixels));
  EXPECT_TRUE(WithinVideoPictureLimit(16888, 2111, kDefaultMaxVideoPixels));
  EXPECT_TRUE(WithinVideoPictureLimit(2111, 16888, kDefaultMaxVideoPixels));
  EXPECT_FALSE(WithinVideoPictureLimit(8192, 4353, kDefaultMaxVideoPixels));
  EXPECT_FALSE(WithinVideoPictureLimit(16889, 16, kDefaultMaxVideoPixels));
  EXPECT_FALSE(WithinVideoPictureLimit(16, 16889, kDefaultMaxVideoPixels));
  EXPECT_FALSE(WithinVideoPictureLimit(0, 16, kDefaultMaxVideoPixels));
  EXPECT_FALSE(WithinVideoPictureLimit(16, -1, kDefaultMaxVideoPixels));
}

TEST(VideoPixelLimitTest, RefusesToOpenAStreamDeclaredWiderThanTheLimit) {
  ClipStream stream = AnnexBStream(CodecId::kH264, kWideStripH264);
  auto& video = std::get<VideoInfo>(stream.info.format);
  video.coded_width = kWideStripWidth;
  video.coded_height = kWideStripHeight;
  const auto refused = DecodeWithPixelLimit(stream, kWideStripPixels);
  ASSERT_FALSE(refused.ok());
  EXPECT_EQ(refused.status().code(), absl::StatusCode::kUnimplemented);
  EXPECT_THAT(refused.status().message(), HasSubstr("LUX-4001"));
  const auto accepted = DecodeWithPixelLimit(stream, kWideStripLimit);
  ASSERT_TRUE(accepted.ok()) << accepted.status();
  EXPECT_THAT(accepted->errors, IsEmpty());
  EXPECT_EQ(accepted->video.size(), 1U);
}

TEST(VideoPixelLimitTest, DecodesNothingFromAPictureWiderThanTheLimit) {
  const ClipStream stream = AnnexBStream(CodecId::kH264, kWideStripH264);
  const auto refused = DecodeWithPixelLimit(stream, kWideStripPixels);
  ASSERT_TRUE(refused.ok()) << refused.status();
  EXPECT_THAT(refused->video, IsEmpty());
  ASSERT_EQ(refused->errors.size(), 1U);
  EXPECT_THAT(refused->errors.front().status.message(), HasSubstr("LUX-4001"));
  const auto narrower = DecodeWithPixelLimit(stream, kWideStripLimit - 1);
  ASSERT_TRUE(narrower.ok()) << narrower.status();
  EXPECT_THAT(narrower->video, IsEmpty());
  ASSERT_EQ(narrower->errors.size(), 1U);
  EXPECT_THAT(narrower->errors.front().status.message(), HasSubstr("LUX-4001"));
  const auto accepted = DecodeWithPixelLimit(stream, kWideStripLimit);
  ASSERT_TRUE(accepted.ok()) << accepted.status();
  EXPECT_THAT(accepted->errors, IsEmpty());
  EXPECT_EQ(accepted->video.size(), 1U);
}

TEST_P(VideoDecodeTest, ReordersBFramesIntoPresentationOrder) {
  const VideoFixture fixture = GetParam();
  const ClipStream stream = Load(fixture.file, StreamType::kVideo);
  const Session session(fixture.decoder, stream);
  ASSERT_TRUE(session.Status().ok());
  const DecodeOutput output = session.Run(stream.samples);
  std::vector<int64_t> actual;
  actual.reserve(output.video.size());
  for (const DecodedVideoFrame& frame : output.video) {
    actual.push_back(frame.presentation_time.InMicroseconds());
    EXPECT_GT(frame.duration.InMicroseconds(), 0);
  }
  EXPECT_EQ(actual, decode_test::SortedPresentationMicros(stream));
}

struct VideoFramingFixture {
  std::string_view file;
  std::string_view decoder;
  CodecId codec;
};

const std::array<VideoFramingFixture, 2> kVideoFramingFixtures = {{
    {.file = "h264_high_bframes.mp4",
     .decoder = "ffmpeg.h264",
     .codec = CodecId::kH264},
    {.file = "hevc_main_bframes.mp4",
     .decoder = "ffmpeg.hevc",
     .codec = CodecId::kHevc},
}};

absl::StatusOr<uint8_t> NalLengthSizeOf(const StreamInfo& info) {
  if (info.codec == CodecId::kH264) {
    const auto config = umbra::codec::ParseAvcC(info.codec_config.span());
    if (!config.ok()) {
      return config.status();
    }
    return config->nal_length_size;
  }
  if (info.codec == CodecId::kHevc) {
    const auto config = umbra::codec::ParseHvcC(info.codec_config.span());
    if (!config.ok()) {
      return config.status();
    }
    return config->nal_length_size;
  }
  return absl::InvalidArgumentError("unsupported NAL unit codec");
}

absl::StatusOr<ClipStream> AnnexBOf(ClipStream stream, uint8_t length_size) {
  stream.info.nal_unit_framing = NalUnitFraming::kAnnexB;
  stream.info.nal_length_size = length_size;
  for (EncodedSample& sample : stream.samples) {
    auto converted =
        umbra::codec::LengthPrefixedToAnnexB(sample.data.span(), length_size);
    if (!converted.ok()) {
      return converted.status();
    }
    sample.data = SharedBytes::Copy(*converted);
  }
  return stream;
}

class VideoFramingTest : public ::testing::TestWithParam<VideoFramingFixture> {
};

TEST_P(VideoFramingTest, DecodesLengthPrefixedAndAnnexBStreamsEquivalently) {
  const VideoFramingFixture fixture = GetParam();
  ClipStream length_prefixed = Load(fixture.file, StreamType::kVideo);
  ASSERT_EQ(length_prefixed.info.codec, fixture.codec);
  const auto length_size = NalLengthSizeOf(length_prefixed.info);
  ASSERT_TRUE(length_size.ok()) << length_size.status();
  length_prefixed.info.nal_unit_framing = NalUnitFraming::kLengthPrefixed;
  length_prefixed.info.nal_length_size = *length_size;
  const Session length_session(fixture.decoder, length_prefixed);
  ASSERT_TRUE(length_session.Status().ok());
  const DecodeOutput expected = length_session.Run(length_prefixed.samples);
  ASSERT_FALSE(expected.video.empty());
  EXPECT_THAT(expected.errors, IsEmpty());

  auto annex_b = AnnexBOf(length_prefixed, *length_size);
  ASSERT_TRUE(annex_b.ok()) << annex_b.status();
  const Session annex_session(fixture.decoder, *annex_b);
  ASSERT_TRUE(annex_session.Status().ok());
  const DecodeOutput actual = annex_session.Run(annex_b->samples);
  EXPECT_TRUE(actual.end_of_stream);
  EXPECT_THAT(actual.errors, IsEmpty());
  EXPECT_EQ(Digests(actual.video), Digests(expected.video));
}

TEST_P(VideoFramingTest, PreservesConfigurationAfterMalformedSample) {
  const VideoFramingFixture fixture = GetParam();
  const ClipStream stream = Load(fixture.file, StreamType::kVideo);
  const auto length_size = NalLengthSizeOf(stream.info);
  ASSERT_TRUE(length_size.ok()) << length_size.status();
  auto annex_b = AnnexBOf(stream, *length_size);
  ASSERT_TRUE(annex_b.ok()) << annex_b.status();
  ASSERT_FALSE(annex_b->samples.empty());
  ASSERT_FALSE(annex_b->info.codec_config.empty());

  ClipStream initial = *annex_b;
  initial.info.codec_config = {};
  const Session session(fixture.decoder, initial, Threads(1));
  ASSERT_TRUE(session.Status().ok()) << session.Status();

  EncodedSample malformed = annex_b->samples.front();
  malformed.data = SharedBytes::Copy(std::vector<uint8_t>{1, 2, 3});
  malformed.config_change = std::make_shared<StreamInfo>(annex_b->info);
  std::vector<EncodedSample> samples = {malformed};
  samples.insert(samples.end(), annex_b->samples.begin(),
                 annex_b->samples.end());
  const DecodeOutput output = session.Run(samples);
  EXPECT_FALSE(output.timed_out);
  EXPECT_TRUE(output.end_of_stream);
  ASSERT_EQ(output.errors.size(), 1U);
  EXPECT_EQ(output.errors.front().status.code(), absl::StatusCode::kDataLoss);
  EXPECT_EQ(output.errors.front().recovery, RecoveryHint::kTransient);
  const auto expected =
      decode_test::ReadFrameMd5(absl::StrCat(fixture.file, ".framemd5"));
  ASSERT_FALSE(expected.empty());
  EXPECT_EQ(Digests(output.video), expected);
}

TEST_P(VideoFramingTest, IgnoresTheNalLengthSizeOfAnAnnexBStream) {
  const VideoFramingFixture fixture = GetParam();
  const ClipStream stream = Load(fixture.file, StreamType::kVideo);
  const auto length_size = NalLengthSizeOf(stream.info);
  ASSERT_TRUE(length_size.ok()) << length_size.status();
  auto annex_b = AnnexBOf(stream, *length_size);
  ASSERT_TRUE(annex_b.ok()) << annex_b.status();
  const auto expected =
      decode_test::ReadFrameMd5(absl::StrCat(fixture.file, ".framemd5"));
  ASSERT_FALSE(expected.empty());
  for (const uint8_t unused_size : {uint8_t{0}, uint8_t{1}, uint8_t{5}}) {
    SCOPED_TRACE(int{unused_size});
    annex_b->info.nal_length_size = unused_size;
    const Session session(fixture.decoder, *annex_b, Threads(1));
    ASSERT_TRUE(session.Status().ok()) << session.Status();
    const DecodeOutput output = session.Run(annex_b->samples);
    EXPECT_FALSE(output.timed_out);
    EXPECT_THAT(output.errors, IsEmpty());
    EXPECT_EQ(Digests(output.video), expected);
  }
}

TEST_P(VideoFramingTest, RefusesLengthPrefixedSamplesThatDoNotFitTheirLengths) {
  const VideoFramingFixture fixture = GetParam();
  ClipStream stream = Load(fixture.file, StreamType::kVideo);
  ASSERT_GT(stream.samples.size(), 1U);
  const std::span<const uint8_t> whole = stream.samples.front().data.span();
  stream.samples.front().data =
      SharedBytes::Copy(std::vector<uint8_t>(whole.begin(), whole.end() - 1));
  const Session session(fixture.decoder, stream, Threads(1));
  ASSERT_TRUE(session.Status().ok()) << session.Status();
  const DecodeOutput output =
      session.Run(std::span<const EncodedSample>(stream.samples).first(1));
  EXPECT_FALSE(output.timed_out);
  EXPECT_THAT(output.video, IsEmpty());
  ASSERT_EQ(output.errors.size(), 1U);
  EXPECT_EQ(output.errors.front().status.code(), absl::StatusCode::kDataLoss);
  EXPECT_EQ(output.errors.front().recovery, RecoveryHint::kTransient);
}

TEST_P(VideoFramingTest, KeepsItsParameterSetsAfterAnEmptyConfigChange) {
  const VideoFramingFixture fixture = GetParam();
  const ClipStream stream = Load(fixture.file, StreamType::kVideo);
  const auto length_size = NalLengthSizeOf(stream.info);
  ASSERT_TRUE(length_size.ok()) << length_size.status();
  auto annex_b = AnnexBOf(stream, *length_size);
  ASSERT_TRUE(annex_b.ok()) << annex_b.status();
  ASSERT_FALSE(annex_b->samples.empty());
  const Session session(fixture.decoder, *annex_b, Threads(1));
  ASSERT_TRUE(session.Status().ok()) << session.Status();
  StreamInfo changed = annex_b->info;
  changed.codec_config = {};
  changed.nal_length_size = 0;
  std::vector<EncodedSample> samples = annex_b->samples;
  samples.front().config_change = std::make_shared<StreamInfo>(changed);
  const DecodeOutput output = session.Run(samples);
  EXPECT_FALSE(output.timed_out);
  EXPECT_THAT(output.errors, IsEmpty());
  const auto expected =
      decode_test::ReadFrameMd5(absl::StrCat(fixture.file, ".framemd5"));
  ASSERT_FALSE(expected.empty());
  EXPECT_EQ(Digests(output.video), expected);
}

TEST_P(VideoFramingTest, KeepsItsRecordFramingAfterAnEmptyConfigChange) {
  const VideoFramingFixture fixture = GetParam();
  ClipStream stream = Load(fixture.file, StreamType::kVideo);
  ASSERT_FALSE(stream.info.codec_config.empty());
  ASSERT_GT(stream.samples.size(), 1U);
  stream.info.nal_unit_framing = NalUnitFraming::kUnspecified;
  stream.info.nal_length_size = 0;
  const Session session(fixture.decoder, stream, Threads(1));
  ASSERT_TRUE(session.Status().ok()) << session.Status();
  StreamInfo changed = stream.info;
  changed.codec_config = {};
  std::vector<EncodedSample> samples = stream.samples;
  samples.front().config_change = std::make_shared<StreamInfo>(changed);
  const DecodeOutput output = session.Run(samples);
  EXPECT_FALSE(output.timed_out);
  EXPECT_THAT(output.errors, IsEmpty());
  const auto expected =
      decode_test::ReadFrameMd5(absl::StrCat(fixture.file, ".framemd5"));
  ASSERT_FALSE(expected.empty());
  EXPECT_EQ(Digests(output.video), expected);
}

INSTANTIATE_TEST_SUITE_P(Codecs, VideoFramingTest,
                         ::testing::ValuesIn(kVideoFramingFixtures),
                         [](const auto& info) {
                           return FixtureName(info.param.file);
                         });

TEST(FfmpegDecoderTest,
     SkipsAnEnhancementOnlyPacketWithoutLosingConfiguration) {
  constexpr std::string_view fixture = "hevc_main_bframes.mp4";
  const ClipStream stream = Load(fixture, StreamType::kVideo);
  const auto length_size = NalLengthSizeOf(stream.info);
  ASSERT_TRUE(length_size.ok()) << length_size.status();
  auto annex_b = AnnexBOf(stream, *length_size);
  ASSERT_TRUE(annex_b.ok()) << annex_b.status();
  ASSERT_FALSE(annex_b->samples.empty());

  ClipStream initial = *annex_b;
  initial.info.codec_config = {};
  const Session session("ffmpeg.hevc", initial, Threads(1));
  ASSERT_TRUE(session.Status().ok()) << session.Status();

  constexpr std::array<uint8_t, 7> enhancement_unit{0, 0, 0, 1, 2, 9, 0xaf};
  EncodedSample enhancement = annex_b->samples.front();
  enhancement.data = SharedBytes::Copy(enhancement_unit);
  enhancement.config_change = std::make_shared<StreamInfo>(annex_b->info);
  std::vector<EncodedSample> samples = {enhancement};
  samples.insert(samples.end(), annex_b->samples.begin(),
                 annex_b->samples.end());

  const DecodeOutput output = session.Run(samples);
  EXPECT_TRUE(output.end_of_stream);
  EXPECT_THAT(output.errors, IsEmpty());
  const auto expected =
      decode_test::ReadFrameMd5(absl::StrCat(fixture, ".framemd5"));
  ASSERT_FALSE(expected.empty());
  EXPECT_EQ(Digests(output.video), expected);
}

TEST_P(VideoDecodeTest, FlushDeliversNoStaleFramesAndRestartsAtAKeyFrame) {
  const VideoFixture fixture = GetParam();
  const ClipStream stream = Load(fixture.file, StreamType::kVideo);
  const size_t second_key = decode_test::SecondKeyFrameIndex(stream);
  ASSERT_GT(second_key, 0U);
  const Session session(fixture.decoder, stream);
  ASSERT_TRUE(session.Status().ok());
  const DecodeOutput before = session.Run(stream.samples, 1, false, 1);
  EXPECT_FALSE(before.timed_out);
  ExpectTickets(before, 1);
  ASSERT_TRUE(session.Underlying().Flush(2).ok());
  const std::span<const EncodedSample> tail =
      std::span<const EncodedSample>(stream.samples).subspan(second_key);
  const DecodeOutput after = session.Run(tail, 2);
  EXPECT_TRUE(after.end_of_stream);
  EXPECT_THAT(after.errors, IsEmpty());
  ExpectTickets(after, 2);
  ClipStream tail_stream;
  tail_stream.info = stream.info;
  tail_stream.samples.assign(tail.begin(), tail.end());
  const auto reference = decode_test::ReferenceDecode(tail_stream);
  ASSERT_TRUE(reference.ok());
  EXPECT_EQ(Digests(after.video), Digests(reference->video));
  EXPECT_FALSE(after.video.empty());
}

INSTANTIATE_TEST_SUITE_P(Fixtures, VideoDecodeTest,
                         ::testing::ValuesIn(kVideoFixtures),
                         [](const auto& info) {
                           return FixtureName(info.param.file);
                         });

class AudioDecodeTest : public ::testing::TestWithParam<AudioFixture> {};

void ExpectAudioBuffer(const DecodedAudioBuffer& buffer, int64_t previous) {
  EXPECT_EQ(buffer.sample_rate, 48000);
  EXPECT_EQ(buffer.channel_count, 2);
  EXPECT_NE(buffer.presentation_time, MediaTime::Unknown());
  EXPECT_GT(buffer.presentation_time.InMicroseconds(), previous);
}

void ExpectSteadyAudio(const DecodeOutput& output) {
  int64_t previous = INT64_MIN;
  for (const DecodedAudioBuffer& buffer : output.audio) {
    ExpectAudioBuffer(buffer, previous);
    previous = buffer.presentation_time.InMicroseconds();
  }
  EXPECT_GE(TotalSamples(output.audio), 44000);
  EXPECT_LE(TotalSamples(output.audio), 50000);
}

TEST_P(AudioDecodeTest, MatchesTheReferenceDecode) {
  const AudioFixture fixture = GetParam();
  const ClipStream stream = Load(fixture.file, StreamType::kAudio);
  const auto reference = decode_test::ReferenceDecode(stream);
  ASSERT_TRUE(reference.ok()) << reference.status();
  const Session session(fixture.decoder, stream);
  ASSERT_TRUE(session.Status().ok()) << session.Status();
  const DecodeOutput output = session.Run(stream.samples);
  EXPECT_FALSE(output.timed_out);
  EXPECT_TRUE(output.end_of_stream);
  EXPECT_THAT(output.errors, IsEmpty());
  EXPECT_EQ(Digests(output.audio), Digests(reference->audio));
  ASSERT_FALSE(output.audio.empty());
  ExpectSteadyAudio(output);
}

absl::StatusOr<ClipStream> AdtsOf(ClipStream stream) {
  const std::span<const uint8_t> asc = stream.info.codec_config.span();
  if (asc.size() < 2) {
    return absl::InvalidArgumentError("AAC configuration is incomplete");
  }
  const auto object_type = static_cast<uint8_t>(asc[0] >> 3U);
  const auto frequency_index =
      static_cast<uint8_t>(((asc[0] & 7U) << 1U) | (asc[1] >> 7U));
  const auto channels = static_cast<uint8_t>((asc[1] >> 3U) & 0x0FU);
  stream.info.aac_framing = AacFraming::kAdts;
  for (EncodedSample& sample : stream.samples) {
    const size_t frame_size = sample.data.size() + 7;
    if (frame_size > 8191U) {
      return absl::InvalidArgumentError("AAC sample exceeds the ADTS limit");
    }
    std::vector<uint8_t> framed(7);
    framed[0] = 0xFF;
    framed[1] = 0xF1;
    framed[2] =
        static_cast<uint8_t>(((object_type - 1U) << 6U) |
                             (frequency_index << 2U) | (channels >> 2U));
    framed[3] = static_cast<uint8_t>(((channels & 3U) << 6U) |
                                     ((frame_size >> 11U) & 3U));
    framed[4] = static_cast<uint8_t>((frame_size >> 3U) & 0xFFU);
    framed[5] = static_cast<uint8_t>(((frame_size & 7U) << 5U) | 0x1FU);
    framed[6] = 0xFC;
    framed.insert(framed.end(), sample.data.span().begin(),
                  sample.data.span().end());
    sample.data = SharedBytes::Copy(std::move(framed));
  }
  return stream;
}

TEST(AudioFramingTest, DecodesRawAndAdtsAacWithAudioSpecificConfig) {
  ClipStream raw = Load("aac_lc.m4a", StreamType::kAudio);
  raw.info.aac_framing = AacFraming::kRaw;
  const Session raw_session("ffmpeg.aac", raw);
  ASSERT_TRUE(raw_session.Status().ok());
  const DecodeOutput expected = raw_session.Run(raw.samples);
  ASSERT_FALSE(expected.audio.empty());
  EXPECT_THAT(expected.errors, IsEmpty());

  auto adts = AdtsOf(raw);
  ASSERT_TRUE(adts.ok()) << adts.status();
  const Session adts_session("ffmpeg.aac", *adts);
  ASSERT_TRUE(adts_session.Status().ok());
  const DecodeOutput actual = adts_session.Run(adts->samples);
  EXPECT_TRUE(actual.end_of_stream);
  EXPECT_THAT(actual.errors, IsEmpty());
  EXPECT_EQ(Digests(actual.audio), Digests(expected.audio));
}

struct TsDecodeFixture {
  std::string_view file;
  CodecId codec;
  std::string_view decoder;
};

const std::array<TsDecodeFixture, 2> kTsDecodeFixtures = {{
    {.file = "h264_aac.ts", .codec = CodecId::kH264, .decoder = "ffmpeg.h264"},
    {.file = "hevc_ac3.ts", .codec = CodecId::kHevc, .decoder = "ffmpeg.hevc"},
}};

absl::StatusOr<std::vector<uint8_t>> ReadTsFixture(std::string_view name) {
  std::ifstream input(
      std::string(LUX_DEMUX_FIXTURE_DIR) + "/" + std::string(name),
      std::ios::binary);
  if (!input.good()) {
    return absl::NotFoundError(absl::StrCat("missing TS fixture ", name));
  }
  return std::vector<uint8_t>((std::istreambuf_iterator<char>(input)),
                              std::istreambuf_iterator<char>());
}

absl::StatusOr<ClipStream> DemuxTsVideo(const std::vector<uint8_t>& bytes,
                                        CodecId codec) {
  umbra::demux::test::RecordingOutput output;
  umbra::demux::TsDemuxer demuxer(output);
  const auto driven = umbra::demux::test::DriveBytes(demuxer, bytes, 4096);
  if (!driven.status.ok()) {
    return driven.status;
  }
  const auto found = std::ranges::find_if(
      output.streams,
      [codec](const auto& info) { return info.codec == codec; });
  if (found == output.streams.end()) {
    return absl::NotFoundError("TS fixture has no matching video stream");
  }
  ClipStream stream;
  stream.info = *found;
  for (const EncodedSample& sample : output.samples) {
    if (sample.track_id == found->track_id) {
      stream.samples.push_back(sample);
    }
  }
  if (stream.samples.empty()) {
    return absl::NotFoundError("TS fixture has no video samples");
  }
  return stream;
}

class TsGoldenDecodeTest : public ::testing::TestWithParam<TsDecodeFixture> {};

TEST_P(TsGoldenDecodeTest, DecodesThroughFfmpeg) {
  const TsDecodeFixture fixture = GetParam();
  const auto bytes = ReadTsFixture(fixture.file);
  ASSERT_TRUE(bytes.ok()) << bytes.status();
  const auto stream = DemuxTsVideo(*bytes, fixture.codec);
  ASSERT_TRUE(stream.ok()) << stream.status();
  EXPECT_EQ(stream->info.nal_unit_framing, NalUnitFraming::kAnnexB);
  const Session session(fixture.decoder, *stream, Threads(1));
  ASSERT_TRUE(session.Status().ok()) << session.Status();
  const DecodeOutput decoded = session.Run(stream->samples);
  EXPECT_TRUE(decoded.end_of_stream);
  EXPECT_THAT(decoded.errors, IsEmpty());
  EXPECT_FALSE(decoded.video.empty());
}

TEST_P(TsGoldenDecodeTest, DecodesAnnexBWithoutConfiguration) {
  const TsDecodeFixture fixture = GetParam();
  const auto bytes = ReadTsFixture(fixture.file);
  ASSERT_TRUE(bytes.ok()) << bytes.status();
  auto stream = DemuxTsVideo(*bytes, fixture.codec);
  ASSERT_TRUE(stream.ok()) << stream.status();
  ASSERT_EQ(stream->info.nal_unit_framing, NalUnitFraming::kAnnexB);
  const Session reference_session(fixture.decoder, *stream, Threads(1));
  ASSERT_TRUE(reference_session.Status().ok()) << reference_session.Status();
  const DecodeOutput expected = reference_session.Run(stream->samples);
  ASSERT_FALSE(expected.timed_out);
  ASSERT_TRUE(expected.end_of_stream);
  ASSERT_THAT(expected.errors, IsEmpty());
  ASSERT_FALSE(expected.video.empty());

  stream->info.codec_config = {};
  for (EncodedSample& sample : stream->samples) {
    sample.config_change.reset();
  }
  for (const uint8_t length_size : {uint8_t{0}, uint8_t{4}}) {
    stream->info.nal_length_size = length_size;
    const Session session(fixture.decoder, *stream, Threads(1));
    ASSERT_TRUE(session.Status().ok()) << session.Status();
    const DecodeOutput actual = session.Run(stream->samples);
    EXPECT_FALSE(actual.timed_out);
    EXPECT_TRUE(actual.end_of_stream);
    EXPECT_THAT(actual.errors, IsEmpty());
    EXPECT_EQ(Digests(actual.video), Digests(expected.video));
  }
}

INSTANTIATE_TEST_SUITE_P(GoldenFixtures, TsGoldenDecodeTest,
                         ::testing::ValuesIn(kTsDecodeFixtures),
                         [](const auto& info) {
                           return FixtureName(info.param.file);
                         });

TEST_P(AudioDecodeTest, FlushRestartsDecodingWithANewTicket) {
  const AudioFixture fixture = GetParam();
  const ClipStream stream = Load(fixture.file, StreamType::kAudio);
  const Session session(fixture.decoder, stream);
  ASSERT_TRUE(session.Status().ok());
  const DecodeOutput first = session.Run(stream.samples, 1, false, 1);
  EXPECT_FALSE(first.timed_out);
  ASSERT_TRUE(session.Underlying().Flush(2).ok());
  const DecodeOutput second = session.Run(stream.samples, 2);
  EXPECT_TRUE(second.end_of_stream);
  ExpectTickets(second, 2);
  const auto reference = decode_test::ReferenceDecode(stream);
  ASSERT_TRUE(reference.ok());
  EXPECT_EQ(TotalSamples(second.audio), TotalSamples(reference->audio));
}

INSTANTIATE_TEST_SUITE_P(Fixtures, AudioDecodeTest,
                         ::testing::ValuesIn(kAudioFixtures),
                         [](const auto& info) {
                           return FixtureName(info.param.file);
                         });

std::string HexOf(const std::array<uint8_t, 16>& digest) {
  std::string text;
  for (const uint8_t byte : digest) {
    absl::StrAppend(&text, absl::Hex(byte, absl::kZeroPad2));
  }
  return text;
}

TEST(AudioDecodeDetailTest, FlacPcmMatchesTheMd5InItsStreamInfo) {
  const ClipStream stream = Load("flac.flac", StreamType::kAudio);
  const auto info =
      umbra::codec::ParseFlacStreamInfo(stream.info.codec_config.span());
  ASSERT_TRUE(info.ok()) << info.status();
  const Session session("ffmpeg.flac", stream);
  ASSERT_TRUE(session.Status().ok());
  const DecodeOutput output = session.Run(stream.samples);
  std::vector<uint8_t> pcm;
  for (const DecodedAudioBuffer& buffer : output.audio) {
    EXPECT_EQ(buffer.format, SampleFormat::kS16);
    const auto bytes = decode_test::InterleavedPcm(buffer);
    pcm.insert(pcm.end(), bytes.begin(), bytes.end());
  }
  EXPECT_EQ(TotalSamples(output.audio),
            static_cast<int64_t>(info->total_samples));
  EXPECT_EQ(decode_test::Md5Hex(pcm), HexOf(info->md5));
}

TEST(AudioDecodeDetailTest, TrimsEncoderPrimingFromTheDemuxerSideData) {
  const ClipStream stream = Load("aac_lc.m4a", StreamType::kAudio);
  ASSERT_TRUE(stream.samples.front().trim_start.is_known());
  const int64_t priming = stream.samples.front().trim_start.value;
  EXPECT_GT(priming, 0);
  ClipStream untrimmed = stream;
  for (EncodedSample& sample : untrimmed.samples) {
    sample.trim_start = {};
    sample.trim_end = {};
  }
  const Session trimmed_session("ffmpeg.aac", stream);
  const Session untrimmed_session("ffmpeg.aac", untrimmed);
  ASSERT_TRUE(trimmed_session.Status().ok());
  ASSERT_TRUE(untrimmed_session.Status().ok());
  const int64_t with_trim =
      TotalSamples(trimmed_session.Run(stream.samples).audio);
  const int64_t without_trim =
      TotalSamples(untrimmed_session.Run(untrimmed.samples).audio);
  EXPECT_GT(without_trim, with_trim);
  EXPECT_GE(without_trim - with_trim, priming);
}

TEST(ConfigChangeTest, AcceptsAnUnchangedConfigurationInPlace) {
  const ClipStream stream = Load("h264_high_bframes.mp4", StreamType::kVideo);
  const Session session("ffmpeg.h264", stream);
  ASSERT_TRUE(session.Status().ok());
  std::vector<EncodedSample> samples = stream.samples;
  samples.at(3).config_change = std::make_shared<StreamInfo>(stream.info);
  const DecodeOutput output = session.Run(samples);
  EXPECT_TRUE(output.end_of_stream);
  EXPECT_THAT(output.errors, IsEmpty());
  EXPECT_EQ(Digests(output.video),
            decode_test::ReadFrameMd5("h264_high_bframes.mp4.framemd5"));
}

TEST(ConfigChangeTest, DecodesH264ProfileChangeInPlace) {
  const ClipStream baseline = Load("h264_baseline.h264", StreamType::kVideo);
  const ClipStream high = Load("h264_high_bframes.mp4", StreamType::kVideo);
  ASSERT_FALSE(baseline.samples.empty());
  ASSERT_FALSE(high.samples.empty());
  std::vector<EncodedSample> samples = baseline.samples;
  auto next = high.samples;
  for (auto& sample : next) {
    sample.track_id = baseline.info.track_id;
  }
  auto change = high.info;
  change.track_id = baseline.info.track_id;
  next.front().config_change = std::make_shared<StreamInfo>(change);
  samples.insert(samples.end(), next.begin(), next.end());

  const Session session("ffmpeg.h264", baseline);
  ASSERT_TRUE(session.Status().ok());
  const DecodeOutput output = session.Run(samples);
  EXPECT_TRUE(output.end_of_stream);
  EXPECT_THAT(output.errors, IsEmpty());
  auto expected = decode_test::ReadFrameMd5("h264_baseline.h264.framemd5");
  const auto high_expected =
      decode_test::ReadFrameMd5("h264_high_bframes.mp4.framemd5");
  expected.insert(expected.end(), high_expected.begin(), high_expected.end());
  EXPECT_EQ(Digests(output.video), expected);
}

absl::StatusOr<ClipStream> DemuxTsLadderRung(std::string_view stem) {
  ClipStream rung;
  for (const int segment : {0, 1, 2, 3}) {
    const auto bytes = ReadTsFixture(absl::StrCat(stem, "_", segment, ".ts"));
    if (!bytes.ok()) {
      return bytes.status();
    }
    auto part = DemuxTsVideo(*bytes, CodecId::kH264);
    if (!part.ok()) {
      return part.status();
    }
    if (segment == 0) {
      rung.info = part->info;
    }
    rung.samples.insert(rung.samples.end(), part->samples.begin(),
                        part->samples.end());
  }
  return rung;
}

constexpr size_t kLadderSegments = 4;
constexpr size_t kLadderFramesPerSegment = 50;

struct LadderRung {
  ClipStream stream;
  std::vector<std::string> reference;
};

void LoadLadderRung(std::string_view stem, LadderRung& rung) {
  auto stream = DemuxTsLadderRung(stem);
  ASSERT_TRUE(stream.ok()) << stream.status();
  ASSERT_EQ(stream->samples.size(), kLadderSegments * kLadderFramesPerSegment);
  rung.stream = *std::move(stream);
  const Session session("ffmpeg.h264", rung.stream, Threads(1));
  ASSERT_TRUE(session.Status().ok()) << session.Status();
  const DecodeOutput whole = session.Run(rung.stream.samples);
  ASSERT_TRUE(whole.end_of_stream);
  ASSERT_THAT(whole.errors, IsEmpty());
  rung.reference = Digests(whole.video);
  ASSERT_EQ(rung.reference.size(), kLadderSegments * kLadderFramesPerSegment);
}

EncodedSample SwitchedSample(const LadderRung& rung, size_t index,
                             uint32_t track_id) {
  EncodedSample sample = rung.stream.samples.at(index);
  sample.track_id = track_id;
  sample.config_change.reset();
  if (index >= kLadderFramesPerSegment &&
      index % kLadderFramesPerSegment == 0) {
    auto change = rung.stream.info;
    change.track_id = track_id;
    sample.config_change = std::make_shared<StreamInfo>(change);
  }
  return sample;
}

TEST(ConfigChangeTest, DecodesAForcedTsSwitchAtEverySegmentBoundary) {
  std::array<LadderRung, 2> rungs;
  LoadLadderRung("abr_ts_baseline_160x90", rungs.at(0));
  LoadLadderRung("abr_ts_high_320x180", rungs.at(1));
  ASSERT_FALSE(HasFatalFailure());
  ASSERT_NE(rungs.at(0).reference, rungs.at(1).reference);

  const uint32_t track_id = rungs.at(0).stream.info.track_id;
  std::vector<EncodedSample> samples;
  std::vector<std::string> expected;
  for (size_t index = 0; index < kLadderSegments * kLadderFramesPerSegment;
       ++index) {
    const LadderRung& rung =
        rungs.at((index / kLadderFramesPerSegment) % rungs.size());
    samples.push_back(SwitchedSample(rung, index, track_id));
    expected.push_back(rung.reference.at(index));
  }

  const Session session("ffmpeg.h264", rungs.at(0).stream, Threads(1));
  ASSERT_TRUE(session.Status().ok()) << session.Status();
  const DecodeOutput output = session.Run(samples);
  EXPECT_FALSE(output.timed_out);
  EXPECT_TRUE(output.end_of_stream);
  EXPECT_THAT(output.errors, IsEmpty());
  EXPECT_EQ(Digests(output.video), expected);
}

TEST(ConfigChangeTest, RefusesASwitchWhoseParameterSetsExceedThePixelLimit) {
  std::array<LadderRung, 2> rungs;
  LoadLadderRung("abr_ts_baseline_160x90", rungs.at(0));
  LoadLadderRung("abr_ts_high_320x180", rungs.at(1));
  ASSERT_FALSE(HasFatalFailure());

  const StreamInfo& smaller = rungs.at(0).stream.info;
  const auto& video = std::get<VideoInfo>(smaller.format);
  DesktopDecoderOptions options = Threads(1);
  options.max_video_pixels = int64_t{video.coded_width} * video.coded_height;
  const Session session("ffmpeg.h264", rungs.at(0).stream, options);
  ASSERT_TRUE(session.Status().ok()) << session.Status();

  StreamInfo understated = rungs.at(1).stream.info;
  understated.track_id = smaller.track_id;
  understated.format = smaller.format;
  EncodedSample sample = rungs.at(1).stream.samples.front();
  sample.track_id = smaller.track_id;
  sample.config_change = std::make_shared<StreamInfo>(understated);
  const DecodeOutput refused = session.Run(std::span(&sample, 1), 1, false);
  EXPECT_THAT(refused.video, IsEmpty());
  ASSERT_EQ(refused.errors.size(), 1U);
  EXPECT_EQ(refused.errors.front().status.code(),
            absl::StatusCode::kUnimplemented);
  EXPECT_THAT(refused.errors.front().status.message(), HasSubstr("LUX-4001"));
  EXPECT_EQ(refused.errors.front().recovery, RecoveryHint::kFatal);
}

EncodedSample SelfDescribedSample(const LadderRung& rung, size_t index,
                                  uint32_t track_id) {
  EncodedSample sample = rung.stream.samples.at(index);
  sample.track_id = track_id;
  auto change = rung.stream.info;
  change.track_id = track_id;
  sample.config_change = std::make_shared<StreamInfo>(change);
  return sample;
}

TEST(ConfigChangeTest, DecodesASwitchWhoseEverySampleStatesItsConfiguration) {
  std::array<LadderRung, 2> rungs;
  LoadLadderRung("abr_ts_baseline_160x90", rungs.at(0));
  LoadLadderRung("abr_ts_high_320x180", rungs.at(1));
  ASSERT_FALSE(HasFatalFailure());

  const uint32_t track_id = rungs.at(0).stream.info.track_id;
  std::vector<EncodedSample> samples;
  std::vector<std::string> expected;
  for (size_t index = 0; index < kLadderSegments * kLadderFramesPerSegment;
       ++index) {
    const LadderRung& rung =
        rungs.at((index / kLadderFramesPerSegment) % rungs.size());
    samples.push_back(SelfDescribedSample(rung, index, track_id));
    expected.push_back(rung.reference.at(index));
  }

  const Session session("ffmpeg.h264", rungs.at(0).stream, Threads(1));
  ASSERT_TRUE(session.Status().ok()) << session.Status();
  const DecodeOutput output = session.Run(samples);
  EXPECT_FALSE(output.timed_out);
  EXPECT_TRUE(output.end_of_stream);
  EXPECT_THAT(output.errors, IsEmpty());
  EXPECT_EQ(Digests(output.video), expected);
}

TEST(ConfigChangeTest,
     DecodesASeekIntoALargerRenditionOnADecoderOpenedSmaller) {
  std::array<LadderRung, 2> rungs;
  LoadLadderRung("abr_ts_baseline_160x90", rungs.at(0));
  LoadLadderRung("abr_ts_high_320x180", rungs.at(1));
  ASSERT_FALSE(HasFatalFailure());

  const uint32_t track_id = rungs.at(0).stream.info.track_id;
  std::vector<EncodedSample> samples;
  std::vector<std::string> expected;
  for (size_t index = 0; index < kLadderFramesPerSegment; ++index) {
    samples.push_back(SelfDescribedSample(rungs.at(0), index, track_id));
    expected.push_back(rungs.at(0).reference.at(index));
  }
  const size_t landing = 2 * kLadderFramesPerSegment;
  for (size_t index = landing; index < landing + kLadderFramesPerSegment;
       ++index) {
    samples.push_back(SelfDescribedSample(rungs.at(1), index, track_id));
    expected.push_back(rungs.at(1).reference.at(index));
  }

  const Session session("ffmpeg.h264", rungs.at(0).stream, Threads(1));
  ASSERT_TRUE(session.Status().ok()) << session.Status();
  const DecodeOutput output = session.Run(samples);
  EXPECT_FALSE(output.timed_out);
  EXPECT_TRUE(output.end_of_stream);
  EXPECT_THAT(output.errors, IsEmpty());
  EXPECT_EQ(Digests(output.video), expected);
}

void ExpectChangeRefused(const Session& session, const ClipStream& stream,
                         const std::shared_ptr<StreamInfo>& change) {
  ASSERT_TRUE(session.Status().ok());
  std::vector<EncodedSample> samples = {stream.samples.front()};
  samples.front().config_change = change;
  const DecodeOutput output = session.Run(samples, 1, false);
  ASSERT_EQ(output.errors.size(), 1U);
  EXPECT_EQ(output.errors.front().status.code(),
            absl::StatusCode::kUnimplemented);
}

TEST(ConfigChangeTest, RefusesACodecChangeWithUnimplemented) {
  const ClipStream stream = Load("h264_high_bframes.mp4", StreamType::kVideo);
  const Session session("ffmpeg.h264", stream);
  auto other = std::make_shared<StreamInfo>(stream.info);
  other->codec = CodecId::kHevc;
  ExpectChangeRefused(session, stream, other);
}

TEST(ConfigChangeTest, RefusesANewAudioConfigurationWithUnimplemented) {
  const ClipStream stream = Load("aac_lc.m4a", StreamType::kAudio);
  const Session session("ffmpeg.aac", stream);
  auto other = std::make_shared<StreamInfo>(stream.info);
  other->codec_config = SharedBytes::Copy(std::vector<uint8_t>{0x11, 0x90});
  ExpectChangeRefused(session, stream, other);
}

TEST(CapabilityTest, ReportsAFramePixelFormatItCannotDescribeAsAFatalError) {
  const ClipStream stream = Load("h264_high422.mp4", StreamType::kVideo);
  const Session session("ffmpeg.h264", stream);
  ASSERT_TRUE(session.Status().ok());
  const DecodeOutput output = session.Run(stream.samples);
  EXPECT_TRUE(output.video.empty());
  ASSERT_FALSE(output.errors.empty());
  EXPECT_EQ(output.errors.front().status.code(),
            absl::StatusCode::kUnimplemented);
  EXPECT_EQ(output.errors.front().category, PortErrorCategory::kCapability);
  EXPECT_EQ(output.errors.front().recovery, RecoveryHint::kFatal);
}

TEST(WriteContractTest, RejectsWritesThatBreakTheGrantProtocol) {
  const ClipStream stream = Load("h264_high_bframes.mp4", StreamType::kVideo);
  const Session session("ffmpeg.h264", stream);
  ASSERT_TRUE(session.Status().ok());
  const auto first = session.Events().Next(std::chrono::seconds(10));
  ASSERT_TRUE(first.has_value());
  const auto* grant =
      first.has_value() ? std::get_if<NeedsData>(&first->detail) : nullptr;
  ASSERT_NE(grant, nullptr);
  EXPECT_EQ(grant->track_id, stream.info.track_id);
  EXPECT_GT(grant->max_samples, 0U);
  const std::span<const EncodedSample> all = stream.samples;
  Decoder& decoder = session.Underlying();
  EXPECT_EQ(decoder.WriteSamples(7, all.first(1)).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(decoder.WriteSamples(1, {}).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(decoder.WriteSamples(1, all.first(grant->max_samples + 1)).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_TRUE(decoder.WriteSamples(1, all.first(1)).ok());
  EXPECT_EQ(decoder.Flush(1).code(), absl::StatusCode::kInvalidArgument);
}

TEST(WriteContractTest, EndOfStreamNeedsAGrantAndStopIsIdempotent) {
  const ClipStream stream = Load("flac.flac", StreamType::kAudio);
  const Session session("ffmpeg.flac", stream);
  ASSERT_TRUE(session.Status().ok());
  const auto first = session.Events().Next(std::chrono::seconds(10));
  ASSERT_TRUE(first.has_value());
  Decoder& decoder = session.Underlying();
  EXPECT_TRUE(decoder.EndOfStream(1).ok());
  EXPECT_EQ(decoder.EndOfStream(1).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_TRUE(decoder.Stop().ok());
  EXPECT_TRUE(decoder.Stop().ok());
  EXPECT_EQ(decoder.Flush(2).code(), absl::StatusCode::kFailedPrecondition);
}

struct Mutation {
  std::string_view file;
  StreamType type;
  std::string_view decoder;
};

const std::array<Mutation, 9> kMutations = {{
    {.file = "h264_high_bframes.mp4",
     .type = StreamType::kVideo,
     .decoder = "ffmpeg.h264"},
    {.file = "hevc_main_bframes.mp4",
     .type = StreamType::kVideo,
     .decoder = "ffmpeg.hevc"},
    {.file = "vp9_profile0.webm",
     .type = StreamType::kVideo,
     .decoder = "ffmpeg.vp9"},
    {.file = "aac_lc.m4a", .type = StreamType::kAudio, .decoder = "ffmpeg.aac"},
    {.file = "opus.ogg", .type = StreamType::kAudio, .decoder = "ffmpeg.opus"},
    {.file = "mp3.mp3",
     .type = StreamType::kAudio,
     .decoder = "ffmpeg.mp3float"},
    {.file = "ac3.ac3", .type = StreamType::kAudio, .decoder = "ffmpeg.ac3"},
    {.file = "eac3.eac3", .type = StreamType::kAudio, .decoder = "ffmpeg.eac3"},
    {.file = "flac.flac", .type = StreamType::kAudio, .decoder = "ffmpeg.flac"},
}};

void ExpectDocumentedError(const PortError& error) {
  EXPECT_FALSE(error.status.ok());
  if (error.status.code() == absl::StatusCode::kDataLoss) {
    EXPECT_EQ(error.recovery, RecoveryHint::kTransient);
    EXPECT_EQ(error.category, PortErrorCategory::kDecode);
  }
}

void ExpectOnlyDocumentedErrors(const DecodeOutput& output) {
  EXPECT_FALSE(output.timed_out);
  for (const PortError& error : output.errors) {
    ExpectDocumentedError(error);
  }
  const bool ended_fatally =
      !output.errors.empty() &&
      output.errors.back().recovery != RecoveryHint::kTransient;
  EXPECT_TRUE(output.end_of_stream || ended_fatally);
}

class CorruptionTest : public ::testing::TestWithParam<Mutation> {};

TEST_P(CorruptionTest, CorruptSamplesProduceErrorsAndNeverCrash) {
  const Mutation mutation = GetParam();
  const ClipStream clean = Load(mutation.file, mutation.type);
  decode_test::DeterministicRandom random(0x5eed);
  for (int iteration = 0; iteration < 24; ++iteration) {
    ClipStream stream = clean;
    decode_test::CorruptSamples(stream, random);
    const Session session(mutation.decoder, stream, Threads(1));
    ASSERT_TRUE(session.Status().ok());
    ExpectOnlyDocumentedErrors(session.Run(stream.samples));
  }
}

INSTANTIATE_TEST_SUITE_P(Fixtures, CorruptionTest,
                         ::testing::ValuesIn(kMutations), [](const auto& info) {
                           return FixtureName(info.param.file);
                         });

TEST(CorruptionDetailTest, AMalformedSampleIsADataLossErrorWithATransientHint) {
  const ClipStream stream = Load("flac.flac", StreamType::kAudio);
  const Session session("ffmpeg.flac", stream);
  ASSERT_TRUE(session.Status().ok());
  std::vector<EncodedSample> samples = stream.samples;
  samples.at(2).data = SharedBytes::Copy(std::vector<uint8_t>(64, 0xA5));
  const DecodeOutput output = session.Run(samples);
  EXPECT_TRUE(output.end_of_stream);
  ASSERT_FALSE(output.errors.empty());
  EXPECT_EQ(output.errors.front().status.code(), absl::StatusCode::kDataLoss);
  EXPECT_EQ(output.errors.front().recovery, RecoveryHint::kTransient);
  EXPECT_THAT(std::string(output.errors.front().status.message()),
              ::testing::StartsWith("LUX-3001"));
}

constexpr int32_t kPcmRate = 48000;
constexpr int32_t kPcmChannels = 2;

size_t PcmSampleBytes(SampleFormat format) {
  if (format == SampleFormat::kU8) {
    return 1;
  }
  return format == SampleFormat::kS16 ? 2 : 4;
}

std::string PcmFormatName(SampleFormat format) {
  if (format == SampleFormat::kU8) {
    return "U8";
  }
  if (format == SampleFormat::kS16) {
    return "S16";
  }
  return format == SampleFormat::kS32 ? "S32" : "F32";
}

std::vector<uint8_t> PcmPattern(size_t bytes) {
  std::vector<uint8_t> data(bytes);
  for (size_t index = 0; index < bytes; ++index) {
    data[index] = static_cast<uint8_t>((index * 37 + 11) & 0xFF);
  }
  return data;
}

ClipStream PcmClip(SampleFormat format, std::span<const uint8_t> bytes,
                   size_t frames_per_sample) {
  const Rational period = Rational::Create(1, kPcmRate).value_or(Rational());
  ClipStream clip;
  clip.info.track_id = 1;
  clip.info.codec = CodecId::kPcm;
  clip.info.time_base = period;
  clip.info.format = AudioInfo{.sample_rate = kPcmRate,
                               .channel_count = kPcmChannels,
                               .channel_mask = 0x3,
                               .sample_format = format};
  const size_t frame_bytes = PcmSampleBytes(format) * kPcmChannels;
  const size_t step = frames_per_sample * frame_bytes;
  int64_t frame = 0;
  for (size_t offset = 0; offset < bytes.size(); offset += step) {
    const std::span<const uint8_t> block =
        bytes.subspan(offset, std::min(step, bytes.size() - offset));
    const auto frames = static_cast<int64_t>(block.size() / frame_bytes);
    EncodedSample sample;
    sample.track_id = clip.info.track_id;
    sample.data = SharedBytes::Copy(block);
    sample.pts = {.value = frame, .time_base = period};
    sample.dts = sample.pts;
    sample.duration = {.value = frames, .time_base = period};
    sample.key_frame = true;
    clip.samples.push_back(std::move(sample));
    frame += frames;
  }
  return clip;
}

std::vector<uint8_t> AllPcm(const std::vector<DecodedAudioBuffer>& audio) {
  std::vector<uint8_t> all;
  for (const DecodedAudioBuffer& buffer : audio) {
    const std::vector<uint8_t> pcm = decode_test::InterleavedPcm(buffer);
    all.insert(all.end(), pcm.begin(), pcm.end());
  }
  return all;
}

class PcmDecodeTest : public ::testing::TestWithParam<SampleFormat> {};

TEST_P(PcmDecodeTest, DeliversTheSamplesUnchanged) {
  const SampleFormat format = GetParam();
  const size_t frame_bytes = PcmSampleBytes(format) * kPcmChannels;
  const std::vector<uint8_t> input = PcmPattern(2500 * frame_bytes);
  const ClipStream clip = PcmClip(format, input, 1024);
  ASSERT_EQ(clip.samples.size(), 3U);
  const Session session("ffmpeg.pcm", clip);
  ASSERT_TRUE(session.Status().ok()) << session.Status();
  const DecodeOutput output = session.Run(clip.samples);
  EXPECT_FALSE(output.timed_out);
  EXPECT_TRUE(output.end_of_stream);
  EXPECT_THAT(output.errors, IsEmpty());
  ASSERT_FALSE(output.audio.empty());
  EXPECT_EQ(TotalSamples(output.audio), 2500);
  EXPECT_EQ(AllPcm(output.audio), input);
  for (const DecodedAudioBuffer& buffer : output.audio) {
    EXPECT_EQ(buffer.format, format);
    EXPECT_EQ(buffer.sample_rate, kPcmRate);
    EXPECT_EQ(buffer.channel_count, kPcmChannels);
    EXPECT_EQ(buffer.channel_mask, 0x3U);
  }
  EXPECT_EQ(output.audio.front().presentation_time, MediaTime::Zero());
}

TEST_P(PcmDecodeTest, DropsTheFramesAnEditListTrims) {
  const SampleFormat format = GetParam();
  const size_t frame_bytes = PcmSampleBytes(format) * kPcmChannels;
  const std::vector<uint8_t> input = PcmPattern(300 * frame_bytes);
  ClipStream clip = PcmClip(format, input, 100);
  ASSERT_EQ(clip.samples.size(), 3U);
  const Rational period = clip.info.time_base;
  clip.samples.front().trim_start = {.value = 10, .time_base = period};
  clip.samples.back().trim_end = {.value = 20, .time_base = period};
  const Session session("ffmpeg.pcm", clip);
  ASSERT_TRUE(session.Status().ok()) << session.Status();
  const DecodeOutput output = session.Run(clip.samples);
  EXPECT_THAT(output.errors, IsEmpty());
  EXPECT_EQ(TotalSamples(output.audio), 270);
  const std::span<const uint8_t> kept(input);
  const std::span<const uint8_t> expected =
      kept.subspan(10 * frame_bytes, 270 * frame_bytes);
  EXPECT_EQ(AllPcm(output.audio),
            std::vector<uint8_t>(expected.begin(), expected.end()));
}

INSTANTIATE_TEST_SUITE_P(
    CanonicalFormats, PcmDecodeTest,
    ::testing::Values(SampleFormat::kU8, SampleFormat::kS16, SampleFormat::kS32,
                      SampleFormat::kF32),
    [](const auto& info) { return PcmFormatName(info.param); });

TEST(PcmDecoderTest, RefusesALayoutChangeInPlaceWithUnimplemented) {
  const std::vector<uint8_t> input = PcmPattern(64);
  const ClipStream clip = PcmClip(SampleFormat::kS16, input, 4);
  AudioInfo other_format = std::get<AudioInfo>(clip.info.format);
  other_format.sample_format = SampleFormat::kF32;
  AudioInfo other_channels = std::get<AudioInfo>(clip.info.format);
  other_channels.channel_count = 1;
  AudioInfo other_rate = std::get<AudioInfo>(clip.info.format);
  other_rate.sample_rate = kPcmRate * 2;
  for (const AudioInfo& layout : {other_format, other_channels, other_rate}) {
    const Session session("ffmpeg.pcm", clip);
    auto change = std::make_shared<StreamInfo>(clip.info);
    change->format = layout;
    ExpectChangeRefused(session, clip, change);
  }
}

TEST(PcmDecoderTest, RefusesAStreamWithoutAnInterleavedFormat) {
  for (const SampleFormat format :
       {SampleFormat::kUnknown, SampleFormat::kS16Planar,
        SampleFormat::kF32Planar}) {
    const std::vector<uint8_t> input = PcmPattern(64);
    const ClipStream clip = PcmClip(format, input, 4);
    const Session session("ffmpeg.pcm", clip);
    EXPECT_EQ(session.Status().code(), absl::StatusCode::kInvalidArgument);
  }
}

TEST(AlacDecoderTest, AcceptsTheConfigurationAsTheDemuxerCarriesIt) {
  ClipStream clip = Load("alac.m4a", StreamType::kAudio);
  const std::span<const uint8_t> carried = clip.info.codec_config.span();
  const std::vector<uint8_t> stored(carried.begin(), carried.end());
  const std::span<const uint8_t> atom(stored);
  ASSERT_EQ(atom.size(), 36U);
  const auto reference = decode_test::ReferenceDecode(clip);
  ASSERT_TRUE(reference.ok());
  for (const std::span<const uint8_t> config :
       {atom, atom.subspan(8), atom.subspan(12)}) {
    clip.info.codec_config = SharedBytes::Copy(config);
    const Session session("ffmpeg.alac", clip);
    ASSERT_TRUE(session.Status().ok()) << session.Status();
    const DecodeOutput output = session.Run(clip.samples);
    EXPECT_THAT(output.errors, IsEmpty());
    EXPECT_EQ(TotalSamples(output.audio), 48000);
    EXPECT_EQ(Digests(output.audio), Digests(reference->audio));
  }
}

TEST(AlacDecoderTest, RefusesAStreamWithoutAUsableConfiguration) {
  ClipStream clip = Load("alac.m4a", StreamType::kAudio);
  clip.info.codec_config = SharedBytes();
  EXPECT_FALSE(Session("ffmpeg.alac", clip).Status().ok());
  clip.info.codec_config = SharedBytes::Copy(std::vector<uint8_t>(28, 0));
  EXPECT_FALSE(Session("ffmpeg.alac", clip).Status().ok());
}

}
}
