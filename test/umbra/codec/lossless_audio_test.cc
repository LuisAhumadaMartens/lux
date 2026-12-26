#include <cstdint>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "penumbra/interface/stream_info.h"
#include "umbra/codec/alac.h"
#include "umbra/codec/codec_string.h"
#include "umbra/codec/pcm.h"

namespace umbra::codec {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

PcmLayout Layout(std::uint8_t bits, bool big_endian, bool floating_point,
                 bool is_signed) {
  return PcmLayout{.bits_per_sample = bits,
                   .big_endian = big_endian,
                   .floating_point = floating_point,
                   .is_signed = is_signed};
}

std::vector<std::uint8_t> AlacRecord(std::uint8_t bit_depth,
                                     std::uint8_t channels,
                                     std::uint32_t sample_rate) {
  return {0,
          0,
          0x10,
          0,
          0,
          bit_depth,
          40,
          10,
          14,
          channels,
          0,
          255,
          0,
          0,
          0x40,
          0,
          0,
          1,
          0x77,
          0,
          static_cast<std::uint8_t>(sample_rate >> 24U),
          static_cast<std::uint8_t>(sample_rate >> 16U),
          static_cast<std::uint8_t>(sample_rate >> 8U),
          static_cast<std::uint8_t>(sample_rate)};
}

TEST(PcmLayoutTest, AcceptsTheLayoutsContainersCarry) {
  EXPECT_TRUE(ValidatePcmLayout(Layout(8, false, false, false)).ok());
  EXPECT_TRUE(ValidatePcmLayout(Layout(8, false, false, true)).ok());
  EXPECT_TRUE(ValidatePcmLayout(Layout(16, true, false, true)).ok());
  EXPECT_TRUE(ValidatePcmLayout(Layout(24, false, false, true)).ok());
  EXPECT_TRUE(ValidatePcmLayout(Layout(32, true, false, true)).ok());
  EXPECT_TRUE(ValidatePcmLayout(Layout(32, false, true, true)).ok());
  EXPECT_TRUE(ValidatePcmLayout(Layout(64, true, true, true)).ok());
}

TEST(PcmLayoutTest, RejectsLayoutsWithNoCanonicalForm) {
  for (const PcmLayout& layout :
       {Layout(0, false, false, true), Layout(12, false, false, true),
        Layout(20, false, false, true), Layout(64, false, false, true),
        Layout(16, false, true, true), Layout(16, false, false, false),
        Layout(32, true, false, false)}) {
    EXPECT_EQ(ValidatePcmLayout(layout).code(),
              absl::StatusCode::kUnimplemented)
        << static_cast<int>(layout.bits_per_sample);
  }
}

TEST(PcmLayoutTest, MapsEveryLayoutToAnInterleavedFormat) {
  EXPECT_EQ(CanonicalPcmFormat(Layout(8, false, false, true)),
            penumbra::SampleFormat::kU8);
  EXPECT_EQ(CanonicalPcmFormat(Layout(16, true, false, true)),
            penumbra::SampleFormat::kS16);
  EXPECT_EQ(CanonicalPcmFormat(Layout(24, true, false, true)),
            penumbra::SampleFormat::kS32);
  EXPECT_EQ(CanonicalPcmFormat(Layout(32, false, false, true)),
            penumbra::SampleFormat::kS32);
  EXPECT_EQ(CanonicalPcmFormat(Layout(32, true, true, true)),
            penumbra::SampleFormat::kF32);
  EXPECT_EQ(CanonicalPcmFormat(Layout(64, false, true, true)),
            penumbra::SampleFormat::kF32);
}

TEST(PcmLayoutTest, OnlyLittleEndianNativeWidthsAreCanonical) {
  EXPECT_TRUE(IsCanonicalPcm(Layout(8, false, false, false)));
  EXPECT_TRUE(IsCanonicalPcm(Layout(8, true, false, false)));
  EXPECT_TRUE(IsCanonicalPcm(Layout(16, false, false, true)));
  EXPECT_TRUE(IsCanonicalPcm(Layout(32, false, false, true)));
  EXPECT_TRUE(IsCanonicalPcm(Layout(32, false, true, true)));
  EXPECT_FALSE(IsCanonicalPcm(Layout(8, false, false, true)));
  EXPECT_FALSE(IsCanonicalPcm(Layout(16, true, false, true)));
  EXPECT_FALSE(IsCanonicalPcm(Layout(24, false, false, true)));
  EXPECT_FALSE(IsCanonicalPcm(Layout(32, true, true, true)));
  EXPECT_FALSE(IsCanonicalPcm(Layout(64, false, true, true)));
}

TEST(PcmConversionTest, SwapsBigEndianSixteenBitSamples) {
  const std::vector<std::uint8_t> data = {0x12, 0x34, 0xFF, 0xFE};
  EXPECT_THAT(ToCanonicalPcm(Layout(16, true, false, true), data),
              ElementsAre(0x34, 0x12, 0xFE, 0xFF));
}

TEST(PcmConversionTest, MovesSignedBytesToTheUnsignedRange) {
  const std::vector<std::uint8_t> data = {0x00, 0x7F, 0x80, 0xFF};
  EXPECT_THAT(ToCanonicalPcm(Layout(8, false, false, true), data),
              ElementsAre(0x80, 0xFF, 0x00, 0x7F));
}

TEST(PcmConversionTest, WidensTwentyFourBitSamplesWithoutLosingBits) {
  const std::vector<std::uint8_t> big = {0x12, 0x34, 0x56, 0xFF, 0xFF, 0xFE};
  EXPECT_THAT(ToCanonicalPcm(Layout(24, true, false, true), big),
              ElementsAre(0x00, 0x56, 0x34, 0x12, 0x00, 0xFE, 0xFF, 0xFF));
  const std::vector<std::uint8_t> little = {0x56, 0x34, 0x12};
  EXPECT_THAT(ToCanonicalPcm(Layout(24, false, false, true), little),
              ElementsAre(0x00, 0x56, 0x34, 0x12));
}

TEST(PcmConversionTest, SwapsBigEndianThirtyTwoBitSamples) {
  const std::vector<std::uint8_t> data = {0x01, 0x02, 0x03, 0x04};
  EXPECT_THAT(ToCanonicalPcm(Layout(32, true, false, true), data),
              ElementsAre(0x04, 0x03, 0x02, 0x01));
  const std::vector<std::uint8_t> half = {0x3F, 0x00, 0x00, 0x00};
  EXPECT_THAT(ToCanonicalPcm(Layout(32, true, true, true), half),
              ElementsAre(0x00, 0x00, 0x00, 0x3F));
}

TEST(PcmConversionTest, NarrowsDoublesToFloats) {
  const std::vector<std::uint8_t> big = {0xBF, 0xE0, 0, 0, 0, 0, 0, 0};
  EXPECT_THAT(ToCanonicalPcm(Layout(64, true, true, true), big),
              ElementsAre(0x00, 0x00, 0x00, 0xBF));
  const std::vector<std::uint8_t> little = {0, 0, 0, 0, 0, 0, 0xD0, 0x3F};
  EXPECT_THAT(ToCanonicalPcm(Layout(64, false, true, true), little),
              ElementsAre(0x00, 0x00, 0x80, 0x3E));
}

TEST(PcmConversionTest, DropsATrailingPartialSample) {
  const std::vector<std::uint8_t> data = {0x12, 0x34, 0x56};
  EXPECT_THAT(ToCanonicalPcm(Layout(16, true, false, true), data),
              ElementsAre(0x34, 0x12));
}

TEST(PcmConversionTest, AnInvalidLayoutConvertsNothing) {
  const std::vector<std::uint8_t> data = {1, 2, 3, 4};
  EXPECT_THAT(ToCanonicalPcm(Layout(12, false, false, true), data), IsEmpty());
  EXPECT_THAT(ToCanonicalPcm(Layout(0, false, false, true), data), IsEmpty());
}

TEST(PcmDescriptionTest, DescribesTheStreamAPortReceives) {
  const PcmLayout layout = Layout(24, true, false, true);
  const penumbra::AudioInfo info = ToAudioInfo(layout, 48000, 2);
  EXPECT_EQ(info.sample_rate, 48000);
  EXPECT_EQ(info.channel_count, 2);
  EXPECT_EQ(info.channel_mask, 0x3U);
  EXPECT_EQ(info.sample_format, penumbra::SampleFormat::kS32);
  EXPECT_EQ(FormatCodecString(ToCodec(layout)), "pcm-s32");
  EXPECT_EQ(CodecIdOf(ToCodec(layout)), penumbra::CodecId::kPcm);
  EXPECT_EQ(ToAudioInfo(layout, 48000, 12).channel_mask, 0U);
}

TEST(PcmDescriptionTest, CodecStringsRoundTrip) {
  for (const penumbra::SampleFormat format :
       {penumbra::SampleFormat::kU8, penumbra::SampleFormat::kS16,
        penumbra::SampleFormat::kS32, penumbra::SampleFormat::kF32}) {
    const std::string text = FormatCodecString(PcmCodec{.format = format});
    const auto parsed = ParseCodecString(text);
    ASSERT_TRUE(parsed.ok()) << text;
    EXPECT_EQ(*parsed, CodecDescription(PcmCodec{.format = format})) << text;
  }
  EXPECT_FALSE(ParseCodecString("pcm-s24").ok());
  EXPECT_FALSE(ParseCodecString("pcm-s16.1").ok());
}

TEST(AlacConfigTest, ParsesTheSpecificConfig) {
  const std::vector<std::uint8_t> record = AlacRecord(24, 2, 48000);
  const auto config = ParseAlacSpecificConfig(record);
  ASSERT_TRUE(config.ok()) << config.status();
  EXPECT_EQ(config->frame_length, 4096U);
  EXPECT_EQ(config->bit_depth, 24);
  EXPECT_EQ(config->channel_count, 2);
  EXPECT_EQ(config->max_frame_bytes, 0x4000U);
  EXPECT_EQ(config->average_bitrate, 0x17700U);
  EXPECT_EQ(config->sample_rate, 48000U);
  const penumbra::AudioInfo info = ToAudioInfo(*config);
  EXPECT_EQ(info.sample_rate, 48000);
  EXPECT_EQ(info.channel_count, 2);
  EXPECT_EQ(info.channel_mask, 0x3U);
  EXPECT_EQ(info.sample_format, penumbra::SampleFormat::kS32);
  EXPECT_EQ(FormatCodecString(ToCodec(*config)), "alac");
  EXPECT_EQ(CodecIdOf(ToCodec(*config)), penumbra::CodecId::kAlac);
}

TEST(AlacConfigTest, SixteenBitAudioDecodesToSixteenBitSamples) {
  const auto config = ParseAlacSpecificConfig(AlacRecord(16, 1, 44100));
  ASSERT_TRUE(config.ok()) << config.status();
  EXPECT_EQ(ToAudioInfo(*config).sample_format, penumbra::SampleFormat::kS16);
  EXPECT_EQ(ToAudioInfo(*config).channel_mask, 0x4U);
}

TEST(AlacConfigTest, FindsTheRecordInsideTheBoxPayload) {
  const std::vector<std::uint8_t> record = AlacRecord(16, 2, 44100);
  std::vector<std::uint8_t> box = {0, 0, 0, 0};
  box.insert(box.end(), record.begin(), record.end());
  const auto from_box = FindAlacSpecificConfig(box);
  ASSERT_TRUE(from_box.ok()) << from_box.status();
  EXPECT_EQ(std::vector<std::uint8_t>(from_box->begin(), from_box->end()),
            record);
  const auto bare = FindAlacSpecificConfig(record);
  ASSERT_TRUE(bare.ok()) << bare.status();
  EXPECT_EQ(bare->size(), kAlacSpecificConfigSize);
  const auto parsed = ParseAlacBox(box);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  EXPECT_EQ(parsed->sample_rate, 44100U);
  std::vector<std::uint8_t> atom = {0, 0, 0, 36, 'a', 'l', 'a', 'c'};
  atom.insert(atom.end(), box.begin(), box.end());
  const auto from_atom = FindAlacSpecificConfig(atom);
  ASSERT_TRUE(from_atom.ok()) << from_atom.status();
  EXPECT_EQ(std::vector<std::uint8_t>(from_atom->begin(), from_atom->end()),
            record);
}

TEST(AlacConfigTest, RejectsRecordsADecoderCannotUse) {
  EXPECT_EQ(ParseAlacSpecificConfig(AlacRecord(12, 2, 44100)).status().code(),
            absl::StatusCode::kDataLoss);
  EXPECT_EQ(ParseAlacSpecificConfig(AlacRecord(16, 0, 44100)).status().code(),
            absl::StatusCode::kDataLoss);
  EXPECT_EQ(ParseAlacSpecificConfig(AlacRecord(16, 9, 44100)).status().code(),
            absl::StatusCode::kDataLoss);
  EXPECT_EQ(ParseAlacSpecificConfig(AlacRecord(16, 2, 0)).status().code(),
            absl::StatusCode::kDataLoss);
  std::vector<std::uint8_t> zero_frame = AlacRecord(16, 2, 44100);
  zero_frame[2] = 0;
  EXPECT_EQ(ParseAlacSpecificConfig(zero_frame).status().code(),
            absl::StatusCode::kDataLoss);
  std::vector<std::uint8_t> newer = AlacRecord(16, 2, 44100);
  newer[4] = 1;
  EXPECT_EQ(ParseAlacSpecificConfig(newer).status().code(),
            absl::StatusCode::kUnimplemented);
  std::vector<std::uint8_t> truncated = AlacRecord(16, 2, 44100);
  truncated.pop_back();
  EXPECT_FALSE(ParseAlacSpecificConfig(truncated).ok());
  std::vector<std::uint8_t> versioned = {1, 0, 0, 0};
  const std::vector<std::uint8_t> record = AlacRecord(16, 2, 44100);
  versioned.insert(versioned.end(), record.begin(), record.end());
  EXPECT_EQ(FindAlacSpecificConfig(versioned).status().code(),
            absl::StatusCode::kUnimplemented);
}

}
}
