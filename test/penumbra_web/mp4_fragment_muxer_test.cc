#include "penumbra/web/mse/mp4_fragment_muxer.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <ios>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/encryption_info.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/web/mse/fragment_muxer.h"
#include "penumbra/web/mse/mse_player.h"
#include "umbra/demux/demuxer.h"
#include "umbra/demux/mp4_demuxer.h"
#include "umbra/demux/packed_audio_demuxer.h"
#include "umbra/demux/ts_demuxer.h"

namespace penumbra::web {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;

constexpr std::string_view kAvcCHex =
    "01640028ffe1001b67640028acd940780227e5c044000003000400000300c03c60c65801"
    "000668ebe3cb22c0fdf8f800";
constexpr std::string_view kHvcCHex =
    "01016000000090000000000078f000fcfdf8f800000f03a00001001840010c01ffff0160"
    "00000300900000030000030078959809a10001002a420101016000000300900000030000"
    "030078a003c08010e596566924caf0168080000003008000000c04a2000100074401c172"
    "b46240";

constexpr Rational kTicks = Rational::Of(1, 90000);

std::vector<uint8_t> FromHex(std::string_view hex) {
  std::vector<uint8_t> bytes;
  for (size_t i = 0; i + 1 < hex.size(); i += 2) {
    bytes.push_back(static_cast<uint8_t>(
        std::stoi(std::string(hex.substr(i, 2)), nullptr, 16)));
  }
  return bytes;
}

class Collector final : public umbra::demux::DemuxerOutput {
 public:
  void OnStreams(std::vector<StreamInfo> declared) override {
    streams = std::move(declared);
  }
  void OnMetadataStream(
      [[maybe_unused]] const umbra::demux::MetadataStreamInfo& info) override {}
  void OnSeekMap([[maybe_unused]] std::shared_ptr<const umbra::demux::SeekMap>
                     map) override {}
  void OnSample(EncodedSample sample) override {
    samples.push_back(std::move(sample));
  }
  void OnTimedMetadata(
      [[maybe_unused]] umbra::demux::TimedMetadataItem item) override {}
  void OnProducerReferenceTime(
      [[maybe_unused]] const umbra::demux::ProducerReferenceTime& reference)
      override {}

