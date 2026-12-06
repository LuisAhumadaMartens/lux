#include "umbra/text/cea_decoder.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "gtest/gtest.h"

namespace umbra::text {
namespace {

TEST(CeaDecoderTest, Decodes608PopOnAndSuppressesRepeatedControlCode) {
  CeaDecoder decoder;
  const std::array<uint8_t, 18> data = {0xFC, 0x14, 0x20, 0xFC, 0x14, 0x20,
                                        0xFC, 0x48, 0x49, 0xFC, 0x14, 0x2F,
                                        0xFC, 0x14, 0x2F, 0xFC, 0x00, 0x00};
  const std::vector<CaptionSnapshot> output = decoder.Push(data, 3.5);
  ASSERT_EQ(output.size(), 1U);
  EXPECT_EQ(output[0].service, 1);
  EXPECT_FALSE(output[0].digital);
  EXPECT_EQ(output[0].time, 3.5);
  EXPECT_EQ(output[0].text, "HI");
  EXPECT_EQ(output[0].rows, 15);
  EXPECT_EQ(output[0].columns, 32);
}

TEST(CeaDecoderTest, Decodes608RollUpAndEraseDisplayedMemory) {
  CeaDecoder decoder;
  const std::array<uint8_t, 15> data = {0xFC, 0x14, 0x25, 0xFC, 0x48,
                                        0x49, 0xFC, 0x14, 0x2D, 0xFC,
                                        0x14, 0x2D, 0xFC, 0x14, 0x2C};
  const std::vector<CaptionSnapshot> output = decoder.Push(data, 1.0);
  ASSERT_FALSE(output.empty());
  EXPECT_EQ(output.back().service, 1);
  EXPECT_EQ(output.back().text, "");
}

TEST(CeaDecoderTest, Decodes608PaintOnWithCorrectPacRows) {
  CeaDecoder decoder;
  const std::array<uint8_t, 15> data = {0xFC, 0x14, 0x29, 0xFC, 0x11,
                                        0x40, 0xFC, 0x58, 0x00, 0xFC,
                                        0x12, 0x40, 0xFC, 0x59, 0x00};
  const std::vector<CaptionSnapshot> output = decoder.Push(data, 4.0);
  ASSERT_EQ(output.size(), 2U);
  EXPECT_EQ(output[0].text, "X");
  EXPECT_EQ(output[1].text, "X\nY");
}

TEST(CeaDecoderTest, DecodesAll608PacRowsInScreenOrder) {
  CeaDecoder decoder;
  constexpr std::array<std::array<uint8_t, 2>, 15> kPacCodes = {{{0x11, 0x40},
                                                                 {0x11, 0x60},
                                                                 {0x12, 0x40},
                                                                 {0x12, 0x60},
                                                                 {0x15, 0x40},
                                                                 {0x15, 0x60},
                                                                 {0x16, 0x40},
                                                                 {0x16, 0x60},
                                                                 {0x17, 0x40},
                                                                 {0x17, 0x60},
                                                                 {0x10, 0x40},
                                                                 {0x13, 0x40},
                                                                 {0x13, 0x60},
                                                                 {0x14, 0x40},
                                                                 {0x14, 0x60}}};
  std::vector<uint8_t> data = {0xFC, 0x14, 0x29};
  for (size_t row = 0; row < kPacCodes.size(); ++row) {
    data.insert(data.end(), {0xFC, kPacCodes.at(row)[0], kPacCodes.at(row)[1],
                             0xFC, static_cast<uint8_t>('A' + row), 0x00});
  }
  const std::vector<CaptionSnapshot> output = decoder.Push(data, 4.0);
  ASSERT_EQ(output.size(), 15U);
  EXPECT_EQ(output.back().text, "A\nB\nC\nD\nE\nF\nG\nH\nI\nJ\nK\nL\nM\nN\nO");
}

TEST(CeaDecoderTest, IgnoresReserved608PacWithoutChangingSelectedChannel) {
  CeaDecoder decoder;
  const std::array<uint8_t, 12> data = {0xFC, 0x1C, 0x29, 0xFC, 0x4A, 0x00,
                                        0xFC, 0x10, 0x60, 0xFC, 0x4B, 0x00};
  const std::vector<CaptionSnapshot> output = decoder.Push(data, 4.0);
  ASSERT_EQ(output.size(), 2U);
  EXPECT_EQ(output[0].service, 2);
  EXPECT_EQ(output[0].text, "J");
  EXPECT_EQ(output[1].service, 2);
  EXPECT_EQ(output[1].text, "JK");
}

TEST(CeaDecoderTest, IgnoresReserved608ControlsWithoutChangingChannel) {
  CeaDecoder decoder;
  const std::array<uint8_t, 30> data = {
      0xFC, 0x1C, 0x29, 0xFC, 0x41, 0x00, 0xFC, 0x16, 0x20, 0xFC,
      0x17, 0x2F, 0xFC, 0x42, 0x00, 0xFC, 0x17, 0x2D, 0xFC, 0x43,
      0x00, 0xFC, 0x14, 0x29, 0xFC, 0x1F, 0x2D, 0xFC, 0x44, 0x00};
  const std::vector<CaptionSnapshot> output = decoder.Push(data, 4.0);
  ASSERT_EQ(output.size(), 4U);
  EXPECT_EQ(output[1].service, 2);
  EXPECT_EQ(output[1].text, "AB");
  EXPECT_EQ(output[2].service, 2);
  EXPECT_EQ(output[2].text, "ABC");
  EXPECT_EQ(output[3].service, 1);
  EXPECT_EQ(output[3].text, "D");
}

TEST(CeaDecoderTest, Decodes608PacRowElevenOnBothChannels) {
  CeaDecoder decoder;
  const std::array<uint8_t, 24> data = {
      0xFC, 0x14, 0x29, 0xFC, 0x10, 0x40, 0xFC, 0x58, 0x00, 0xFC, 0x11, 0x40,
      0xFC, 0x59, 0x00, 0xFC, 0x1C, 0x29, 0xFC, 0x18, 0x40, 0xFC, 0x5A, 0x00};
  const std::vector<CaptionSnapshot> output = decoder.Push(data, 4.0);
  ASSERT_EQ(output.size(), 3U);
  EXPECT_EQ(output[0].service, 1);
  EXPECT_EQ(output[0].text, "X");
  EXPECT_EQ(output[1].service, 1);
  EXPECT_EQ(output[1].text, "Y\nX");
  EXPECT_EQ(output[2].service, 2);
  EXPECT_EQ(output[2].text, "Z");
}

TEST(CeaDecoderTest, Selects608CharacterChannelFromFieldControl) {
  CeaDecoder decoder;
  const std::array<uint8_t, 24> data = {
      0xFC, 0x14, 0x29, 0xFC, 0x41, 0x00, 0xFC, 0x1C, 0x29, 0xFC, 0x42, 0x00,
      0xFD, 0x14, 0x29, 0xFD, 0x43, 0x00, 0xFD, 0x1C, 0x29, 0xFD, 0x44, 0x00};
  const std::vector<CaptionSnapshot> output = decoder.Push(data, 4.0);
  ASSERT_EQ(output.size(), 4U);
  EXPECT_EQ(output[0].service, 1);
  EXPECT_EQ(output[0].text, "A");
  EXPECT_EQ(output[1].service, 2);
  EXPECT_EQ(output[1].text, "B");
  EXPECT_EQ(output[2].service, 3);
  EXPECT_EQ(output[2].text, "C");
  EXPECT_EQ(output[3].service, 4);
  EXPECT_EQ(output[3].text, "D");
}

TEST(CeaDecoderTest, ResetRestores608DefaultChannelSelection) {
  CeaDecoder decoder;
  const std::array<uint8_t, 12> before_reset_data = {
      0xFC, 0x1C, 0x29, 0xFC, 0x42, 0x00, 0xFD, 0x1C, 0x29, 0xFD, 0x44, 0x00};
  const std::vector<CaptionSnapshot> before_reset =
      decoder.Push(before_reset_data, 1.0);
  ASSERT_EQ(before_reset.size(), 2U);
  EXPECT_EQ(before_reset[0].service, 2);
  EXPECT_EQ(before_reset[0].text, "B");
  EXPECT_EQ(before_reset[1].service, 4);
  EXPECT_EQ(before_reset[1].text, "D");

  decoder.Reset();
  const std::array<uint8_t, 12> after_reset = {
      0xFC, 0x43, 0x00, 0xFC, 0x14, 0x2F, 0xFD, 0x45, 0x00, 0xFD, 0x14, 0x2F};
  const std::vector<CaptionSnapshot> output = decoder.Push(after_reset, 2.0);
  ASSERT_EQ(output.size(), 2U);
  EXPECT_EQ(output[0].service, 1);
  EXPECT_EQ(output[0].text, "C");
  EXPECT_EQ(output[1].service, 3);
  EXPECT_EQ(output[1].text, "E");
}

TEST(CeaDecoderTest, Decodes608TabOffsetAndMidRowSpacing) {
  CeaDecoder decoder;
  const std::array<uint8_t, 15> data = {0xFC, 0x14, 0x29, 0xFC, 0x41,
                                        0x00, 0xFC, 0x17, 0x22, 0xFC,
                                        0x11, 0x20, 0xFC, 0x42, 0x00};
  const std::vector<CaptionSnapshot> output = decoder.Push(data, 4.0);
  ASSERT_EQ(output.size(), 2U);
  EXPECT_EQ(output[0].text, "A");
  EXPECT_EQ(output[1].text, "A   B");
}

TEST(CeaDecoderTest, Decodes608WesternEuropeanCharacter) {
  CeaDecoder decoder;
  const std::array<uint8_t, 12> data = {0xFC, 0x14, 0x20, 0xFC, 0x41, 0x42,
                                        0xFC, 0x12, 0x20, 0xFC, 0x14, 0x2F};
  const std::vector<CaptionSnapshot> output = decoder.Push(data, 1.0);
  ASSERT_EQ(output.size(), 1U);
  EXPECT_EQ(output[0].text, "AÁ");
}

TEST(CeaDecoderTest, IgnoresMalformedTripletAndResetsState) {
  CeaDecoder decoder;
  const std::array<uint8_t, 2> malformed = {0xFC, 0x14};
  EXPECT_TRUE(decoder.Push(malformed, 0.0).empty());
  decoder.Reset();
  const std::array<uint8_t, 3> padding = {0x00, 0x00, 0x00};
  EXPECT_TRUE(decoder.Push(padding, 0.0).empty());
}

TEST(CeaDecoderTest, DecodesDtvccServiceTextAndWindowAnchor) {
  CeaDecoder decoder;
  const std::array<uint8_t, 6> data = {0xFF, 0x02, 0x21, 0xFE, 0x41, 0x00};
  const std::vector<CaptionSnapshot> output = decoder.Push(data, 2.0);
  ASSERT_EQ(output.size(), 1U);
  EXPECT_TRUE(output[0].digital);
  EXPECT_EQ(output[0].service, 1);
  EXPECT_EQ(output[0].time, 2.0);
  EXPECT_EQ(output[0].text, "A");
}

}
}
