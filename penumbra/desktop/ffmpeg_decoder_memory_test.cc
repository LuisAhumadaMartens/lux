#include <cstddef>
#include <cstdint>
#include <fstream>
#include <initializer_list>
#include <ios>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "penumbra/desktop/decode_session.h"
#include "penumbra/desktop/decode_test_util.h"
#include "penumbra/desktop/ffmpeg_decoder.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra/interface/stream_info.h"
#include "test_util.h"

#if defined(__APPLE__) || defined(__linux__)
#include <sys/resource.h>
#endif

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
using decode_test::EventCollector;
using decode_test::Load;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using umbra::codec::test_data::BitWriter;
using umbra::codec::test_data::WithEmulationPrevention;

using ByteVector = std::vector<uint8_t>;

constexpr int64_t kMebibyte = int64_t{1} << 20;
constexpr int64_t kPeakGrowthLimit = 64 * kMebibyte;
constexpr size_t kCanaryBytes = size_t{256} << 20;
constexpr uint32_t kHugeMacroblocksMinus1 = 1014;

#ifdef __APPLE__
constexpr int64_t kPeakResidentUnit = 1;
#endif
#ifdef __linux__
constexpr int64_t kPeakResidentUnit = 1024;
#endif

std::optional<int64_t> PeakResidentBytes() {
#if defined(__APPLE__) || defined(__linux__)
  rusage usage{};
  if (getrusage(RUSAGE_SELF, &usage) == 0) {
    return int64_t{usage.ru_maxrss} * kPeakResidentUnit;
  }
#endif
  return std::nullopt;
}

std::optional<int64_t> PeakBeforeAnyAttempt() {
  static const std::optional<int64_t> peak = PeakResidentBytes();
  return peak;
}

struct SpsLayout {
  uint8_t profile = 66;
  bool chroma_info = false;
  bool escaped_before_size = false;
  uint32_t size_in_macroblocks_minus1 = 9;
};

ByteVector SpsRbsp(const SpsLayout& layout) {
  BitWriter bits;
  bits.Put(layout.profile, 8).Put(0xc0, 8).Put(62, 8).Ue(0);
  if (layout.chroma_info) {
    bits.Ue(1).Ue(0).Ue(0).Flag(false).Flag(false);
  }
  bits.Ue(0);
  if (layout.escaped_before_size) {
    bits.Ue(1).Flag(true).Put(0, 24).Put(1, 1).Put(0x800001, 24).Se(0).Ue(0);
  } else {
    bits.Ue(2);
  }
  bits.Ue(16).Flag(true);
  bits.Ue(layout.size_in_macroblocks_minus1);
  bits.Ue(layout.size_in_macroblocks_minus1);
  bits.Flag(true).Flag(true).Flag(false).Flag(false);
  return bits.Rbsp();
}

ByteVector Unit(uint8_t header, const ByteVector& payload) {
  ByteVector unit{header};
  unit.insert(unit.end(), payload.begin(), payload.end());
  return unit;
}

ByteVector Sps(const SpsLayout& layout) {
  return Unit(0x67, WithEmulationPrevention(SpsRbsp(layout)));
}

ByteVector HugeSps() {
  return Sps({.size_in_macroblocks_minus1 = kHugeMacroblocksMinus1});
}

const ByteVector kPps = {0x68, 0xce, 0x38, 0x80};
const ByteVector kSlice = {0x61, 0x9a, 0xe2, 0x00, 0x00, 0x3e, 0xe1, 0x4a};

ByteVector AnnexB(std::initializer_list<ByteVector> units) {
  ByteVector output;
  for (const ByteVector& unit : units) {
    output.insert(output.end(), {0, 0, 0, 1});
    output.insert(output.end(), unit.begin(), unit.end());
  }
  return output;
}

ByteVector LengthPrefixed(std::initializer_list<ByteVector> units,
                          size_t length_size) {
  ByteVector output;
  for (const ByteVector& unit : units) {
    for (size_t i = length_size; i > 0; --i) {
      output.push_back(static_cast<uint8_t>(unit.size() >> (8 * (i - 1))));
    }
    output.insert(output.end(), unit.begin(), unit.end());
  }
  return output;
}