  std::vector<StreamInfo> streams;
  std::vector<EncodedSample> samples;
};

StreamInfo VideoStream(CodecId codec = CodecId::kH264,
                       NalUnitFraming framing = NalUnitFraming::kAnnexB) {
  StreamInfo stream;
  stream.track_id = 1;
  stream.codec = codec;
  stream.codec_string =
      codec == CodecId::kH264 ? "avc1.640028" : "hvc1.1.6.L93.B0";
  stream.codec_config = SharedBytes::Adopt(
      FromHex(codec == CodecId::kH264 ? kAvcCHex : kHvcCHex));
  stream.nal_unit_framing = framing;
  stream.nal_length_size = 4;
  stream.time_base = kTicks;
  stream.format = VideoInfo{.coded_width = 1920,
                            .coded_height = 1080,
                            .display_width = 1920,
                            .display_height = 1080,
                            .sample_aspect_ratio = Rational::Of(1, 1),
                            .frame_rate = Rational::Of(30, 1),
                            .color = {},
                            .hdr_static_metadata = {},
                            .dolby_vision = std::nullopt,
                            .rotation = VideoRotation::kNone};
  return stream;
}

StreamInfo AudioStream(AacFraming framing = AacFraming::kAdts) {
  StreamInfo stream;
  stream.track_id = 2;
  stream.codec = CodecId::kAac;
  stream.codec_string = "mp4a.40.2";
  stream.codec_config = SharedBytes::Adopt({0x12, 0x10});
  stream.aac_framing = framing;
  stream.time_base = Rational::Of(1, 44100);
  stream.language = "eng";
  stream.format = AudioInfo{.sample_rate = 44100,
                            .channel_count = 2,
                            .channel_mask = 0,
                            .sample_format = SampleFormat::kUnknown};
  return stream;
}

StreamInfo Mp3Stream(int32_t sample_rate) {
  StreamInfo stream;
  stream.track_id = 2;
  stream.codec = CodecId::kMp3;
  stream.codec_string = "mp3";
  stream.time_base = *Rational::Create(1, sample_rate);
  stream.format = AudioInfo{.sample_rate = sample_rate,
                            .channel_count = 2,
                            .channel_mask = 0,
                            .sample_format = SampleFormat::kUnknown};
  return stream;
}

EncodedSample Sample(const StreamInfo& stream, int64_t dts, int64_t pts,
                     int64_t duration, bool key, std::vector<uint8_t> data) {
  EncodedSample sample;
  sample.track_id = stream.track_id;
  sample.data = SharedBytes::Adopt(std::move(data));
  sample.pts = {.value = pts, .time_base = stream.time_base};
  sample.dts = {.value = dts, .time_base = stream.time_base};
  sample.duration = {.value = duration, .time_base = stream.time_base};
  sample.key_frame = key;
  return sample;
}

std::vector<uint8_t> AnnexB(const std::vector<std::vector<uint8_t>>& units,
                            bool four_byte_codes = true) {
  std::vector<uint8_t> bytes;
  for (const auto& unit : units) {
    if (four_byte_codes) {
      bytes.push_back(0);
    }
    bytes.insert(bytes.end(), {0, 0, 1});
    bytes.insert(bytes.end(), unit.begin(), unit.end());
  }
  return bytes;
}

std::vector<uint8_t> Adts(const std::vector<uint8_t>& raw, bool crc = false) {
  const size_t header = crc ? 9 : 7;
  const size_t length = raw.size() + header;
  std::vector<uint8_t> frame = {
      0xFF,
      static_cast<uint8_t>(crc ? 0xF0 : 0xF1),
      0x50,
      static_cast<uint8_t>(0x80 | ((length >> 11) & 0x03)),
      static_cast<uint8_t>((length >> 3) & 0xFF),
      static_cast<uint8_t>(((length & 0x07) << 5) | 0x1F),
      0xFC};
  if (crc) {
    frame.insert(frame.end(), {0x00, 0x00});
  }
  frame.insert(frame.end(), raw.begin(), raw.end());
  return frame;
}

std::unique_ptr<FragmentMuxer> MakeMuxer(
    const StreamInfo& stream, TimeDelta bias = TimeDelta::FromSeconds(10)) {
  auto created = CreateMp4FragmentMuxerFactory()->Create(
      {.stream = stream, .decode_bias = bias});
  EXPECT_TRUE(created.ok()) << created.status();
  return created.ok() ? *std::move(created) : nullptr;
}

std::vector<uint8_t> Concatenate(const std::vector<SharedBytes>& parts) {
  std::vector<uint8_t> bytes;
  for (const SharedBytes& part : parts) {
    bytes.insert(bytes.end(), part.span().begin(), part.span().end());
  }
  return bytes;
}

void Drain(umbra::demux::Demuxer& demuxer, const std::vector<uint8_t>& bytes) {
  demuxer.SetSourceInfo(bytes.size(), false);
  ASSERT_TRUE(demuxer.Append(0, SharedBytes::Copy(bytes)).ok());
  demuxer.EndOfInput();
  for (int i = 0; i < 10000; ++i) {
    auto step = demuxer.Step();
    ASSERT_TRUE(step.ok()) << step.status();
    if (step->kind == umbra::demux::StepKind::kEndOfStream) {
      return;
    }
  }
  FAIL() << "the demuxer did not finish";
}

void Demux(const std::vector<uint8_t>& bytes, Collector& output) {
  umbra::demux::Mp4Demuxer demuxer(output);
  Drain(demuxer, bytes);
}

constexpr int64_t kBias = int64_t{10} * 90000;

TEST(Mp4FragmentMuxerTest, VideoRoundTripsThroughTheDemuxer) {
  const StreamInfo stream = VideoStream();
  auto muxer = MakeMuxer(stream);
  ASSERT_NE(muxer, nullptr);
  EXPECT_EQ(muxer->MimeType(), "video/mp4; codecs=\"avc1.640028\"");
  std::vector<EncodedSample> samples = {
      Sample(stream, 0, 6000, 3000, true, AnnexB({{0x65, 1, 2, 3}, {0x06, 9}})),
      Sample(stream, 3000, 12000, 3000, false, AnnexB({{0x41, 4, 5}})),
      Sample(stream, 6000, 9000, 3000, false, AnnexB({{0x01, 6}}, false)),
  };
  auto init = muxer->InitializationSegment();
  ASSERT_TRUE(init.ok()) << init.status();
  auto media = muxer->MediaSegment(samples);
  ASSERT_TRUE(media.ok()) << media.status();
  Collector output;
  Demux(Concatenate({*init, media->bytes}), output);
  ASSERT_EQ(output.streams.size(), 1U);
  EXPECT_EQ(output.streams[0].codec, CodecId::kH264);
  EXPECT_EQ(output.streams[0].codec_string, "avc1.640028");
  EXPECT_EQ(output.streams[0].codec_config.size(), stream.codec_config.size());
  const auto& video = std::get<VideoInfo>(output.streams[0].format);
  EXPECT_EQ(video.coded_width, 1920);
  EXPECT_EQ(video.display_height, 1080);
  ASSERT_EQ(output.samples.size(), 3U);
  EXPECT_EQ(output.samples[0].dts.value, kBias);
  EXPECT_EQ(output.samples[0].pts.value, kBias + 6000);
  EXPECT_EQ(output.samples[1].dts.value, kBias + 3000);
  EXPECT_EQ(output.samples[1].pts.value, kBias + 12000);
  EXPECT_EQ(output.samples[2].pts.value, kBias + 9000);
  EXPECT_TRUE(output.samples[0].key_frame);
  EXPECT_FALSE(output.samples[1].key_frame);
  EXPECT_EQ(output.samples[0].duration.value, 3000);
  EXPECT_THAT(std::vector<uint8_t>(output.samples[0].data.span().begin(),
                                   output.samples[0].data.span().end()),
              ElementsAre(0, 0, 0, 4, 0x65, 1, 2, 3, 0, 0, 0, 2, 0x06, 9));
  EXPECT_THAT(std::vector<uint8_t>(output.samples[2].data.span().begin(),
                                   output.samples[2].data.span().end()),
              ElementsAre(0, 0, 0, 2, 0x01, 6));
  EXPECT_EQ(media->start, MediaTime::FromMicroseconds(66667));
  EXPECT_EQ(media->end, MediaTime::FromMicroseconds(166667));
  EXPECT_THAT(media->random_access_points,
              ElementsAre(MediaTime::FromMicroseconds(66667)));
}

std::array<uint32_t, 9> TrackMatrix(std::span<const uint8_t> init) {
  constexpr std::array<uint8_t, 4> kTkhd = {'t', 'k', 'h', 'd'};
  constexpr size_t kMatrixOffset = 44;
  const auto found = std::ranges::search(init, kTkhd);
  std::array<uint32_t, 9> matrix{};
  const size_t start =
      static_cast<size_t>(found.begin() - init.begin()) + kMatrixOffset;
  if (found.empty() || init.size() < start + (matrix.size() * 4)) {
    ADD_FAILURE() << "the initialisation segment has no whole tkhd box";
    return matrix;
  }
  for (size_t term = 0; term < matrix.size(); ++term) {
    const std::span<const uint8_t> word = init.subspan(start + (term * 4), 4);
    matrix.at(term) = (static_cast<uint32_t>(word[0]) << 24) |
                      (static_cast<uint32_t>(word[1]) << 16) |
                      (static_cast<uint32_t>(word[2]) << 8) |
                      static_cast<uint32_t>(word[3]);
  }
  return matrix;
}

TEST(Mp4FragmentMuxerTest, TheTrackMatrixCarriesTheRotation) {
  for (const VideoRotation rotation :
       {VideoRotation::kNone, VideoRotation::k90, VideoRotation::k180,
        VideoRotation::k270}) {
    SCOPED_TRACE(VideoRotationDegrees(rotation));
    StreamInfo stream = VideoStream();
    std::get<VideoInfo>(stream.format).rotation = rotation;
    auto muxer = MakeMuxer(stream);
    ASSERT_NE(muxer, nullptr);
    std::vector<EncodedSample> samples = {
        Sample(stream, 0, 0, 3000, true, AnnexB({{0x65, 1, 2, 3}}))};
    auto init = muxer->InitializationSegment();
    ASSERT_TRUE(init.ok()) << init.status();
    auto media = muxer->MediaSegment(samples);
    ASSERT_TRUE(media.ok()) << media.status();
    Collector output;
    Demux(Concatenate({*init, media->bytes}), output);
    ASSERT_EQ(output.streams.size(), 1U);
    const auto& video = std::get<VideoInfo>(output.streams[0].format);
    EXPECT_EQ(video.rotation, rotation);
    EXPECT_EQ(video.display_width, 1920);
    EXPECT_EQ(video.display_height, 1080);
  }
}

TEST(Mp4FragmentMuxerTest, ARotatedTrackMatrixKeepsThePictureInView) {
  constexpr uint32_t kOne = 0x00010000;
  constexpr uint32_t kMinusOne = 0xFFFF0000;
  constexpr uint32_t kWidth = uint32_t{1920} << 16;
  constexpr uint32_t kHeight = uint32_t{1080} << 16;
  constexpr uint32_t kUnit = 0x40000000;
  const auto matrix_of = [](VideoRotation rotation) {
    StreamInfo stream = VideoStream();
    std::get<VideoInfo>(stream.format).rotation = rotation;
    auto muxer = MakeMuxer(stream);
    auto init = muxer->InitializationSegment();
    EXPECT_TRUE(init.ok()) << init.status();
    return init.ok() ? TrackMatrix(init->span()) : std::array<uint32_t, 9>{};
  };
  EXPECT_THAT(matrix_of(VideoRotation::kNone),
              ElementsAre(kOne, 0, 0, 0, kOne, 0, 0, 0, kUnit));
  EXPECT_THAT(matrix_of(VideoRotation::k90),
              ElementsAre(0, kOne, 0, kMinusOne, 0, 0, kHeight, 0, kUnit));
  EXPECT_THAT(
      matrix_of(VideoRotation::k180),
      ElementsAre(kMinusOne, 0, 0, 0, kMinusOne, 0, kWidth, kHeight, kUnit));
  EXPECT_THAT(matrix_of(VideoRotation::k270),
              ElementsAre(0, kMinusOne, 0, kOne, 0, 0, 0, kWidth, kUnit));
}

TEST(Mp4FragmentMuxerTest, LengthPrefixedSamplesPassThroughUnchanged) {
  const StreamInfo stream =
      VideoStream(CodecId::kH264, NalUnitFraming::kLengthPrefixed);
  auto muxer = MakeMuxer(stream);
  const std::vector<uint8_t> data = {0, 0, 0, 3, 0x65, 7, 8};
  auto init = muxer->InitializationSegment();
  auto media = muxer->MediaSegment(
      std::vector<EncodedSample>{Sample(stream, 0, 0, 3000, true, data)});
  ASSERT_TRUE(init.ok() && media.ok());
  Collector output;
  Demux(Concatenate({*init, media->bytes}), output);
  ASSERT_EQ(output.samples.size(), 1U);
  EXPECT_EQ(std::vector<uint8_t>(output.samples[0].data.span().begin(),
                                 output.samples[0].data.span().end()),
            data);
}

TEST(Mp4FragmentMuxerTest, HevcUsesTheHvcCRecord) {
  const StreamInfo stream = VideoStream(CodecId::kHevc);
  auto muxer = MakeMuxer(stream);
  EXPECT_EQ(muxer->MimeType(), "video/mp4; codecs=\"hvc1.1.6.L93.B0\"");
  auto init = muxer->InitializationSegment();
  auto media = muxer->MediaSegment(std::vector<EncodedSample>{
      Sample(stream, 0, 0, 3000, true, AnnexB({{0x26, 1, 2}}))});
  ASSERT_TRUE(init.ok() && media.ok());
  Collector output;
  Demux(Concatenate({*init, media->bytes}), output);
  ASSERT_EQ(output.streams.size(), 1U);
  EXPECT_EQ(output.streams[0].codec, CodecId::kHevc);
  ASSERT_EQ(output.samples.size(), 1U);
  EXPECT_EQ(output.samples[0].data.size(), 7U);
}

TEST(Mp4FragmentMuxerTest, AdtsHeadersAreStrippedAndTheConfigurationKept) {
  const StreamInfo stream = AudioStream();
  auto muxer = MakeMuxer(stream);
  EXPECT_EQ(muxer->MimeType(), "audio/mp4; codecs=\"mp4a.40.2\"");
  std::vector<EncodedSample> samples = {
      Sample(stream, 0, 0, 1024, true, Adts({1, 2, 3})),
      Sample(stream, 1024, 1024, 1024, true, Adts({4, 5}, true)),
  };
  auto init = muxer->InitializationSegment();
  auto media = muxer->MediaSegment(samples);
  ASSERT_TRUE(init.ok() && media.ok());
  Collector output;
  Demux(Concatenate({*init, media->bytes}), output);
  ASSERT_EQ(output.streams.size(), 1U);
  EXPECT_EQ(output.streams[0].codec, CodecId::kAac);
  EXPECT_EQ(output.streams[0].language, "eng");
  const auto& audio = std::get<AudioInfo>(output.streams[0].format);
  EXPECT_EQ(audio.sample_rate, 44100);
  EXPECT_EQ(audio.channel_count, 2);
  const std::span<const uint8_t> config = output.streams[0].codec_config.span();
  EXPECT_THAT(std::vector<uint8_t>(config.begin(), config.end()),
              ElementsAre(0x12, 0x10));
  ASSERT_EQ(output.samples.size(), 2U);
  EXPECT_EQ(output.samples[0].data.size(), 3U);
  EXPECT_EQ(output.samples[1].data.size(), 2U);
  EXPECT_EQ(output.samples[1].dts.value, (10 * 44100) + 1024);
  EXPECT_EQ(media->random_access_points.size(), 2U);
}

TEST(Mp4FragmentMuxerTest, Mp3FramesAreCarriedWholeWithAnMpegAudioDescriptor) {
  const StreamInfo stream = Mp3Stream(44100);
  auto muxer = MakeMuxer(stream);
  ASSERT_NE(muxer, nullptr);
  EXPECT_EQ(muxer->MimeType(), "audio/mp4; codecs=\"mp4a.6B\"");
  const std::vector<uint8_t> first = {0xFF, 0xFB, 0x90, 0x64, 1, 2, 3};
  const std::vector<uint8_t> second = {0xFF, 0xFB, 0x90, 0x64, 4, 5};
  std::vector<EncodedSample> samples = {
      Sample(stream, 0, 0, 1152, true, first),
      Sample(stream, 1152, 1152, 1152, true, second),
  };
  auto init = muxer->InitializationSegment();
  auto media = muxer->MediaSegment(samples);
  ASSERT_TRUE(init.ok()) << init.status();
  ASSERT_TRUE(media.ok()) << media.status();
  Collector output;
  Demux(Concatenate({*init, media->bytes}), output);
  ASSERT_EQ(output.streams.size(), 1U);
  EXPECT_EQ(output.streams[0].codec, CodecId::kMp3);
  EXPECT_EQ(output.streams[0].codec_string, "mp4a.6B");
  EXPECT_TRUE(output.streams[0].codec_config.empty());
  EXPECT_EQ(std::get<AudioInfo>(output.streams[0].format).sample_rate, 44100);
  ASSERT_EQ(output.samples.size(), 2U);
  const std::span<const uint8_t> carried = output.samples[0].data.span();
  EXPECT_EQ(std::vector<uint8_t>(carried.begin(), carried.end()), first);
  EXPECT_EQ(output.samples[1].data.size(), second.size());
  EXPECT_EQ(output.samples[1].dts.value, (10 * 44100) + 1152);
  EXPECT_EQ(media->random_access_points.size(), 2U);
}

TEST(Mp4FragmentMuxerTest, LowSampleRateMp3UsesTheMpeg2AudioDescriptor) {
  const StreamInfo stream = Mp3Stream(22050);
  auto muxer = MakeMuxer(stream);
  ASSERT_NE(muxer, nullptr);
  EXPECT_EQ(muxer->MimeType(), "audio/mp4; codecs=\"mp4a.69\"");
  std::vector<EncodedSample> samples = {
      Sample(stream, 0, 0, 576, true, {0xFF, 0xF3, 0x50, 0xC4, 1}),
  };
  auto init = muxer->InitializationSegment();
  auto media = muxer->MediaSegment(samples);
  ASSERT_TRUE(init.ok() && media.ok());
  Collector output;
  Demux(Concatenate({*init, media->bytes}), output);
  ASSERT_EQ(output.streams.size(), 1U);
  EXPECT_EQ(output.streams[0].codec, CodecId::kMp3);
  EXPECT_EQ(output.streams[0].codec_string, "mp4a.69");
}

TEST(Mp4FragmentMuxerTest, LargeAudioConfigurationsKeepAValidDescriptorLength) {
  StreamInfo stream = AudioStream();
  std::vector<uint8_t> config(300, 0);
  config[0] = 0x12;
  config[1] = 0x10;
  stream.codec_config = SharedBytes::Adopt(std::vector<uint8_t>(config));
  auto muxer = MakeMuxer(stream);
  auto init = muxer->InitializationSegment();
  auto media = muxer->MediaSegment(std::vector<EncodedSample>{
      Sample(stream, 0, 0, 1024, true, Adts({1, 2, 3}))});
  ASSERT_TRUE(init.ok() && media.ok());
  Collector output;
  Demux(Concatenate({*init, media->bytes}), output);
  ASSERT_EQ(output.streams.size(), 1U);
  const std::span<const uint8_t> parsed = output.streams[0].codec_config.span();
  EXPECT_EQ(std::vector<uint8_t>(parsed.begin(), parsed.end()), config);
}

TEST(Mp4FragmentMuxerTest, AdtsFramesWithSeveralRawBlocksAreRejected) {
  const StreamInfo stream = AudioStream();
  auto muxer = MakeMuxer(stream);
  std::vector<uint8_t> frame = Adts({1, 2, 3});
  frame[6] = 0xFD;
  auto media = muxer->MediaSegment(
      std::vector<EncodedSample>{Sample(stream, 0, 0, 1024, true, frame)});
  EXPECT_EQ(media.status().code(), absl::StatusCode::kInvalidArgument);
}

TEST(Mp4FragmentMuxerTest, TrailingZeroBytesAreNotPartOfTheLastNalUnit) {
  const StreamInfo video = VideoStream();
  auto muxer = MakeMuxer(video);
  std::vector<uint8_t> unit = AnnexB({{0x65, 0x88}});
  unit.insert(unit.end(), {0x00, 0x00});
  auto init = muxer->InitializationSegment();
  auto media = muxer->MediaSegment(
      std::vector<EncodedSample>{Sample(video, 0, 0, 3000, true, unit)});
  ASSERT_TRUE(init.ok() && media.ok());
  Collector output;
  Demux(Concatenate({*init, media->bytes}), output);
  ASSERT_EQ(output.samples.size(), 1U);
  EXPECT_EQ(output.samples[0].data.size(), 6U);
}

TEST(Mp4FragmentMuxerTest, RawAacPassesThrough) {
  const StreamInfo stream = AudioStream(AacFraming::kRaw);
  auto muxer = MakeMuxer(stream);
  auto media = muxer->MediaSegment(std::vector<EncodedSample>{
      Sample(stream, 0, 0, 1024, true, {9, 9, 9, 9})});
  ASSERT_TRUE(media.ok()) << media.status();
  Collector output;
  Demux(Concatenate({*muxer->InitializationSegment(), media->bytes}), output);
  ASSERT_EQ(output.samples.size(), 1U);
  EXPECT_EQ(output.samples[0].data.size(), 4U);
}

StreamInfo OpusStream(std::vector<uint8_t> config, int channels = 2) {
  StreamInfo stream;
  stream.track_id = 2;
  stream.codec = CodecId::kOpus;
  stream.codec_string = "opus";
  stream.codec_config = SharedBytes::Adopt(std::move(config));
  stream.time_base = Rational::Of(1, 48000);
  stream.format = AudioInfo{.sample_rate = 48000,
                            .channel_count = channels,
                            .channel_mask = 0,
                            .sample_format = SampleFormat::kUnknown};
  return stream;
}

std::vector<uint8_t> OpusHead(uint8_t channels, uint8_t family = 0,
                              std::vector<uint8_t> table = {}) {
  std::vector<uint8_t> head = {'O',  'p',  'u',      's',  'H',   'e',  'a',
                               'd',  1,    channels, 0x38, 0x01,  0x80, 0xBB,
                               0x00, 0x00, 0xFE,     0xFF, family};
  head.insert(head.end(), table.begin(), table.end());
  return head;
}

std::vector<uint8_t> DemuxedConfig(const StreamInfo& stream,
                                   Collector& output) {
  auto muxer = MakeMuxer(stream);
  EXPECT_NE(muxer, nullptr);
  if (muxer == nullptr) {
    return {};
  }
  std::vector<EncodedSample> samples = {
      Sample(stream, 0, 0, 960, true, {1, 2, 3})};
  auto media = muxer->MediaSegment(samples);
  EXPECT_TRUE(media.ok()) << media.status();
  auto init = muxer->InitializationSegment();
  EXPECT_TRUE(init.ok()) << init.status();
  if (!media.ok() || !init.ok()) {
    return {};
  }
  Demux(Concatenate({*init, media->bytes}), output);
  if (output.streams.empty()) {
    return {};
  }
  const auto config = output.streams[0].codec_config.span();
  return {config.begin(), config.end()};
}

TEST(Mp4FragmentMuxerTest, OpusHeadFromMatroskaBecomesAnOpusSpecificBox) {
  Collector output;
  const std::vector<uint8_t> config =
      DemuxedConfig(OpusStream(OpusHead(1), 2), output);
  EXPECT_THAT(config, ElementsAre(0, 1, 0x01, 0x38, 0x00, 0x00, 0xBB, 0x80,
                                  0xFF, 0xFE, 0));
  ASSERT_EQ(output.streams.size(), 1U);
  EXPECT_EQ(output.streams[0].codec, CodecId::kOpus);
  EXPECT_EQ(std::get<AudioInfo>(output.streams[0].format).channel_count, 1);
}

TEST(Mp4FragmentMuxerTest, OpusHeadChannelMappingTablesAreCarried) {
  Collector output;
  const std::vector<uint8_t> config =
      DemuxedConfig(OpusStream(OpusHead(4, 1, {2, 2, 0, 1, 2, 3})), output);
  EXPECT_THAT(config, ElementsAre(0, 4, 0x01, 0x38, 0x00, 0x00, 0xBB, 0x80,
                                  0xFF, 0xFE, 1, 2, 2, 0, 1, 2, 3));
}

TEST(Mp4FragmentMuxerTest, OpusSpecificBoxesPassThroughUnchanged) {
  Collector output;
  const std::vector<uint8_t> dops = {0,    2,    0x01, 0x38, 0, 0,
                                     0xBB, 0x80, 0,    0,    0};
  EXPECT_EQ(DemuxedConfig(OpusStream(dops), output), dops);
  EXPECT_EQ(std::get<AudioInfo>(output.streams.at(0).format).channel_count, 2);
}

TEST(Mp4FragmentMuxerTest, InvalidOpusConfigurationsAreRejected) {
  const std::vector<std::vector<uint8_t>> invalid = {
      {},
      {0, 2, 1},
      {1, 2, 0x01, 0x38, 0, 0, 0xBB, 0x80, 0, 0, 0},
      {0, 0, 0x01, 0x38, 0, 0, 0xBB, 0x80, 0, 0, 0},
      {'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1, 2},
      OpusHead(0),
      OpusHead(3),
      OpusHead(2, 0, {0}),
      OpusHead(2, 1, {1, 1}),
      {'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 0x10, 2, 0x38, 0x01, 0x80, 0xBB,
       0x00, 0x00, 0xFE, 0xFF, 0},
  };
  for (const auto& config : invalid) {
    if (config.empty()) {
      continue;
    }
    EXPECT_FALSE(CreateMp4FragmentMuxerFactory()
                     ->Create({.stream = OpusStream(config),
                               .decode_bias = TimeDelta::Zero()})
                     .ok());
  }
}

TEST(Mp4FragmentMuxerTest, FlacMagicFromMatroskaBecomesADfLaBox) {
  StreamInfo stream = OpusStream({});
  stream.codec = CodecId::kFlac;
  stream.codec_string = "flac";
  std::vector<uint8_t> blocks = {0x80, 0x00, 0x00, 0x22, 0x10, 0x00, 0x10, 0x00,
                                 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0B, 0xB8,
                                 0x02, 0xF0, 0x00, 0x00, 0x00, 0x00};
  blocks.resize(blocks.size() + 16);
  std::vector<uint8_t> matroska = {'f', 'L', 'a', 'C'};
  matroska.insert(matroska.end(), blocks.begin(), blocks.end());
  stream.codec_config = SharedBytes::Adopt(matroska);
  Collector output;
  std::vector<uint8_t> expected = {0, 0, 0, 0};
  expected.insert(expected.end(), blocks.begin(), blocks.end());
  EXPECT_EQ(DemuxedConfig(stream, output), expected);
  Collector mp4;
  stream.codec_config = SharedBytes::Adopt(expected);
  EXPECT_EQ(DemuxedConfig(stream, mp4), expected);
  stream.codec_config = SharedBytes::Adopt({'f', 'L', 'a', 'C'});
  EXPECT_FALSE(
      CreateMp4FragmentMuxerFactory()
          ->Create({.stream = stream, .decode_bias = TimeDelta::Zero()})
          .ok());
}

TEST(Mp4FragmentMuxerTest, DiscontinuitiesStartAnotherFragment) {
  const StreamInfo stream =
      VideoStream(CodecId::kH264, NalUnitFraming::kLengthPrefixed);
  auto muxer = MakeMuxer(stream);
  const std::vector<uint8_t> data = {0, 0, 0, 1, 0x65};
  EncodedSample later = Sample(stream, 900000, 900000, 3000, true, data);
  later.discontinuity = true;
  std::vector<EncodedSample> samples = {
      Sample(stream, 0, 0, 3000, true, data),
      Sample(stream, 3000, 3000, 3000, false, data), later};
  auto media = muxer->MediaSegment(samples);
  ASSERT_TRUE(media.ok()) << media.status();
  Collector output;
  Demux(Concatenate({*muxer->InitializationSegment(), media->bytes}), output);
  ASSERT_EQ(output.samples.size(), 3U);
  EXPECT_EQ(output.samples[1].duration.value, 3000);
  EXPECT_EQ(output.samples[2].dts.value, kBias + 900000);
}

TEST(Mp4FragmentMuxerTest, SequenceNumbersAndDecodeTimesFollowEachSegment) {
  const StreamInfo stream =
      VideoStream(CodecId::kH264, NalUnitFraming::kLengthPrefixed);
  auto muxer = MakeMuxer(stream);
  const std::vector<uint8_t> data = {0, 0, 0, 1, 0x65};
  auto first = muxer->MediaSegment(
      std::vector<EncodedSample>{Sample(stream, 0, 0, 3000, true, data)});
  auto second = muxer->MediaSegment(
      std::vector<EncodedSample>{Sample(stream, 3000, 3000, 3000, true, data)});
  ASSERT_TRUE(first.ok() && second.ok());
  Collector output;
  Demux(Concatenate(
            {*muxer->InitializationSegment(), first->bytes, second->bytes}),
        output);
  ASSERT_EQ(output.samples.size(), 2U);
  EXPECT_EQ(output.samples[1].dts.value, kBias + 3000);
}

TEST(Mp4FragmentMuxerTest, MissingDurationsComeFromTheNextSample) {
  const StreamInfo stream =
      VideoStream(CodecId::kH264, NalUnitFraming::kLengthPrefixed);
  auto muxer = MakeMuxer(stream);
  const std::vector<uint8_t> data = {0, 0, 0, 1, 0x65};
  EncodedSample first = Sample(stream, 0, 0, 0, true, data);
  first.duration = {};
  EncodedSample second = Sample(stream, 3000, 3000, 0, false, data);
  second.duration = {};
  auto media = muxer->MediaSegment(std::vector<EncodedSample>{first, second});
  ASSERT_TRUE(media.ok()) << media.status();
  EXPECT_EQ(media->end, MediaTime::FromMicroseconds(66667));
  EncodedSample alone = Sample(stream, 0, 0, 0, true, data);
  alone.duration = {};
  EXPECT_EQ(
      muxer->MediaSegment(std::vector<EncodedSample>{alone}).status().code(),
      absl::StatusCode::kInvalidArgument);
}

TEST(Mp4FragmentMuxerTest, RejectsSamplesItCannotCarry) {
  const StreamInfo video = VideoStream();
  auto muxer = MakeMuxer(video);
  const auto fails = [&](std::vector<EncodedSample> samples,
                         absl::StatusCode code, std::string_view message) {
    auto result = muxer->MediaSegment(samples);
    ASSERT_FALSE(result.ok());
    EXPECT_EQ(result.status().code(), code);
    EXPECT_THAT(std::string(result.status().message()), HasSubstr(message));
  };
  fails({}, absl::StatusCode::kInvalidArgument, "needs samples");
  fails({Sample(video, 0, 0, 3000, true, {1, 2, 3})},
        absl::StatusCode::kInvalidArgument, "start code");
  fails({Sample(video, 0, 0, 3000, true, {})},
        absl::StatusCode::kInvalidArgument, "no data");
  fails({Sample(video, 0, 0, 3000, true, AnnexB({{0x65}})),
         Sample(video, -3000, -3000, 3000, false, AnnexB({{0x41}}))},
        absl::StatusCode::kInvalidArgument, "backwards");
  fails({Sample(video, -2000000, -2000000, 3000, true, AnnexB({{0x65}}))},
        absl::StatusCode::kInvalidArgument, "decode bias");
  fails({Sample(video, -1, std::numeric_limits<int64_t>::max(), 3000, true,
                AnnexB({{0x65}}))},
        absl::StatusCode::kInvalidArgument, "out of range");
  fails({Sample(video, 0, std::numeric_limits<int64_t>::min() + 1, 3000, true,
                AnnexB({{0x65}}))},
        absl::StatusCode::kInvalidArgument, "out of range");
  EncodedSample encrypted = Sample(video, 0, 0, 3000, true, AnnexB({{0x65}}));
  encrypted.encryption = EncryptionInfo{};
  fails({encrypted}, absl::StatusCode::kUnimplemented, "encrypted");
  EncodedSample untimed = Sample(video, 0, 0, 3000, true, AnnexB({{0x65}}));
  untimed.pts = {};
  untimed.dts = {};
  fails({untimed}, absl::StatusCode::kInvalidArgument, "timestamps");

  auto audio_muxer = MakeMuxer(AudioStream());
  const StreamInfo audio = AudioStream();
  auto bad = audio_muxer->MediaSegment(std::vector<EncodedSample>{
      Sample(audio, 0, 0, 1024, true, {1, 2, 3, 4, 5, 6, 7, 8})});
  EXPECT_EQ(bad.status().code(), absl::StatusCode::kInvalidArgument);
  std::vector<uint8_t> mismatched = Adts({1, 2, 3});
  mismatched.push_back(0);
  auto length = audio_muxer->MediaSegment(
      std::vector<EncodedSample>{Sample(audio, 0, 0, 1024, true, mismatched)});
  EXPECT_EQ(length.status().code(), absl::StatusCode::kInvalidArgument);
}

TEST(Mp4FragmentMuxerTest, NalUnitsLargerThanTheLengthFieldAreRejected) {
  StreamInfo stream = VideoStream();
  std::vector<uint8_t> record = FromHex(kAvcCHex);
  record[4] = 0xFC;
  stream.codec_config = SharedBytes::Adopt(std::move(record));
  auto muxer = MakeMuxer(stream);
  const std::vector<uint8_t> unit(300, 7);
  auto media = muxer->MediaSegment(std::vector<EncodedSample>{
      Sample(stream, 0, 0, 3000, true, AnnexB({unit}))});
  EXPECT_EQ(media.status().code(), absl::StatusCode::kInvalidArgument);
}

TEST(Mp4FragmentMuxerTest, TheFactoryRejectsStreamsItCannotDescribe) {
  auto factory = CreateMp4FragmentMuxerFactory();
  const auto code = [&](StreamInfo stream,
                        TimeDelta bias = TimeDelta::FromSeconds(1)) {
    return factory->Create({.stream = std::move(stream), .decode_bias = bias})
        .status()
        .code();
  };
  StreamInfo vorbis = AudioStream();
  vorbis.codec = CodecId::kVorbis;
  EXPECT_EQ(code(vorbis), absl::StatusCode::kUnimplemented);
  StreamInfo mp3 = Mp3Stream(44100);
  mp3.format = AudioInfo{};
  EXPECT_EQ(code(mp3), absl::StatusCode::kUnimplemented);
  StreamInfo text = AudioStream();
  text.format = TextInfo{};
  EXPECT_EQ(code(text), absl::StatusCode::kUnimplemented);
  StreamInfo no_string = VideoStream();
  no_string.codec_string.clear();
  EXPECT_EQ(code(no_string), absl::StatusCode::kInvalidArgument);
  StreamInfo no_config = VideoStream();
  no_config.codec_config = {};
  EXPECT_EQ(code(no_config), absl::StatusCode::kInvalidArgument);
  StreamInfo mismatched = VideoStream();
  mismatched.format = AudioInfo{};
  EXPECT_EQ(code(mismatched), absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(code(VideoStream(), TimeDelta::Infinite()),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(code(VideoStream()), absl::StatusCode::kOk);
}

TEST(Mp4FragmentMuxerTest, InBandParameterSetsUseTheInBandSampleEntry) {
  StreamInfo stream = VideoStream();
  stream.codec_string = "avc3.640028";
  auto muxer = MakeMuxer(stream);
  auto init = muxer->InitializationSegment();
  ASSERT_TRUE(init.ok());
  const std::string text(init->span().begin(), init->span().end());
  EXPECT_NE(text.find("avc3"), std::string::npos);
  EXPECT_EQ(text.find("avc1"), std::string::npos);
}

TEST(Mp4FragmentMuxerTest, TimescaleFollowsTheStreamTimeBase) {
  StreamInfo stream =
      VideoStream(CodecId::kH264, NalUnitFraming::kLengthPrefixed);
  stream.time_base = Rational::Of(1001, 30000);
  auto muxer = MakeMuxer(stream);
  const std::vector<uint8_t> data = {0, 0, 0, 1, 0x65};
  const EncodedSample sample = Sample(stream, 0, 0, 1, true, data);
  auto media = muxer->MediaSegment(std::vector<EncodedSample>{sample});
  ASSERT_TRUE(media.ok()) << media.status();
  Collector output;
  Demux(Concatenate({*muxer->InitializationSegment(), media->bytes}), output);
  ASSERT_EQ(output.samples.size(), 1U);
  EXPECT_EQ(output.samples[0].dts.time_base, *Rational::Create(1, 1000000));
  EXPECT_EQ(output.samples[0].dts.value, 10 * 1000000);
  EXPECT_EQ(output.samples[0].duration.value, 33367);
}

std::vector<uint8_t> ReadFiles(const std::vector<std::string>& paths) {
  std::vector<uint8_t> bytes;
  for (const std::string& path : paths) {
    std::ifstream file(std::string(LUX_TEST_DIR) + "/" + path,
                       std::ios::binary);
    EXPECT_TRUE(file.good()) << path;
    bytes.insert(bytes.end(), std::istreambuf_iterator<char>(file),
                 std::istreambuf_iterator<char>());
  }
  return bytes;
}

void Transmux(const StreamInfo& stream,
              const std::vector<EncodedSample>& samples, size_t per_grant,
              TimeDelta decode_bias, Collector& output) {
  auto muxer = MakeMuxer(stream, decode_bias);
  ASSERT_NE(muxer, nullptr);
  const auto initialization = muxer->InitializationSegment();
  ASSERT_TRUE(initialization.ok()) << initialization.status();
  std::vector<SharedBytes> parts{*initialization};
  const std::span<const EncodedSample> all(samples);
  for (size_t first = 0; first < all.size(); first += per_grant) {
    const auto media = muxer->MediaSegment(
        all.subspan(first, std::min(per_grant, all.size() - first)));
    ASSERT_TRUE(media.ok()) << media.status();
    parts.push_back(media->bytes);
  }
  Demux(Concatenate(parts), output);
}

struct TransportStream {
  std::string name;
  std::vector<std::string> segments;
};

class TsTransmuxSyncTest : public ::testing::TestWithParam<TransportStream> {};

TEST_P(TsTransmuxSyncTest, AudioAndVideoKeepTheirSourceTimestamps) {
  const std::vector<uint8_t> file = ReadFiles(GetParam().segments);
  Collector source;
  umbra::demux::TsDemuxer demuxer(source);
  ASSERT_NO_FATAL_FAILURE(Drain(demuxer, file));
  ASSERT_EQ(source.streams.size(), 2U);

  const MsePlayerOptions options;
  bool has_video = false;
  bool has_audio = false;
  for (const StreamInfo& stream : source.streams) {
    const bool video = std::holds_alternative<VideoInfo>(stream.format);
    has_video = has_video || video;
    has_audio = has_audio || std::holds_alternative<AudioInfo>(stream.format);
    std::vector<EncodedSample> samples;
    std::ranges::copy_if(source.samples, std::back_inserter(samples),
                         [&stream](const EncodedSample& sample) {
                           return sample.track_id == stream.track_id;
                         });
    ASSERT_FALSE(samples.empty());
    Collector output;
    ASSERT_NO_FATAL_FAILURE(Transmux(stream, samples,
                                     video ? options.video_samples_per_grant
                                           : options.audio_samples_per_grant,
                                     options.decode_bias, output));
    ASSERT_EQ(output.samples.size(), samples.size()) << stream.codec_string;

    const auto bias = ToTimestamp(options.decode_bias, stream.time_base,
                                  Rounding::kTowardZero);
    ASSERT_TRUE(bias.has_value());
    for (size_t index = 0; index < samples.size(); ++index) {
      const EncodedSample& before = samples[index];
      const EncodedSample& after = output.samples[index];
      ASSERT_EQ(after.pts.time_base, before.pts.time_base);
      ASSERT_EQ(after.dts.time_base, before.dts.time_base);
      ASSERT_EQ(after.pts.value - bias->value, before.pts.value)
          << stream.codec_string << " sample " << index;
      ASSERT_EQ(after.dts.value - bias->value, before.dts.value)
          << stream.codec_string << " sample " << index;
    }
  }
  EXPECT_TRUE(has_video);
  EXPECT_TRUE(has_audio);
}

INSTANTIATE_TEST_SUITE_P(
    Streams, TsTransmuxSyncTest,
    ::testing::Values(
        TransportStream{.name = "H264Aac",
                        .segments = {"umbra/demux/fixtures/h264_aac.ts"}},
        TransportStream{
            .name = "H264AacLateTimestamps",
            .segments = {"umbra/demux/fixtures/h264_aac_rebased.ts"}},
        TransportStream{.name = "HevcAc3",
                        .segments = {"umbra/demux/fixtures/hevc_ac3.ts"}},
        TransportStream{
            .name = "TwoHlsSegments",
            .segments = {"fixtures/web/mse_conformance/hls-ts-0.ts",
                         "fixtures/web/mse_conformance/hls-ts-1.ts"}}),
    [](const ::testing::TestParamInfo<TransportStream>& info) {
      return info.param.name;
    });

struct PackedAudioFile {
  std::string name;
  std::string path;
  umbra::demux::PackedAudioKind kind;
  CodecId codec;
};

class PackedAudioRemuxTest : public ::testing::TestWithParam<PackedAudioFile> {
};

std::unique_ptr<umbra::demux::Demuxer> PackedDemuxer(
    umbra::demux::PackedAudioKind kind, Collector& output) {
  switch (kind) {
    case umbra::demux::PackedAudioKind::kAdts:
      return std::make_unique<umbra::demux::AdtsDemuxer>(output);
    case umbra::demux::PackedAudioKind::kMp3:
      return std::make_unique<umbra::demux::Mp3Demuxer>(output);
    case umbra::demux::PackedAudioKind::kAc3:
      return std::make_unique<umbra::demux::Ac3Demuxer>(output);
    case umbra::demux::PackedAudioKind::kEac3:
      return std::make_unique<umbra::demux::Eac3Demuxer>(output);
  }
  return nullptr;
}

TEST_P(PackedAudioRemuxTest, FramesAndTimestampsSurviveTheRemux) {
  const std::vector<uint8_t> file = ReadFiles({GetParam().path});
  ASSERT_FALSE(file.empty());
  Collector source;
  const std::unique_ptr<umbra::demux::Demuxer> demuxer =
      PackedDemuxer(GetParam().kind, source);
  ASSERT_NE(demuxer, nullptr);
  ASSERT_NO_FATAL_FAILURE(Drain(*demuxer, file));
  ASSERT_EQ(source.streams.size(), 1U);
  const StreamInfo& stream = source.streams[0];
  ASSERT_EQ(stream.codec, GetParam().codec);
  ASSERT_FALSE(source.samples.empty());

  const MsePlayerOptions options;
  Collector output;
  ASSERT_NO_FATAL_FAILURE(Transmux(stream, source.samples,
                                   options.audio_samples_per_grant,
                                   options.decode_bias, output));
  ASSERT_EQ(output.streams.size(), 1U);
  EXPECT_EQ(output.streams[0].codec, GetParam().codec);
  EXPECT_EQ(std::get<AudioInfo>(output.streams[0].format).sample_rate,
            std::get<AudioInfo>(stream.format).sample_rate);
  ASSERT_EQ(output.samples.size(), source.samples.size());
  const auto bias =
      ToTimestamp(options.decode_bias, stream.time_base, Rounding::kTowardZero);
  ASSERT_TRUE(bias.has_value());
  for (size_t index = 0; index < source.samples.size(); ++index) {
    const EncodedSample& before = source.samples[index];
    const EncodedSample& after = output.samples[index];
    ASSERT_EQ(after.pts.value - bias->value, before.pts.value)
        << "sample " << index;
    const std::span<const uint8_t> original = before.data.span();
    const std::span<const uint8_t> carried = after.data.span();
    ASSERT_TRUE(std::ranges::equal(original, carried)) << "sample " << index;
  }
}

INSTANTIATE_TEST_SUITE_P(
    Files, PackedAudioRemuxTest,
    ::testing::Values(
        PackedAudioFile{.name = "Mp3",
                        .path = "fixtures/decode/mp3.mp3",
                        .kind = umbra::demux::PackedAudioKind::kMp3,
                        .codec = CodecId::kMp3},
        PackedAudioFile{.name = "PackedMp3WithId3",
                        .path = "umbra/demux/fixtures/packed_mp3.mp3",
                        .kind = umbra::demux::PackedAudioKind::kMp3,
                        .codec = CodecId::kMp3},
        PackedAudioFile{.name = "Ac3",
                        .path = "fixtures/decode/ac3.ac3",
                        .kind = umbra::demux::PackedAudioKind::kAc3,
                        .codec = CodecId::kAc3},
        PackedAudioFile{.name = "Eac3",
                        .path = "fixtures/decode/eac3.eac3",
                        .kind = umbra::demux::PackedAudioKind::kEac3,
                        .codec = CodecId::kEac3},
        PackedAudioFile{.name = "BrowserMp3",
                        .path = "fixtures/web/mse_conformance/audio.mp3",
                        .kind = umbra::demux::PackedAudioKind::kMp3,
                        .codec = CodecId::kMp3},
        PackedAudioFile{.name = "BrowserAc3",
                        .path = "fixtures/web/mse_conformance/audio.ac3",
                        .kind = umbra::demux::PackedAudioKind::kAc3,
                        .codec = CodecId::kAc3},
        PackedAudioFile{.name = "BrowserEac3",
                        .path = "fixtures/web/mse_conformance/audio.eac3",
                        .kind = umbra::demux::PackedAudioKind::kEac3,
                        .codec = CodecId::kEac3}),
    [](const ::testing::TestParamInfo<PackedAudioFile>& info) {
      return info.param.name;
    });

}
}
