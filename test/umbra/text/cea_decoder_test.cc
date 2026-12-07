#include "umbra/text/cea_decoder.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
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

TEST(CeaDecoderTest, Edits608NonDisplayedMemoryWithoutChangingVisibleCaption) {
  CeaDecoder decoder;
  const std::array<uint8_t, 30> data = {
      0xFC, 0x4F, 0x4C, 0xFC, 0x44, 0x00, 0xFC, 0x14, 0x2F, 0xFC,
      0x14, 0x20, 0xFC, 0x14, 0x60, 0xFC, 0x4E, 0x45, 0xFC, 0x57,
      0x21, 0xFC, 0x14, 0x21, 0xFC, 0x14, 0x24, 0xFC, 0x14, 0x2F};
  const auto output = decoder.Push(data, 1.0);
  ASSERT_EQ(output.size(), 2U);
  EXPECT_EQ(output[0].text, "OLD");
  EXPECT_EQ(output[1].text, "NEW");

  const std::array<uint8_t, 3> swap_back = {0xFC, 0x14, 0x2F};
  EXPECT_TRUE(decoder.Push(swap_back, 2.0).empty());
  const std::array<uint8_t, 3> padding = {0xFC, 0x00, 0x00};
  EXPECT_TRUE(decoder.Push(padding, 2.0).empty());
  const auto restored = decoder.Push(swap_back, 3.0);
  ASSERT_EQ(restored.size(), 1U);
  EXPECT_EQ(restored[0].text, "OLD");
}

TEST(CeaDecoderTest, DeleteToEndEdits608NonDisplayedMemoryOnly) {
  CeaDecoder decoder;
  const std::array<uint8_t, 33> data = {
      0xFC, 0x4F, 0x4C, 0xFC, 0x44, 0x00, 0xFC, 0x14, 0x2F, 0xFC, 0x14,
      0x20, 0xFC, 0x14, 0x60, 0xFC, 0x41, 0x42, 0xFC, 0x43, 0x44, 0xFC,
      0x14, 0x60, 0xFC, 0x17, 0x22, 0xFC, 0x14, 0x24, 0xFC, 0x14, 0x2F};
  const auto output = decoder.Push(data, 1.0);
  ASSERT_EQ(output.size(), 2U);
  EXPECT_EQ(output[0].text, "OLD");
  EXPECT_EQ(output[1].text, "AB");
}