ByteVector AvcC(std::initializer_list<ByteVector> sps,
                std::initializer_list<ByteVector> pps, uint8_t length_size) {
  ByteVector record{1,
                    66,
                    0,
                    62,
                    static_cast<uint8_t>(0xfcU | (length_size - 1U)),
                    static_cast<uint8_t>(0xe0U | sps.size())};
  const ByteVector first = LengthPrefixed(sps, 2);
  record.insert(record.end(), first.begin(), first.end());
  record.push_back(static_cast<uint8_t>(pps.size()));
  const ByteVector second = LengthPrefixed(pps, 2);
  record.insert(record.end(), second.begin(), second.end());
  return record;
}

ByteVector ReadRegression(std::string_view name) {
  std::ifstream file(absl::StrCat(LUX_DECODER_REGRESSION_DIR, "/", name),
                     std::ios::binary);
  EXPECT_TRUE(file.good()) << name;
  return {std::istreambuf_iterator<char>(file),
          std::istreambuf_iterator<char>()};
}

struct Attempt {
  CodecId codec = CodecId::kH264;
  NalUnitFraming framing = NalUnitFraming::kAnnexB;
  uint8_t nal_length_size = 0;
  ByteVector codec_config;
  std::vector<ByteVector> samples;
};

struct Outcome {
  absl::Status created;
  DecodeOutput output;
  std::optional<int64_t> peak_growth;
};

Outcome DecodeAttempt(const Attempt& attempt) {
  av_log_set_level(AV_LOG_QUIET);
  ClipStream stream;
  stream.info.track_id = 1;
  stream.info.codec = attempt.codec;
  stream.info.nal_unit_framing = attempt.framing;
  stream.info.nal_length_size = attempt.nal_length_size;
  stream.info.codec_config = SharedBytes::Copy(attempt.codec_config);
  stream.info.time_base = Rational::Of(1, 90000);
  VideoInfo video;
  video.coded_width = 16;
  video.coded_height = 16;
  video.display_width = 16;
  video.display_height = 16;
  video.frame_rate = Rational::Of(30, 1);
  stream.info.format = video;
  for (const ByteVector& data : attempt.samples) {
    EncodedSample sample{};
    sample.track_id = 1;
    sample.key_frame = true;
    sample.data = SharedBytes::Copy(data);
    stream.samples.push_back(std::move(sample));
  }
  Outcome outcome;
  const AVCodec* codec = avcodec_find_decoder(
      attempt.codec == CodecId::kHevc ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264);
  if (codec == nullptr) {
    outcome.created = absl::NotFoundError("the decoder is not built");
    return outcome;
  }
  FfmpegDecoderOptions options;
  options.video_threads = 1;
  const std::optional<int64_t> before = PeakBeforeAnyAttempt();
  auto events = std::make_shared<EventCollector>();
  auto created =
      FfmpegDecoder::Create(*codec, ConfigOf(stream), 1, events, options);
  outcome.created = created.status();
  if (created.ok()) {
    outcome.output = decode_test::RunDecode({.decoder = created->get(),
                                             .events = events.get(),
                                             .ticket = 1,
                                             .samples = stream.samples,
                                             .end_stream = true,
                                             .stop_after_writes = 0});
    EXPECT_TRUE((*created)->Stop().ok());
  }
  const std::optional<int64_t> after = PeakResidentBytes();
  if (before.has_value() && after.has_value()) {
    outcome.peak_growth = *after - *before;
  }
  return outcome;
}

void ExpectNothingDecoded(const Outcome& outcome) {
  EXPECT_FALSE(outcome.output.timed_out);
  EXPECT_THAT(outcome.output.video, IsEmpty());
}

void ExpectRefusedWhileDecoding(const Outcome& outcome,
                                std::string_view catalogue) {
  ASSERT_TRUE(outcome.created.ok()) << outcome.created;
  ExpectNothingDecoded(outcome);
  ASSERT_FALSE(outcome.output.errors.empty());
  EXPECT_THAT(outcome.output.errors.front().status.message(),
              HasSubstr(catalogue));
}

