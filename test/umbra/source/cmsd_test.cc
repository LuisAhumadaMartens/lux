#include "umbra/source/cmsd.h"

#include <cstdint>
#include <optional>
#include <vector>

#include "gtest/gtest.h"
#include "penumbra/interface/http_transport.h"

namespace umbra::source {
namespace {

using Value = std::optional<std::int64_t>;

TEST(CmsdTest, ParsesTheServerIdentifierAndParameters) {
  const CmsdHints hints =
      ParseCmsdDynamic("\"CDNA-312.663\";etp=11500;rtt=16;mb=5000");
  EXPECT_EQ(hints.estimated_throughput_kbps, Value(11500));
  EXPECT_EQ(hints.max_bitrate_kbps, Value(5000));
}

TEST(CmsdTest, ParsesBareDictionaryMembers) {
  const CmsdHints hints = ParseCmsdDynamic("etp=800, mb=2500");
  EXPECT_EQ(hints.estimated_throughput_kbps, Value(800));
  EXPECT_EQ(hints.max_bitrate_kbps, Value(2500));
}

TEST(CmsdTest, TakesTheLowestValueAcrossServers) {
  const CmsdHints hints = ParseCmsdDynamic(
      R"("A";etp=9000;mb=6000, "B";etp=4000;mb=8000, "C";rtt=5)");
  EXPECT_EQ(hints.estimated_throughput_kbps, Value(4000));
  EXPECT_EQ(hints.max_bitrate_kbps, Value(6000));
}

TEST(CmsdTest, IgnoresCommasAndSemicolonsInsideQuotedIdentifiers) {
  const CmsdHints hints = ParseCmsdDynamic(R"("a,b;mb=1";mb=7000)");
  EXPECT_EQ(hints.max_bitrate_kbps, Value(7000));
  EXPECT_FALSE(hints.estimated_throughput_kbps.has_value());
}

TEST(CmsdTest, IgnoresEscapedQuotesInsideIdentifiers) {
  const CmsdHints hints = ParseCmsdDynamic(R"("a\";mb=1";etp=300)");
  EXPECT_EQ(hints.estimated_throughput_kbps, Value(300));
  EXPECT_FALSE(hints.max_bitrate_kbps.has_value());
}

TEST(CmsdTest, DropsInvalidValues) {
  for (const char* text :
       {"\"A\";mb=0", "\"A\";mb=-5", "\"A\";mb=1.5", "\"A\";mb=abc",
        "\"A\";mb=", "\"A\";mb=1000000000000000", "\"A\";mb", "", ",,;;"}) {
    const CmsdHints hints = ParseCmsdDynamic(text);
    EXPECT_FALSE(hints.max_bitrate_kbps.has_value()) << text;
    EXPECT_FALSE(hints.estimated_throughput_kbps.has_value()) << text;
  }
}

TEST(CmsdTest, KeepsTheValidValueWhenAnotherIsInvalid) {
  const CmsdHints hints = ParseCmsdDynamic("\"A\";mb=oops;etp=640");
  EXPECT_FALSE(hints.max_bitrate_kbps.has_value());
  EXPECT_EQ(hints.estimated_throughput_kbps, Value(640));
}

TEST(CmsdTest, AcceptsTheLargestRepresentableInteger) {
  const CmsdHints hints = ParseCmsdDynamic("\"A\";mb=999999999999999");
  EXPECT_EQ(hints.max_bitrate_kbps, Value(999999999999999));
}

TEST(CmsdTest, ReadsDynamicHeadersCaseInsensitivelyAndJoinsRepeats) {
  const std::vector<penumbra::HttpHeader> headers = {
      {.name = "Content-Type", .value = "video/mp4"},
      {.name = "CMSD-Dynamic", .value = "\"A\";mb=5000"},
      {.name = "cmsd-dynamic", .value = "\"B\";mb=3000;etp=2000"},
      {.name = "CMSD-Static", .value = "ot=v,mb=1"}};
  const CmsdHints hints = CmsdHintsFromHeaders(headers);
  EXPECT_EQ(hints.max_bitrate_kbps, Value(3000));
  EXPECT_EQ(hints.estimated_throughput_kbps, Value(2000));
}

TEST(CmsdTest, ReturnsNoHintsWithoutTheHeader) {
  const std::vector<penumbra::HttpHeader> headers = {
      {.name = "CMSD-Static", .value = "mb=100"}};
  const CmsdHints hints = CmsdHintsFromHeaders(headers);
  EXPECT_FALSE(hints.max_bitrate_kbps.has_value());
  EXPECT_FALSE(hints.estimated_throughput_kbps.has_value());
}

}
}
