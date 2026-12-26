#include "umbra/text/ttml_sample.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "gtest/gtest.h"

namespace umbra::text {
namespace {

constexpr std::string_view kSignature("\x89PNG\r\n\x1a\n", 8);
constexpr std::string_view kDocument = "<tt><body/></tt>";
constexpr std::size_t kMaxImages = 16;

std::string BigEndian(std::uint32_t value) {
  return {static_cast<char>(value >> 24U), static_cast<char>(value >> 16U),
          static_cast<char>(value >> 8U), static_cast<char>(value)};
}

std::string Chunk(std::string_view type, std::string_view data) {
  return BigEndian(static_cast<std::uint32_t>(data.size())) +
         std::string(type) + std::string(data) + "crc!";
}

std::string Png(std::string_view data) {
  return std::string(kSignature) + Chunk("IDAT", data) + Chunk("IEND", "");
}

TEST(TtmlSampleTest, LeavesADocumentWithoutImagesWhole) {
  const TtmlSample split = SplitTtmlSample(kDocument, kMaxImages);
  EXPECT_EQ(split.document, kDocument);
  EXPECT_TRUE(split.images.empty());
}

TEST(TtmlSampleTest, NamesEachAppendedImageBySubsampleIndex) {
  const std::string first = Png("first");
  const std::string second = Png("second");
  const std::string sample = std::string(kDocument) + first + second;
  const TtmlSample split = SplitTtmlSample(sample, kMaxImages);
  EXPECT_EQ(split.document, kDocument);
  ASSERT_EQ(split.images.size(), 4U);
  EXPECT_EQ(split.images.at("urn:mpeg:14496-30:subs:1"), first);
  EXPECT_EQ(split.images.at("urn:mpeg:14496-30:subs:2"), second);
  EXPECT_EQ(split.images.at("urn:mpeg:14496-30:1"), first);
  EXPECT_EQ(split.images.at("urn:mpeg:14496-30:2"), second);
}

TEST(TtmlSampleTest, DoesNotEndAnImageAtBytesThatOnlyLookLikeAnotherOne) {
  const std::string nested = Png(Png("thumbnail") + "tail");
  const TtmlSample split =
      SplitTtmlSample(std::string(kDocument) + nested, kMaxImages);
  ASSERT_EQ(split.images.size(), 2U);
  EXPECT_EQ(split.images.at("urn:mpeg:14496-30:subs:1"), nested);
}

TEST(TtmlSampleTest, KeepsTheImagesBeforeATruncatedOne) {
  const std::string whole = Png("whole");
  const std::string cut = Png("cut");
  for (std::size_t length = 0; length < cut.size(); ++length) {
    SCOPED_TRACE(length);
    const std::string sample =
        std::string(kDocument) + whole + cut.substr(0, length);
    const TtmlSample split = SplitTtmlSample(sample, kMaxImages);
    EXPECT_EQ(split.document, kDocument);
    ASSERT_EQ(split.images.size(), 2U);
    EXPECT_EQ(split.images.at("urn:mpeg:14496-30:subs:1"), whole);
  }
}

TEST(TtmlSampleTest, KeepsTheDocumentWhenAChunkClaimsMoreThanTheSample) {
  const std::string sample = std::string(kDocument) + std::string(kSignature) +
                             BigEndian(0xffffffffU) + "IDAT" + "data" + "crc!";
  const TtmlSample split = SplitTtmlSample(sample, kMaxImages);
  EXPECT_EQ(split.document, kDocument);
  EXPECT_TRUE(split.images.empty());
}

TEST(TtmlSampleTest, StopsAtTheImageLimit) {
  const std::string sample =
      std::string(kDocument) + Png("a") + Png("b") + Png("c");
  const TtmlSample split = SplitTtmlSample(sample, 2);
  EXPECT_TRUE(split.images.contains("urn:mpeg:14496-30:subs:2"));
  EXPECT_TRUE(split.images.contains("urn:mpeg:14496-30:2"));
  EXPECT_FALSE(split.images.contains("urn:mpeg:14496-30:subs:3"));
  EXPECT_FALSE(split.images.contains("urn:mpeg:14496-30:3"));
}

}
}