TEST(CeaDecoderTest, Publishes608VisibleBackspaceAndDeleteToEnd) {
  for (const uint8_t mode : {0x25, 0x29}) {
    CeaDecoder decoder;
    const std::array<uint8_t, 15> data = {0xFC, 0x14, mode, 0xFC, 0x41,
                                          0x42, 0xFC, 0x43, 0x44, 0xFC,
                                          0x14, 0x21, 0xFC, 0x14, 0x21};
    const auto output = decoder.Push(data, 1.0);
    ASSERT_EQ(output.size(), 3U);
    EXPECT_EQ(output[0].text, "AB");
    EXPECT_EQ(output[1].text, "ABCD");
    EXPECT_EQ(output[2].text, "ABC");

    const std::array<uint8_t, 6> delete_to_end = {0xFC, 0x14, 0x60,
                                                  0xFC, 0x14, 0x24};
    const auto erased = decoder.Push(delete_to_end, 2.0);
    ASSERT_EQ(erased.size(), 1U);
    EXPECT_EQ(erased[0].text, "");
    EXPECT_EQ(erased[0].time, 2.0);
  }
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

TEST(CeaDecoderTest, Decodes608SpecialCharacterSet) {
  constexpr std::array<const char*, 16> kExpected = {
      "®", "°",        "½", "¿", "™", "¢", "£", "♪",
      "à", "\xC2\xA0", "è", "â", "ê", "î", "ô", "û"};
  for (size_t i = 0; i < kExpected.size(); ++i) {
    CeaDecoder decoder;
    const std::array<uint8_t, 6> data = {
        0xFC, 0x11, static_cast<uint8_t>(0x30 + i), 0xFC, 0x14, 0x2F};
    const auto output = decoder.Push(data, 1.0);
    ASSERT_EQ(output.size(), 1U) << i;
    EXPECT_EQ(output[0].text, kExpected.at(i)) << i;
  }
}

TEST(CeaDecoderTest, DecodesBoth608ExtendedCharacterSets) {
  constexpr std::array<std::array<const char*, 32>, 2> kExpected = {{
      {"Á", "É", "Ó", "Ú", "Ü", "ü", "‘", "¡", "*", "’", "—",
       "©", "℠", "•", "“", "”", "À", "Â", "Ç", "È", "Ê", "Ë",
       "ë", "Î", "Ï", "ï", "Ô", "Ù", "ù", "Û", "«", "»"},
      {"Ã",  "ã", "Í", "Ì", "ì", "Ò", "ò", "Õ", "õ", "{", "}",
       "\\", "^", "_", "|", "~", "Ä", "ä", "Ö", "ö", "ß", "¥",
       "¤",  "¦", "Å", "å", "Ø", "ø", "┌", "┐", "└", "┘"},
  }};
  for (size_t set = 0; set < kExpected.size(); ++set) {
    for (size_t i = 0; i < kExpected.at(set).size(); ++i) {
      CeaDecoder decoder;
      const std::array<uint8_t, 9> data = {0xFC,
                                           0x41,
                                           0x00,
                                           0xFC,
                                           static_cast<uint8_t>(0x12 + set),
                                           static_cast<uint8_t>(0x20 + i),
                                           0xFC,
                                           0x14,
                                           0x2F};
      const auto output = decoder.Push(data, 1.0);
      ASSERT_EQ(output.size(), 1U) << set << " " << i;
      EXPECT_EQ(output[0].text, kExpected.at(set).at(i)) << set << " " << i;
    }
  }
}

TEST(CeaDecoderTest, SuppressesRepeated608SpecialCharactersAcrossPushes) {
  for (const uint8_t field : {0xFC, 0xFD}) {
    for (const uint8_t channel : {0x00, 0x08}) {
      CeaDecoder decoder;
      const std::array<uint8_t, 6> first = {
          field, static_cast<uint8_t>(0x14 + channel), 0x29,
          field, static_cast<uint8_t>(0x11 + channel), 0x37};
      const std::array<uint8_t, 3> repeat = {
          field, static_cast<uint8_t>(0x11 + channel), 0x37};
      const auto initial = decoder.Push(first, 1.0);
      ASSERT_EQ(initial.size(), 1U);
      EXPECT_EQ(initial[0].text, "♪");
      EXPECT_EQ(initial[0].service, (field == 0xFC ? 1 : 3) + (channel / 8));
      EXPECT_TRUE(decoder.Push(repeat, 2.0).empty());
      const auto next = decoder.Push(repeat, 3.0);
      ASSERT_EQ(next.size(), 1U);
      EXPECT_EQ(next[0].text, "♪♪");
    }
  }
}

TEST(CeaDecoderTest, SuppressesRepeated608ExtendedCharacters) {
  for (const uint8_t prefix : {0x12, 0x13, 0x1A, 0x1B}) {
    CeaDecoder decoder;
    const uint8_t channel = prefix >= 0x18 ? 0x08 : 0x00;
    const std::array<uint8_t, 12> data = {
        0xFC,   static_cast<uint8_t>(0x14 + channel),
        0x29,   0xFC,
        0x41,   0x00,
        0xFC,   prefix,
        0x20,   0xFC,
        prefix, 0x20};
    const auto output = decoder.Push(data, 1.0);
    ASSERT_EQ(output.size(), 2U);
    EXPECT_EQ(output.back().service, channel == 0 ? 1 : 2);
    EXPECT_EQ(output.back().text, prefix == 0x12 || prefix == 0x1A ? "Á" : "Ã");
  }
}

TEST(CeaDecoderTest, Repeated608ControlsMustBeAdjacentInTheirField) {
  CeaDecoder decoder;
  const std::array<uint8_t, 27> data = {
      0xFC, 0x14, 0x29, 0xFC, 0x1C, 0x29, 0xFC, 0x11, 0x37,
      0xFD, 0x14, 0x29, 0xFC, 0x11, 0x37, 0xFC, 0x19, 0x37,
      0xFC, 0x11, 0x37, 0xFC, 0x00, 0x00, 0xFC, 0x11, 0x37};
  const auto output = decoder.Push(data, 1.0);
  ASSERT_EQ(output.size(), 5U);
  EXPECT_EQ(output[0].text, "♪");
  EXPECT_EQ(output[1].service, 2);
  EXPECT_EQ(output[1].text, "♪");
  EXPECT_EQ(output[2].service, 1);
  EXPECT_EQ(output[2].text, "♪♪");
  EXPECT_EQ(output.back().text, "♪♪♪");
}

TEST(CeaDecoderTest, Invalid608PairAndResetEndRepeatSuppression) {
  CeaDecoder decoder;
  const std::array<uint8_t, 9> first = {0xFC, 0x14, 0x29, 0xFC, 0x11,
                                        0x37, 0xFC, 0x16, 0x20};
  ASSERT_EQ(decoder.Push(first, 1.0).size(), 1U);
  const std::array<uint8_t, 3> special = {0xFC, 0x11, 0x37};
  const auto next = decoder.Push(special, 2.0);
  ASSERT_EQ(next.size(), 1U);
  EXPECT_EQ(next[0].text, "♪♪");
  decoder.Reset();
  const std::array<uint8_t, 6> after_reset = {0xFC, 0x11, 0x37,
                                              0xFC, 0x14, 0x2F};
  const auto output = decoder.Push(after_reset, 3.0);
  ASSERT_EQ(output.size(), 1U);
  EXPECT_EQ(output[0].text, "♪");
}

TEST(CeaDecoderTest, IgnoresMalformedTripletAndResetsState) {
  CeaDecoder decoder;
  const std::array<uint8_t, 2> malformed = {0xFC, 0x14};
  EXPECT_TRUE(decoder.Push(malformed, 0.0).empty());
  decoder.Reset();
  const std::array<uint8_t, 3> padding = {0x00, 0x00, 0x00};
  EXPECT_TRUE(decoder.Push(padding, 0.0).empty());
}

TEST(CeaDecoderTest, SkipsExtendedC2ParametersBeforeText) {
  const std::array<std::array<uint8_t, 12>, 4> cases = {{
      {0xFF, 0x04, 0x26, 0xFE, 0x10, 0x07, 0xFE, 0x41, 0x00, 0xFE, 0x00, 0x00},
      {0xFF, 0x04, 0x26, 0xFE, 0x10, 0x0F, 0xFE, 0x42, 0x41, 0xFE, 0x00, 0x00},
      {0xFF, 0x04, 0x26, 0xFE, 0x10, 0x17, 0xFE, 0x42, 0x43, 0xFE, 0x41, 0x00},
      {0xFF, 0x04, 0x26, 0xFE, 0x10, 0x1F, 0xFE, 0x42, 0x43, 0xFE, 0x44, 0x41},
  }};
  for (const auto& fixture : cases) {
    for (uint8_t code = 0; code < 8; ++code) {
      auto data = fixture;
      data[5] = static_cast<uint8_t>((fixture[5] & 0xF8) + code);
      CeaDecoder decoder;
      const auto output = decoder.Push(data, 2.0);
      ASSERT_FALSE(output.empty()) << "C2 code " << static_cast<int>(data[5]);
      EXPECT_EQ(output.back().text, "A")
          << "C2 code " << static_cast<int>(data[5]);
    }
  }
}

TEST(CeaDecoderTest, TruncatedExtendedC2DoesNotConsumeNextServiceBlock) {
  CeaDecoder decoder;
  const std::array<uint8_t, 12> data = {0xFF, 0x04, 0x24, 0xFE, 0x10, 0x18,
                                        0xFE, 0x42, 0x43, 0xFE, 0x41, 0x5A};
  const auto output = decoder.Push(data, 2.0);
  ASSERT_EQ(output.size(), 1U);
  EXPECT_EQ(output.front().service, 2);
  EXPECT_EQ(output.front().text, "Z");
}

std::vector<uint8_t> Make708Packet(std::vector<uint8_t> packet) {
  if (packet.size() % 2 == 0) {
    packet.push_back(0);
  }
  std::vector<uint8_t> data = {
      0xFF, static_cast<uint8_t>((packet.size() + 1) / 2), packet.front()};
  for (size_t i = 1; i < packet.size(); i += 2) {
    data.insert(data.end(), {0xFE, packet[i], packet[i + 1]});
  }
  return data;
}

TEST(CeaDecoderTest, Retains708PenStylesPerCellAcrossPacketsAndBackspace) {
  CeaDecoder decoder;
  const auto initial = decoder.Push(
      Make708Packet({0x29, 'A', 0x90, 0x12, 0xC5, 0x91, 0x9C, 0x40, 0x03, 'B'}),
      1.0);
  ASSERT_EQ(initial.size(), 2U);
  ASSERT_EQ(initial.back().runs.size(), 2U);
  EXPECT_EQ(initial.back().text, "AB");
  EXPECT_EQ(initial.back().runs[0].text, "A");
  EXPECT_FALSE(initial.back().runs[0].style.has_attributes);
  const auto& style = initial.back().runs[1].style;
  EXPECT_TRUE(style.has_attributes);
  EXPECT_EQ(style.attributes[0], 0x12);
  EXPECT_EQ(style.attributes[1], 0xC5);
  EXPECT_TRUE(style.has_colors);
  EXPECT_EQ(style.colors[0], 0x9C);
  EXPECT_EQ(style.colors[1], 0x40);
  EXPECT_EQ(style.colors[2], 0x03);

  const auto next = decoder.Push(Make708Packet({0x23, 0x08, 'C', 'D'}), 2.0);
  ASSERT_EQ(next.size(), 3U);
  ASSERT_EQ(next.back().runs.size(), 2U);
  EXPECT_EQ(next.back().text, "ACD");
  EXPECT_EQ(next.back().runs[1].text, "CD");
  EXPECT_TRUE(next.back().runs[1].style == style);
}

TEST(CeaDecoderTest, Retains708PenStylesByWindow) {
  CeaDecoder decoder;
  const auto output = decoder.Push(
      Make708Packet({0x29, 0x90, 0x12, 0x80, 'A', 0x81, 'B', 0x80, 'D', 'E'}),
      1.0);
  ASSERT_EQ(output.size(), 7U);
  EXPECT_EQ(output[0].text, "A");
  EXPECT_TRUE(output[0].runs[0].style.has_attributes);
  EXPECT_EQ(output[2].text, "B");
  EXPECT_FALSE(output[2].runs[0].style.has_attributes);
  EXPECT_EQ(output[3].text, "AD");
  EXPECT_TRUE(output[3].runs[0].style.has_attributes);
  EXPECT_EQ(output[5].text, "ADE");
}

TEST(CeaDecoderTest, Retains708PenStylesByService) {
  CeaDecoder decoder;
  const auto output = decoder.Push(
      Make708Packet({0x24, 0x90, 0x12, 0x80, 'A', 0x41, 'B', 0x21, 'C'}), 1.0);
  ASSERT_EQ(output.size(), 3U);
  EXPECT_EQ(output[0].service, 1);
  EXPECT_TRUE(output[0].runs[0].style.has_attributes);
  EXPECT_EQ(output[1].service, 2);
  EXPECT_FALSE(output[1].runs[0].style.has_attributes);
  EXPECT_EQ(output[2].text, "AC");
  EXPECT_TRUE(output[2].runs[0].style.has_attributes);
}

TEST(CeaDecoderTest,
     Truncated708PenCommandsDoNotChangeStateOrConsumeNextBlock) {
  for (const std::vector<uint8_t>& command :
       {std::vector<uint8_t>{0x90, 0x80},
        std::vector<uint8_t>{0x91, 0xFF, 0x00}}) {
    CeaDecoder decoder;
    std::vector<uint8_t> packet = {static_cast<uint8_t>(0x20 + command.size())};
    packet.insert(packet.end(), command.begin(), command.end());
    packet.insert(packet.end(), {0x41, 'B', 0x21, 'A'});
    const auto output = decoder.Push(Make708Packet(packet), 1.0);
    ASSERT_EQ(output.size(), 2U);
    EXPECT_EQ(output[0].text, "B");
    EXPECT_TRUE(output[1].text.ends_with("A"));
    EXPECT_FALSE(output[1].runs[0].style.has_attributes);
    EXPECT_FALSE(output[1].runs[0].style.has_colors);
  }
}

TEST(CeaDecoderTest, Changing708AttributesKeepsColorsAndStylesUnicode) {
  CeaDecoder decoder;
  const auto output =
      decoder.Push(Make708Packet({0x2C, 0x91, 0xFF, 0x55, 0x01, 0x90, 0x12,
                                  0x80, 0x10, 0x25, 0x90, 0x34, 0x40}),
                   1.0);
  ASSERT_EQ(output.size(), 1U);
  EXPECT_EQ(output[0].text, "…");
  EXPECT_EQ(output[0].runs[0].style.attributes[1], 0x80);
  const auto next = decoder.Push(Make708Packet({0x21, 'A'}), 2.0);
  ASSERT_EQ(next.size(), 1U);
  ASSERT_EQ(next[0].runs.size(), 2U);
  EXPECT_EQ(next[0].runs[0].text, "…");
  EXPECT_EQ(next[0].runs[1].text, "A");
  EXPECT_EQ(next[0].runs[1].style.attributes[0], 0x34);
  EXPECT_EQ(next[0].runs[1].style.attributes[1], 0x40);
  EXPECT_EQ(next[0].runs[1].style.colors[0], 0xFF);
  EXPECT_EQ(next[0].runs[1].style.colors[1], 0x55);
  EXPECT_EQ(next[0].runs[1].style.colors[2], 0x01);
}

TEST(CeaDecoderTest, ResetClears708Pen) {
  CeaDecoder decoder;
  const auto output =
      decoder.Push(Make708Packet({0x25, 0x90, 0x12, 0x40, 'A', 0x8F}), 1.0);
  ASSERT_EQ(output.size(), 2U);
  EXPECT_EQ(output.front().text, "A");
  EXPECT_TRUE(output.front().runs[0].style.has_attributes);
  EXPECT_TRUE(output.back().text.empty());
  decoder.Reset();
  const auto after = decoder.Push(Make708Packet({0x21, 'B'}), 2.0);
  ASSERT_EQ(after.size(), 1U);
  EXPECT_FALSE(after[0].runs[0].style.has_attributes);
}

TEST(CeaDecoderTest, WindowDefinitionVisibilityAndResetKeepPenLifetime) {
  CeaDecoder decoder;
  const auto initial = decoder.Push(
      Make708Packet({0x2B, 0x99, 0x20, 0, 0, 0, 0, 0, 0x90, 0x12, 0x80, 'A'}),
      1.0);
  ASSERT_EQ(initial.size(), 2U);
  EXPECT_EQ(initial.back().window, 1);
  EXPECT_EQ(initial.back().text, "A");
  EXPECT_TRUE(initial.back().runs[0].style.has_attributes);
  const auto visibility = decoder.Push(
      Make708Packet({0x28, 0x8A, 0x02, 0x89, 0x02, 0x8B, 0x02, 0x8B, 0x02}),
      2.0);
  ASSERT_EQ(visibility.size(), 4U);
  EXPECT_TRUE(visibility[0].text.empty());
  EXPECT_EQ(visibility[1].text, "A");
  EXPECT_TRUE(visibility[2].text.empty());
  EXPECT_EQ(visibility[3].text, "A");
  EXPECT_TRUE(visibility[3].runs[0].style.has_attributes);
  const auto reset = decoder.Push(Make708Packet({0x22, 0x8F, 'B'}), 3.0);
  ASSERT_EQ(reset.size(), 2U);
  EXPECT_TRUE(reset[0].text.empty());
  EXPECT_EQ(reset[1].window, 0);
  EXPECT_EQ(reset[1].text, "B");
  EXPECT_FALSE(reset[1].runs[0].style.has_attributes);
}

TEST(CeaDecoderTest, ClearPreservesPenWhileDeleteResetsIt) {
  CeaDecoder decoder;
  const auto output =
      decoder.Push(Make708Packet({0x2E, 0x90, 0x12, 0x80, 0x91, 0x3F, 0x00,
                                  0x00, 'A', 0x88, 0x01, 'B', 0x8C, 0x01, 'C'}),
                   1.0);
  ASSERT_EQ(output.size(), 5U);
  EXPECT_EQ(output[2].text, "B");
  EXPECT_TRUE(output[2].runs[0].style.has_attributes);
  EXPECT_TRUE(output[2].runs[0].style.has_colors);
  EXPECT_TRUE(output[3].text.empty());
  EXPECT_EQ(output[4].text, "C");
  EXPECT_FALSE(output[4].runs[0].style.has_attributes);
  EXPECT_FALSE(output[4].runs[0].style.has_colors);
}

TEST(CeaDecoderTest, DecodesDefined708G2CharactersAsUnicode) {
  const std::array<std::pair<uint8_t, std::string>, 26> characters = {{
      {0x20, " "},      {0x21, "\u00A0"}, {0x25, "\u2026"}, {0x2A, "\u0160"},
      {0x2C, "\u0152"}, {0x30, "\u2588"}, {0x31, "\u2018"}, {0x32, "\u2019"},
      {0x33, "\u201C"}, {0x34, "\u201D"}, {0x35, "\u2022"}, {0x39, "\u2122"},
      {0x3A, "\u0161"}, {0x3C, "\u0153"}, {0x3D, "\u2120"}, {0x3F, "\u0178"},
      {0x76, "\u215B"}, {0x77, "\u215C"}, {0x78, "\u215D"}, {0x79, "\u215E"},
      {0x7A, "\u2502"}, {0x7B, "\u2510"}, {0x7C, "\u2514"}, {0x7D, "\u2500"},
      {0x7E, "\u2518"}, {0x7F, "\u250C"},
  }};
  for (const auto& [code, character] : characters) {
    CeaDecoder decoder;
    const auto output =
        decoder.Push(Make708Packet({0x23, 0x10, code, 0x41}), 2.0);
    ASSERT_EQ(output.size(), 2U) << "G2 code " << static_cast<int>(code);
    EXPECT_EQ(output.back().text, character + "A")
        << "G2 code " << static_cast<int>(code);
  }
}

TEST(CeaDecoderTest, SkipsReserved708G2AndUnsupportedG3Characters) {
  constexpr std::array<std::array<uint8_t, 2>, 8> kReservedG2Ranges = {{
      {0x22, 0x24},
      {0x26, 0x29},
      {0x2B, 0x2B},
      {0x2D, 0x2F},
      {0x36, 0x38},
      {0x3B, 0x3B},
      {0x3E, 0x3E},
      {0x40, 0x75},
  }};
  const auto expect_skipped_and_continued = [](uint8_t code) {
    CeaDecoder decoder;
    const auto output =
        decoder.Push(Make708Packet({0x23, 0x10, code, 0x41}), 2.0);
    ASSERT_EQ(output.size(), 1U) << "EXT1 code " << static_cast<int>(code);
    EXPECT_EQ(output.front().text, "A")
        << "EXT1 code " << static_cast<int>(code);
  };
  for (const auto& [first, last] : kReservedG2Ranges) {
    for (uint8_t code = first; code <= last; ++code) {
      expect_skipped_and_continued(code);
    }
  }
  for (unsigned int code = 0xA0; code <= 0xFF; ++code) {
    expect_skipped_and_continued(static_cast<uint8_t>(code));
  }
}

TEST(CeaDecoderTest, Skips708CommandParametersBeforeFollowingText) {
  std::vector<std::vector<uint8_t>> commands = {
      {0x8D, 0x42},
      {0x90, 0x42, 0x43},
      {0x91, 0x42, 0x43, 0x44},
      {0x92, 0x42, 0x43},
      {0x93},
      {0x94},
      {0x95},
      {0x96},
      {0x97, 0x42, 0x43, 0x44, 0x45},
  };
  for (uint8_t code = 0x11; code <= 0x17; ++code) {
    commands.push_back({code, 0x42});
  }
  for (uint8_t code = 0x19; code <= 0x1F; ++code) {
    commands.push_back({code, 0x42, 0x43});
  }

  for (const auto& command : commands) {
    std::vector<uint8_t> block = {
        static_cast<uint8_t>(0x20 + command.size() + 1)};
    block.insert(block.end(), command.begin(), command.end());
    block.push_back('A');
    CeaDecoder decoder;
    const auto output = decoder.Push(Make708Packet(block), 2.0);
    ASSERT_FALSE(output.empty());
    EXPECT_EQ(output.back().text, "A");
  }
}

TEST(CeaDecoderTest, Decodes708G1Latin1Characters) {
  const std::vector<uint8_t> block = {0x24, 0xA0, 0xE9, 0xFF, 'A'};
  CeaDecoder decoder;
  const auto output = decoder.Push(Make708Packet(block), 2.0);
  ASSERT_FALSE(output.empty());
  EXPECT_EQ(output.back().text, "\u00A0\u00E9\u00FFA");
}

TEST(CeaDecoderTest, Truncated708CommandDoesNotConsumeNextServiceBlock) {
  const std::vector<std::vector<uint8_t>> commands = {
      {0x8D},
      {0x90, 0x42},
      {0x91, 0x42, 0x43},
      {0x92, 0x42},
      {0x97, 0x42, 0x43, 0x44},
      {0x11},
      {0x17},
      {0x19, 0x42},
      {0x1F, 0x42},
  };
  for (const auto& command : commands) {
    std::vector<uint8_t> packet = {static_cast<uint8_t>(0x20 + command.size())};
    packet.insert(packet.end(), command.begin(), command.end());
    packet.insert(packet.end(), {0x41, 'Z'});
    CeaDecoder decoder;
    const auto output = decoder.Push(Make708Packet(packet), 2.0);
    ASSERT_EQ(output.size(), 1U);
    EXPECT_EQ(output.front().service, 2);
    EXPECT_EQ(output.front().text, "Z");
  }
}

TEST(CeaDecoderTest, SkipsFixedLengthExtendedC3ParametersBeforeText) {
  for (uint8_t code = 0x80; code <= 0x8F; ++code) {
    const size_t count = code < 0x88 ? 4 : 5;
    std::vector<uint8_t> packet = {static_cast<uint8_t>(0x20 + 2 + count + 1),
                                   0x10, code};
    packet.insert(packet.end(), count, 0x42);
    packet.push_back(0x41);
    CeaDecoder decoder;
    const auto output = decoder.Push(Make708Packet(packet), 2.0);
    ASSERT_EQ(output.size(), 1U) << static_cast<int>(code);
    EXPECT_EQ(output.back().text, "A") << static_cast<int>(code);
  }
}

TEST(CeaDecoderTest, SkipsVariableLengthExtendedC3ParametersBeforeText) {
  for (uint8_t code = 0x90; code <= 0x9F; ++code) {
    for (const uint8_t length : {0, 1, 5, 26}) {
      for (const uint8_t segment : {0x80, 0xA0, 0xC0, 0xE0}) {
        std::vector<uint8_t> packet = {
            static_cast<uint8_t>(0x20 + 3 + length + 1), 0x10, code,
            static_cast<uint8_t>(segment | length)};
        packet.insert(packet.end(), length, 0x42);
        packet.push_back(0x41);
        CeaDecoder decoder;
        const auto output = decoder.Push(Make708Packet(packet), 2.0);
        ASSERT_EQ(output.size(), 1U) << static_cast<int>(code);
        EXPECT_EQ(output.back().text, "A") << static_cast<int>(code);
      }
    }
  }
}

TEST(CeaDecoderTest, TruncatedExtendedC3DoesNotConsumeNextServiceBlock) {
  for (const std::vector<uint8_t>& block :
       {std::vector<uint8_t>{0x10, 0x80, 0x42, 0x43, 0x44},
        std::vector<uint8_t>{0x10, 0x88, 0x42, 0x43, 0x44, 0x45},
        std::vector<uint8_t>{0x10, 0x90},
        std::vector<uint8_t>{0x10, 0x9F, 0xE3, 0x42, 0x43}}) {
    std::vector<uint8_t> packet = {static_cast<uint8_t>(0x20 + block.size())};
    packet.insert(packet.end(), block.begin(), block.end());
    packet.insert(packet.end(), {0x41, 0x5A});
    CeaDecoder decoder;
    const auto output = decoder.Push(Make708Packet(packet), 2.0);
    ASSERT_EQ(output.size(), 1U);
    EXPECT_EQ(output.front().service, 2);
    EXPECT_EQ(output.front().text, "Z");
  }
}

TEST(CeaDecoderTest, Isolates708ActiveWindowsAcrossServices) {
  CeaDecoder decoder;
  const auto output =
      decoder.Push(Make708Packet({0x22, 0x81, 'A', 0x41, 'B', 0xE2, 0x3F, 0x87,
                                  'C', 0x21, 'D', 0x41, 'E', 0xE1, 0x3F, 'F'}),
                   2.0);
  ASSERT_EQ(output.size(), 6U);
  EXPECT_EQ(output[0].service, 1);
  EXPECT_EQ(output[0].text, "A");
  EXPECT_EQ(output[1].service, 2);
  EXPECT_EQ(output[1].text, "B");
  EXPECT_EQ(output[2].service, 63);
  EXPECT_EQ(output[2].text, "C");
  EXPECT_EQ(output[3].service, 1);
  EXPECT_EQ(output[3].text, "AD");
  EXPECT_EQ(output[4].service, 2);
  EXPECT_EQ(output[4].text, "BE");
  EXPECT_EQ(output[5].service, 63);
  EXPECT_EQ(output[5].text, "CF");
}

TEST(CeaDecoderTest, Preserves708WindowAnchorCoordinates) {
  CeaDecoder decoder;
  const auto output = decoder.Push(
      Make708Packet({0x28, 0x98, 0x20, 70, 209, 0x82, 0x03, 0x00, 'A'}), 2.0);
  ASSERT_EQ(output.size(), 2U);
  EXPECT_EQ(output.back().row, 70);
  EXPECT_EQ(output.back().column, 209);
  EXPECT_FALSE(output.back().relative_positioning);
  EXPECT_EQ(output.back().anchor_point, 8);
  EXPECT_EQ(output.back().rows, 3);
  EXPECT_EQ(output.back().columns, 4);
}

TEST(CeaDecoderTest, PreservesRelative708WindowAnchorOnRedefinition) {
  CeaDecoder decoder;
  const auto output = decoder.Push(
      Make708Packet({0x30, 0x98, 0x20, 70, 209, 0x82, 0x03, 0x00, 'A', 0x98,
                     0x20, 0xE3, 99, 0x40, 0x00, 0x00, 'B'}),
      2.0);
  ASSERT_EQ(output.size(), 4U);
  EXPECT_FALSE(output[1].relative_positioning);
  EXPECT_EQ(output[1].anchor_point, 8);
  EXPECT_TRUE(output.back().relative_positioning);
  EXPECT_EQ(output.back().row, 99);
  EXPECT_EQ(output.back().column, 99);
  EXPECT_EQ(output.back().anchor_point, 4);
  EXPECT_EQ(output.back().text, "B");
}

TEST(CeaDecoderTest, Defining708WindowSelectsItForSubsequentText) {
  CeaDecoder decoder;
  const auto output = decoder.Push(
      Make708Packet({0x28, 0x99, 0x20, 0x01, 0x02, 0x00, 0x00, 0x00, 'A'}),
      2.0);
  ASSERT_EQ(output.size(), 2U);
  EXPECT_EQ(output.back().row, 1);
  EXPECT_EQ(output.back().column, 2);
  EXPECT_EQ(output.back().text, "A");
}

TEST(CeaDecoderTest, Truncated708DefinitionDoesNotChangeCurrentWindow) {
  CeaDecoder decoder;
  const auto initial = decoder.Push(
      Make708Packet({0x28, 0x99, 0x20, 0x01, 0x02, 0x00, 0x00, 0x00, 'A'}),
      1.0);
  ASSERT_EQ(initial.size(), 2U);
  const auto truncated =
      decoder.Push(Make708Packet({0x24, 0x9A, 0x20, 0x03, 0x04}), 2.0);
  EXPECT_TRUE(truncated.empty());
  const auto after = decoder.Push(Make708Packet({0x21, 'B'}), 3.0);
  ASSERT_EQ(after.size(), 1U);
  EXPECT_EQ(after.front().text, "AB");
  EXPECT_EQ(after.front().row, 1);
}

TEST(CeaDecoderTest, Defining708WindowKeepsOtherServiceSelection) {
  CeaDecoder decoder;
  const auto output = decoder.Push(
      Make708Packet({0x28, 0x99, 0x20, 0x01, 0x02, 0x00, 0x00, 0x00,
                     'A',  0x48, 0x9A, 0x20, 0x03, 0x04, 0x00, 0x00,
                     0x00, 'B',  0x21, 'C',  0x41, 'D'}),
      2.0);
  ASSERT_EQ(output.size(), 6U);
  EXPECT_EQ(output[4].service, 1);
  EXPECT_EQ(output[4].text, "AC");
  EXPECT_EQ(output[5].service, 2);
  EXPECT_EQ(output[5].text, "BD");
}

TEST(CeaDecoderTest, Isolates708WindowDefinitionsAndMasks) {
  CeaDecoder decoder;
  const auto output = decoder.Push(
      Make708Packet({0x28, 0x98, 0x20, 0x01, 0x02, 0x00, 0x00, 0x00, 'A',
                     0x48, 0x98, 0x20, 0x03, 0x04, 0x00, 0x00, 0x00, 'B',
                     0x42, 0x8A, 0x01, 0x21, 'C',  0x42, 0x8B, 0x01}),
      2.0);
  ASSERT_EQ(output.size(), 7U);
  EXPECT_EQ(output[1].service, 1);
  EXPECT_EQ(output[1].text, "A");
  EXPECT_EQ(output[1].row, 1);
  EXPECT_EQ(output[1].column, 2);
  EXPECT_EQ(output[3].service, 2);
  EXPECT_EQ(output[3].text, "B");
  EXPECT_EQ(output[3].row, 3);
  EXPECT_EQ(output[3].column, 4);
  EXPECT_EQ(output[4].service, 2);
  EXPECT_TRUE(output[4].text.empty());
  EXPECT_EQ(output[5].service, 1);
  EXPECT_EQ(output[5].text, "AC");
  EXPECT_EQ(output[5].row, 1);
  EXPECT_EQ(output[6].service, 2);
  EXPECT_EQ(output[6].text, "B");
}

TEST(CeaDecoderTest, Isolates708ServiceClearAndResetCommands) {
  for (const uint8_t command : {0x0C, 0x8F}) {
    CeaDecoder decoder;
    const auto output =
        decoder.Push(Make708Packet({0x21, 'A', 0x41, 'B', 0x21, command, 0x41,
                                    'C', 0x21, 'D'}),
                     2.0);
    ASSERT_EQ(output.size(), 5U) << static_cast<int>(command);
    EXPECT_EQ(output[2].service, 1);
    EXPECT_TRUE(output[2].text.empty());
    EXPECT_EQ(output[3].service, 2);
    EXPECT_EQ(output[3].text, "BC");
    EXPECT_EQ(output[4].service, 1);
    EXPECT_EQ(output[4].text, "D");
  }
}

TEST(CeaDecoderTest, ResetClearsAll708ServicesAndActiveWindows) {
  CeaDecoder decoder;
  const auto before = decoder.Push(
      Make708Packet({0x22, 0x81, 'A', 0xE2, 0x3F, 0x87, 'B'}), 1.0);
  ASSERT_EQ(before.size(), 2U);
  decoder.Reset();
  const auto after =
      decoder.Push(Make708Packet({0x21, 'C', 0xE1, 0x3F, 'D', 0x22, 0x81, 'E',
                                  0xE2, 0x3F, 0x87, 'F'}),
                   2.0);
  ASSERT_EQ(after.size(), 6U);
  EXPECT_EQ(after[0].service, 1);
  EXPECT_EQ(after[0].text, "C");
  EXPECT_EQ(after[1].service, 63);
  EXPECT_EQ(after[1].text, "D");
  EXPECT_EQ(after[2].service, 1);
  EXPECT_EQ(after[2].text, "C");
  EXPECT_EQ(after[3].service, 1);
  EXPECT_EQ(after[3].text, "E");
  EXPECT_EQ(after[4].service, 63);
  EXPECT_EQ(after[4].text, "D");
  EXPECT_EQ(after[5].service, 63);
  EXPECT_EQ(after[5].text, "F");
}

TEST(CeaDecoderTest, Reports608RowAndCommonIndentOfTheDisplayedText) {
  CeaDecoder decoder;
  const std::array<uint8_t, 18> data = {0xFC, 0x14, 0x20, 0xFC, 0x12, 0x74,
                                        0xFC, 'A',  'B',  0xFC, 0x15, 0x52,
                                        0xFC, 'C',  'D',  0xFC, 0x14, 0x2F};
  const std::vector<CaptionSnapshot> output = decoder.Push(data, 1.0);
  ASSERT_EQ(output.size(), 1U);
  EXPECT_FALSE(output[0].digital);
  EXPECT_EQ(output[0].row, 3);
  EXPECT_EQ(output[0].column, 4);
  EXPECT_EQ(output[0].text, "    AB\nCD");
}

TEST(CeaDecoderTest, Reports608OriginWhenTheScreenIsEmpty) {
  CeaDecoder decoder;
  const std::array<uint8_t, 9> data = {0xFC, 0x14, 0x29, 0xFC, 0x14,
                                       0x2C, 0xFC, 0x14, 0x2C};
  const std::vector<CaptionSnapshot> output = decoder.Push(data, 1.0);
  ASSERT_FALSE(output.empty());
  EXPECT_EQ(output.back().text, "");
  EXPECT_EQ(output.back().row, 0);
  EXPECT_EQ(output.back().column, 0);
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