void ExpectBoundedMemory(const Outcome& outcome) {
  if (!outcome.peak_growth.has_value()) {
    GTEST_SKIP() << "peak memory is not measured on this platform";
  }
  EXPECT_LT(*outcome.peak_growth, kPeakGrowthLimit)
      << "the decoder grew the process by " << *outcome.peak_growth / kMebibyte
      << " MiB";
}

TEST(DecoderMemoryTest, StaysBoundedForEveryFuzzRegression) {
  for (const std::string_view name :
       {"h264_declares_huge_picture", "h264_declares_wide_strip",
        "hevc_declares_huge_444_picture", "hevc_declares_huge_picture",
        "hevc_many_pps_for_huge_picture"}) {
    SCOPED_TRACE(name);
    const ByteVector input = ReadRegression(name);
    ASSERT_GT(input.size(), 1U);
    const Outcome outcome = DecodeAttempt(
        {.codec = (input.front() & 1U) != 0 ? CodecId::kHevc : CodecId::kH264,
         .codec_config = {},
         .samples = {ByteVector(input.begin() + 1, input.end())}});
    ASSERT_TRUE(outcome.created.ok()) << outcome.created;
    EXPECT_FALSE(outcome.output.timed_out);
    ExpectBoundedMemory(outcome);
  }
}

TEST(DecoderMemoryTest, RefusesTheManyPpsSampleBeforeFfmpegSizesAnything) {
  const ByteVector input = ReadRegression("hevc_many_pps_for_huge_picture");
  ASSERT_EQ(input.size(), 823U);
  const Outcome outcome =
      DecodeAttempt({.codec = CodecId::kHevc,
                     .codec_config = {},
                     .samples = {ByteVector(input.begin() + 1, input.end())}});
  ExpectRefusedWhileDecoding(outcome, "LUX-4001");
  EXPECT_EQ(outcome.output.errors.front().recovery, RecoveryHint::kFatal);
  ExpectBoundedMemory(outcome);
}

TEST(DecoderMemoryTest, RefusesAnOversizedSpsInALengthPrefixedSample) {
  const Outcome outcome = DecodeAttempt(
      {.framing = NalUnitFraming::kLengthPrefixed,
       .codec_config = AvcC({Sps({})}, {kPps}, 4),
       .samples = {LengthPrefixed({HugeSps(), kPps, kSlice}, 4)}});
  ExpectRefusedWhileDecoding(outcome, "LUX-4001");
  ExpectBoundedMemory(outcome);
}

TEST(DecoderMemoryTest, RefusesAnOversizedSpsInAnySlotOfTheRecord) {
  for (const ByteVector& record :
       {AvcC({HugeSps()}, {kPps}, 4), AvcC({Sps({})}, {kPps, HugeSps()}, 4)}) {
    const Outcome outcome =
        DecodeAttempt({.framing = NalUnitFraming::kLengthPrefixed,
                       .codec_config = record,
                       .samples = {LengthPrefixed({kSlice}, 4)}});
    EXPECT_EQ(outcome.created.code(), absl::StatusCode::kUnimplemented);
    EXPECT_THAT(outcome.created.message(), HasSubstr("LUX-4001"));
    ExpectBoundedMemory(outcome);
  }
}

TEST(DecoderMemoryTest, InspectsParameterSetsHiddenBehindAStartCode) {
  ByteVector sei{0x06, 0x05, 0x04, 0xaa, 0xbb, 0xcc, 0xdd};
  const ByteVector hidden = AnnexB({HugeSps(), kPps, kSlice});
  sei.insert(sei.end(), hidden.begin(), hidden.end());
  const Outcome outcome =
      DecodeAttempt({.framing = NalUnitFraming::kLengthPrefixed,
                     .codec_config = AvcC({Sps({})}, {kPps}, 4),
                     .samples = {LengthPrefixed({sei}, 4)}});
  ExpectRefusedWhileDecoding(outcome, "LUX-4001");
  EXPECT_EQ(outcome.output.errors.front().recovery, RecoveryHint::kFatal);
  ExpectBoundedMemory(outcome);
}

