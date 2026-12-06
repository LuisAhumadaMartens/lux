#include "umbra/pipeline/dash_index_resolver.h"

#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/status.h"
#include "gtest/gtest.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/shared_bytes.h"
#include "umbra/manifest/segment.h"
#include "umbra/manifest/segment_index.h"

namespace umbra::pipeline {
namespace {

using manifest::ByteRange;
using manifest::IndexLocation;

void U32(std::vector<std::uint8_t>& out, std::uint32_t value) {
  for (int shift = 24; shift >= 0; shift -= 8) {
    out.push_back(static_cast<std::uint8_t>(value >> shift));
  }
}

void U64(std::vector<std::uint8_t>& out, std::uint64_t value) {
  U32(out, static_cast<std::uint32_t>(value >> 32));
  U32(out, static_cast<std::uint32_t>(value));
}

std::vector<std::uint8_t> Sidx(std::uint32_t timescale = 3,
                               std::uint64_t earliest = 1,
                               std::uint64_t offset = 5,
                               std::uint32_t first_size = 100,
                               std::uint32_t duration = 1,
                               bool version1 = false) {
  std::vector<std::uint8_t> out;
  U32(out, version1 ? 64 : 56);
  U32(out, 0x73696478);
  U32(out, version1 ? 0x01000000 : 0);
  U32(out, 1);
  U32(out, timescale);
  if (version1) {
    U64(out, earliest);
    U64(out, offset);
  } else {
    U32(out, static_cast<std::uint32_t>(earliest));
    U32(out, static_cast<std::uint32_t>(offset));
  }
  U32(out, 2);
  U32(out, first_size);
  U32(out, duration);
  U32(out, 0);
  U32(out, 200);
  U32(out, duration);
  U32(out, 0);
  return out;
}

IndexLocation Location(std::int64_t offset, std::int64_t size, bool exact) {
  return {.source = IndexLocation::Source::kDashSegmentIndexBox,
          .uri = "video.mp4",
          .byte_range = ByteRange{.offset = offset, .length = size},
          .init_section = std::nullopt,
          .index_range_exact = exact,
          .period_start = penumbra::MediaTime::Zero(),
          .presentation_time_offset = 0,
          .timescale = 1};
}

TEST(DashIndexResolverTest, ResolvesExactRangesAndCarriesInitialization) {
  auto bytes = Sidx();
  auto location = Location(1000, static_cast<std::int64_t>(bytes.size()), true);
  location.init_section =
      manifest::InitSection{.uri = "init.mp4",
                            .byte_range = ByteRange{.offset = 0, .length = 100},
                            .key_index = std::nullopt};
  auto result = CreateDashIndexResolver()->ParseIndex(
      location, "https://example.test/video.mp4",
      penumbra::SharedBytes::Copy(bytes));
  ASSERT_TRUE(result.ok()) << result.status();
  const auto& index = **result;
  ASSERT_EQ(index.size(), 2);
  EXPECT_EQ(index.FirstSequenceNumber(), 1);
  EXPECT_EQ(index.At(0).uri, "https://example.test/video.mp4");
  EXPECT_EQ(index.At(0).byte_range, (ByteRange{.offset = 1061, .length = 100}));
  EXPECT_EQ(index.At(1).byte_range, (ByteRange{.offset = 1161, .length = 200}));
  EXPECT_EQ(index.At(0).start.InMicroseconds(), 333333);
  EXPECT_EQ(index.At(0).duration.InMicroseconds(), 333333);
  EXPECT_EQ(index.At(1).start.InMicroseconds(), 666666);
  EXPECT_EQ(index.At(1).duration.InMicroseconds(), 333334);
  EXPECT_EQ(index.At(0).init_index, 0);
  ASSERT_EQ(index.InitSections().size(), 1);
  EXPECT_EQ(index.InitSections()[0], *location.init_section);
  EXPECT_EQ(index.FindByTime(index.At(1).start), 1);
  EXPECT_EQ(index.FindBySequence(2), 1);
}

TEST(DashIndexResolverTest, ScansNonExactBoxRangeAndUsesActualBoxEnd) {
  std::vector<std::uint8_t> bytes;
  U32(bytes, 8);
  U32(bytes, 0x66726565);
  auto sidx = Sidx(1000, 9000, 7, 100, 1000, true);
  bytes.insert(bytes.end(), sidx.begin(), sidx.end());
  U32(bytes, 8);
  U32(bytes, 0x66726565);
  auto resolver = CreateDashIndexResolver();
  auto location = Location(100, static_cast<std::int64_t>(bytes.size()), false);
  auto result = resolver->ParseIndex(location, "video",
                                     penumbra::SharedBytes::Copy(bytes));
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_EQ((**result).At(0).byte_range,
            (ByteRange{.offset = 179, .length = 100}));
  EXPECT_EQ((**result).At(0).start.InMicroseconds(), 9000000);
  EXPECT_FALSE((**result).At(0).init_index.has_value());
  location.index_range_exact = true;
  EXPECT_FALSE(
      resolver
          ->ParseIndex(location, "video", penumbra::SharedBytes::Copy(bytes))
          .ok());
}

TEST(DashIndexResolverTest, InfersInitializationFromCompleteResourcePrefix) {
  std::vector<std::uint8_t> bytes;
  U32(bytes, 8);
  U32(bytes, 0x66747970);
  U32(bytes, 8);
  U32(bytes, 0x6d6f6f76);
  const auto sidx = Sidx();
  bytes.insert(bytes.end(), sidx.begin(), sidx.end());
  auto resolver = CreateDashIndexResolver();
  auto location = Location(0, static_cast<std::int64_t>(bytes.size()), false);
  auto result = resolver->ParseIndex(location, "https://example.test/video.mp4",
                                     penumbra::SharedBytes::Copy(bytes));
  ASSERT_TRUE(result.ok()) << result.status();
  ASSERT_EQ((**result).InitSections().size(), 1U);
  EXPECT_EQ((**result).InitSections()[0].uri, "https://example.test/video.mp4");
  EXPECT_EQ((**result).InitSections()[0].byte_range,
            (ByteRange{.offset = 0, .length = 16}));
  EXPECT_EQ((**result).At(0).init_index, 0);
  EXPECT_EQ((**result).At(1).init_index, 0);
  EXPECT_EQ((**result).At(0).byte_range,
            (ByteRange{.offset = 77, .length = 100}));

  location.source = IndexLocation::Source::kDashSegmentBase;
  location.byte_range.reset();
  result = resolver->ParseIndex(location, "https://example.test/video.mp4",
                                penumbra::SharedBytes::Copy(bytes));
  ASSERT_TRUE(result.ok()) << result.status();
  ASSERT_EQ((**result).InitSections().size(), 1U);
  EXPECT_EQ((**result).InitSections()[0].byte_range,
            (ByteRange{.offset = 0, .length = 16}));

  location.init_section = manifest::InitSection{.uri = "explicit.mp4",
                                                .byte_range = std::nullopt,
                                                .key_index = std::nullopt};
  result = resolver->ParseIndex(location, "https://example.test/video.mp4",
                                penumbra::SharedBytes::Copy(bytes));
  ASSERT_TRUE(result.ok()) << result.status();
  ASSERT_EQ((**result).InitSections().size(), 1U);
  EXPECT_EQ((**result).InitSections()[0], *location.init_section);
}

TEST(DashIndexResolverTest, DoesNotInferAmbiguousInitialization) {
  auto resolver = CreateDashIndexResolver();
  for (const auto& types :
       {std::vector<std::uint32_t>{0x66747970},
        std::vector<std::uint32_t>{0x6d6f6f76, 0x66747970},
        std::vector<std::uint32_t>{0x66747970, 0x66726565, 0x6d6f6f76}}) {
    std::vector<std::uint8_t> bytes;
    for (const auto type : types) {
      U32(bytes, 8);
      U32(bytes, type);
    }
    const auto sidx = Sidx();
    bytes.insert(bytes.end(), sidx.begin(), sidx.end());
    const auto location =
        Location(0, static_cast<std::int64_t>(bytes.size()), false);
    const auto result = resolver->ParseIndex(
        location, "video", penumbra::SharedBytes::Copy(bytes));
    ASSERT_TRUE(result.ok()) << result.status();
    EXPECT_TRUE((**result).InitSections().empty());
  }
  std::vector<std::uint8_t> bytes;
  U32(bytes, 8);
  U32(bytes, 0x66747970);
  U32(bytes, 8);
  U32(bytes, 0x6d6f6f76);
  const auto sidx = Sidx();
  bytes.insert(bytes.end(), sidx.begin(), sidx.end());
  const auto result = resolver->ParseIndex(
      Location(100, static_cast<std::int64_t>(bytes.size()), false), "video",
      penumbra::SharedBytes::Copy(bytes));
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_TRUE((**result).InitSections().empty());
}

TEST(DashIndexResolverTest, MapsPeriodAndOffsetAcrossDifferentTimescales) {
  auto bytes = Sidx(3, 1, 0, 100, 1);
  auto location = Location(0, static_cast<std::int64_t>(bytes.size()), true);
  location.period_start = penumbra::MediaTime::FromSeconds(10);
  location.presentation_time_offset = 1;
  location.timescale = 2;
  auto result = CreateDashIndexResolver()->ParseIndex(
      location, "video", penumbra::SharedBytes::Copy(bytes));
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_EQ((**result).At(0).start.InMicroseconds(), 9833333);
  EXPECT_EQ((**result).At(0).duration.InMicroseconds(), 333333);
  EXPECT_EQ((**result).At(1).start.InMicroseconds(), 10166666);
  location.period_start = penumbra::MediaTime::Infinite();
  EXPECT_FALSE(
      CreateDashIndexResolver()
          ->ParseIndex(location, "video", penumbra::SharedBytes::Copy(bytes))
          .ok());
}

TEST(DashIndexResolverTest, HandlesLargeTimescaleAndFractionalOffsetRounding) {
  auto bytes = Sidx(4000000000U, 4000000000ULL, 0, 100, 4000000, true);
  auto location = Location(0, static_cast<std::int64_t>(bytes.size()), true);
  location.presentation_time_offset = 1;
  location.timescale = 3;
  auto result = CreateDashIndexResolver()->ParseIndex(
      location, "video", penumbra::SharedBytes::Copy(bytes));
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_EQ((**result).At(0).start.InMicroseconds(), 666666);
  EXPECT_EQ((**result).At(0).duration.InMicroseconds(), 1000);
}

TEST(DashIndexResolverTest, HandlesExtendedBoxHeaderWithoutRange) {
  const auto ordinary = Sidx();
  std::vector<std::uint8_t> bytes;
  U32(bytes, 1);
  U32(bytes, 0x73696478);
  U64(bytes, ordinary.size() + 8);
  bytes.insert(bytes.end(), ordinary.begin() + 8, ordinary.end());
  IndexLocation location;
  location.source = IndexLocation::Source::kDashSegmentBase;
  auto result = CreateDashIndexResolver()->ParseIndex(
      location, "video", penumbra::SharedBytes::Copy(bytes));
  ASSERT_TRUE(result.ok()) << result.status();
  EXPECT_EQ((**result).At(0).byte_range,
            (ByteRange{.offset = 69, .length = 100}));
}

TEST(DashIndexResolverTest, RejectsMalformedInputAndUnsupportedReferences) {
  auto resolver = CreateDashIndexResolver();
  auto check = [&](std::vector<std::uint8_t> bytes) {
    return resolver->ParseIndex(
        Location(0, static_cast<std::int64_t>(bytes.size()), true), "video",
        penumbra::SharedBytes::Copy(bytes));
  };
  EXPECT_FALSE(check(Sidx(0)).ok());
  EXPECT_FALSE(check(Sidx(3, 1, 0, 0)).ok());
  EXPECT_FALSE(check(Sidx(3, 1, 0, 100, 0)).ok());
  EXPECT_FALSE(check(Sidx(3, 1, 0, 0x80000064)).ok());
  EXPECT_FALSE(
      check(Sidx(3, 1, std::numeric_limits<std::uint64_t>::max(), 100, 1, true))
          .ok());
  EXPECT_FALSE(
      check(Sidx(1, std::numeric_limits<std::uint64_t>::max(), 0, 100, 1, true))
          .ok());
  EXPECT_FALSE(
      check(Sidx(0xffffffff, std::numeric_limits<std::uint64_t>::max() - 1, 0,
                 100, 2, true))
          .ok());
  EXPECT_FALSE(check(Sidx(0xffffffff, 0, 0, 100, 1)).ok());
  auto truncated = Sidx();
  truncated.pop_back();
  EXPECT_FALSE(check(truncated).ok());
  auto unsupported = Sidx();
  unsupported[8] = 2;
  EXPECT_EQ(check(unsupported).status().code(),
            absl::StatusCode::kUnimplemented);
  auto hls = Location(0, 56, true);
  hls.source = IndexLocation::Source::kHlsMediaPlaylist;
  EXPECT_EQ(
      resolver->ParseIndex(hls, "video", penumbra::SharedBytes::Copy(Sidx()))
          .status()
          .code(),
      absl::StatusCode::kUnimplemented);
}

TEST(DashIndexResolverTest, RejectsAmbiguousAndMissingBoxes) {
  auto resolver = CreateDashIndexResolver();
  auto first = Sidx();
  auto second = Sidx();
  first.insert(first.end(), second.begin(), second.end());
  auto location = Location(0, static_cast<std::int64_t>(first.size()), false);
  EXPECT_EQ(
      resolver
          ->ParseIndex(location, "video", penumbra::SharedBytes::Copy(first))
          .status()
          .code(),
      absl::StatusCode::kUnimplemented);
  std::vector<std::uint8_t> free_box;
  U32(free_box, 8);
  U32(free_box, 0x66726565);
  location = Location(0, 8, false);
  EXPECT_FALSE(
      resolver
          ->ParseIndex(location, "video", penumbra::SharedBytes::Copy(free_box))
          .ok());
  location.byte_range.reset();
  EXPECT_FALSE(
      resolver
          ->ParseIndex(location, "video", penumbra::SharedBytes::Copy(first))
          .ok());
}

TEST(DashIndexResolverTest, RejectsBadRangesAndInitialization) {
  auto resolver = CreateDashIndexResolver();
  auto bytes = penumbra::SharedBytes::Copy(Sidx());
  for (auto range :
       {ByteRange{.offset = -1, .length = 56},
        ByteRange{.offset = 0, .length = 55},
        ByteRange{.offset = std::numeric_limits<std::int64_t>::max() - 10,
                  .length = 56}}) {
    auto location = Location(range.offset, range.length, true);
    EXPECT_FALSE(resolver->ParseIndex(location, "video", bytes).ok());
  }
  auto location = Location(0, 56, true);
  location.init_section = manifest::InitSection{
      .uri = "", .byte_range = std::nullopt, .key_index = std::nullopt};
  EXPECT_FALSE(resolver->ParseIndex(location, "video", bytes).ok());
  location.init_section =
      manifest::InitSection{.uri = "init",
                            .byte_range = ByteRange{.offset = 0, .length = 0},
                            .key_index = std::nullopt};
  EXPECT_FALSE(resolver->ParseIndex(location, "video", bytes).ok());
  location.init_section = manifest::InitSection{
      .uri = "init", .byte_range = std::nullopt, .key_index = 0};
  EXPECT_FALSE(resolver->ParseIndex(location, "video", bytes).ok());
  location.init_section.reset();
  location.byte_range = ByteRange{
      .offset = std::numeric_limits<std::int64_t>::max() - 56, .length = 56};
  EXPECT_FALSE(resolver->ParseIndex(location, "video", bytes).ok());
  location = Location(0, 56, true);
  location.period_start = penumbra::MediaTime::FromMicroseconds(
      std::numeric_limits<std::int64_t>::max() - 2);
  EXPECT_FALSE(resolver->ParseIndex(location, "video", bytes).ok());
}

}
}