TEST(DecoderMemoryTest, InspectsHevcParameterSetsHiddenBehindAStartCode) {
  const ClipStream fixture = Load("hevc_main_bframes.mp4", StreamType::kVideo);
  const ByteVector input = ReadRegression("hevc_many_pps_for_huge_picture");
  ByteVector sei{0x4e, 0x01, 0x05, 0x04, 0xaa, 0xbb, 0xcc, 0xdd};
  sei.insert(sei.end(), input.begin() + 1, input.end());
  const std::span<const uint8_t> record = fixture.info.codec_config.span();
  const Outcome outcome =
      DecodeAttempt({.codec = CodecId::kHevc,
                     .framing = NalUnitFraming::kLengthPrefixed,
                     .codec_config = {record.begin(), record.end()},
                     .samples = {LengthPrefixed({sei}, 4)}});
  ExpectRefusedWhileDecoding(outcome, "LUX-4001");
  ExpectBoundedMemory(outcome);
}

TEST(DecoderMemoryTest, NeverLetsFfmpegReadASampleAsAnAvcCRecord) {
  ByteVector record = AvcC({HugeSps()}, {kPps}, 2);
  record[1] = 1;
  record[2] = 0;
  const size_t first_unit = 2 + ((size_t{record[0]} << 8U) | record[1]);
  ASSERT_LT(record.size(), first_unit);
  record.resize(first_unit, 0xff);
  const Outcome outcome =
      DecodeAttempt({.framing = NalUnitFraming::kLengthPrefixed,
                     .codec_config = AvcC({Sps({})}, {kPps}, 2),
                     .samples = {record, LengthPrefixed({kSlice}, 2)}});
  ASSERT_TRUE(outcome.created.ok()) << outcome.created;
  ExpectNothingDecoded(outcome);
  ExpectBoundedMemory(outcome);
}

TEST(DecoderMemoryTest, RefusesAnSpsWhoseRawBytesDeclareAnotherSize) {
  const ByteVector rbsp =
      SpsRbsp({.escaped_before_size = true,
               .size_in_macroblocks_minus1 = kHugeMacroblocksMinus1});
  const Outcome outcome =
      DecodeAttempt({.codec_config = {},
                     .samples = {AnnexB({Unit(0x67, rbsp), kPps, kSlice})}});
  ExpectRefusedWhileDecoding(outcome, "LUX-3001");
  ExpectBoundedMemory(outcome);
}

TEST(DecoderMemoryTest, RefusesProfilesWhoseSpsLayoutFfmpegReadsDifferently) {
  for (const SpsLayout& layout :
       {SpsLayout{.profile = 144,
                  .chroma_info = true,
                  .size_in_macroblocks_minus1 = kHugeMacroblocksMinus1},
        SpsLayout{.profile = 139,
                  .chroma_info = false,
                  .size_in_macroblocks_minus1 = kHugeMacroblocksMinus1}}) {
    SCOPED_TRACE(int{layout.profile});
    const Outcome outcome = DecodeAttempt(
        {.codec_config = {}, .samples = {AnnexB({Sps(layout), kPps, kSlice})}});
    ExpectRefusedWhileDecoding(outcome, "LUX-4001");
    ExpectBoundedMemory(outcome);
  }
}

TEST(DecoderMemoryTest, SeesAnAllocationOfTheSizeTheGuardPrevents) {
  const std::optional<int64_t> before = PeakResidentBytes();
  if (!before.has_value()) {
    GTEST_SKIP() << "peak memory is not measured on this platform";
  }
  std::vector<uint8_t> canary(kCanaryBytes, 1);
  size_t sum = 0;
  for (size_t offset = 0; offset < canary.size(); offset += 4096) {
    sum += canary[offset];
  }
  EXPECT_EQ(sum, kCanaryBytes / 4096);
  const int64_t after = PeakResidentBytes().value_or(0);
  EXPECT_GT(after - *before, kPeakGrowthLimit);
}

}
}
