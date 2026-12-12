#include <cstdint>
#include <string>
#include <vector>

#include "gtest/gtest.h"
#include "lux/cli/args.h"

namespace lux::cli {
namespace {

TEST(ArgumentsTest, ParsesRepeatableSettingsAndOptions) {
  const ParseResult result = ParseArguments(
      {"--headless", "--set", "network.http.read_timeout_ms=2000", "--set",
       "abr.enabled=false", "--start", "4.5", "--stats", "--log-level",
       "warning", "--trace", "player,buffer", "movie.mkv"});
  ASSERT_TRUE(result.error.empty());
  EXPECT_TRUE(result.options.headless);
  EXPECT_EQ(result.options.assignments.size(), 2U);
  EXPECT_EQ(result.options.start_seconds, 4.5);
  EXPECT_TRUE(result.options.stats);
  EXPECT_EQ(result.options.log_level, "warning");
  EXPECT_EQ(result.options.trace_categories, "player,buffer");
  EXPECT_EQ(result.options.source, "movie.mkv");
}

TEST(ArgumentsTest, ParsesTheHeadlessDisplaySize) {
  const ParseResult result =
      ParseArguments({"--headless", "--display-size", "640x360", "movie.mkv"});
  ASSERT_TRUE(result.error.empty());
  ASSERT_TRUE(result.options.display_size.has_value());
  EXPECT_EQ(result.options.display_size->width, 640);
  EXPECT_EQ(result.options.display_size->height, 360);
}

TEST(ArgumentsTest, TheDisplaySizeIsUnsetByDefault) {
  const ParseResult result = ParseArguments({"--headless", "movie.mkv"});
  ASSERT_TRUE(result.error.empty());
  EXPECT_FALSE(result.options.display_size.has_value());
}

TEST(ArgumentsTest, RejectsMalformedDisplaySizes) {
  for (const char* value :
       {"640", "640x", "x360", "0x360", "640x0", "-640x360", "640x-360",
        "640X360", "640x360x2", "6.4x360", "640 x360", "", "99999999999x360"}) {
    const ParseResult result =
        ParseArguments({"--headless", "--display-size", value, "movie.mkv"});
    EXPECT_EQ(result.error,
              "--display-size requires <width>x<height> in pixels")
        << value;
  }
}

TEST(ArgumentsTest, TheDisplaySizeNeedsAValue) {
  EXPECT_FALSE(ParseArguments({"--headless", "--display-size"}).error.empty());
}

TEST(ArgumentsTest, TheDisplaySizeNeedsAHeadlessRun) {
  const ParseResult result =
      ParseArguments({"--display-size", "640x360", "movie.mkv"});
  EXPECT_EQ(result.error, "--display-size requires --headless");
}

TEST(ArgumentsTest, HelpListsTheDisplaySize) {
  EXPECT_NE(HelpText().find("--display-size <WxH>"), std::string::npos);
}

TEST(ArgumentsTest, RejectsMissingSource) {
  const ParseResult result = ParseArguments({"--headless"});
  EXPECT_EQ(result.error, "a URL or path is required");
}

TEST(ArgumentsTest, ObservabilityFlagsAreOptional) {
  const ParseResult result = ParseArguments({"movie.mkv"});
  ASSERT_TRUE(result.error.empty());
  EXPECT_FALSE(result.options.log_level.has_value());
  EXPECT_FALSE(result.options.trace_categories.has_value());
  const ParseResult empty_trace = ParseArguments({"--trace", "", "movie.mkv"});
  ASSERT_TRUE(empty_trace.error.empty());
  ASSERT_TRUE(empty_trace.options.trace_categories.has_value());
  EXPECT_TRUE(empty_trace.options.trace_categories->empty());
}

TEST(ArgumentsTest, EndsOptionsBeforeDashPrefixedSource) {
  const ParseResult result = ParseArguments({"--headless", "--", "-movie.mkv"});
  ASSERT_TRUE(result.error.empty());
  EXPECT_TRUE(result.options.headless);
  EXPECT_EQ(result.options.source, "-movie.mkv");
  EXPECT_EQ(ParseArguments({"--", "--headless"}).options.source, "--headless");
  EXPECT_EQ(ParseArguments({"--"}).error, "a URL or path is required");
  EXPECT_EQ(ParseArguments({"movie.mkv", "--", "--headless"}).error,
            "only one source may be specified");
  EXPECT_EQ(ParseArguments({"--start", "--", "movie.mkv"}).error,
            "--start requires a value");
  EXPECT_EQ(ParseArguments({"--unknown"}).error, "unknown option: --unknown");
}

TEST(ArgumentsTest, ParsesCaBundlePath) {
  const auto result =
      ParseArguments({"--ca-bundle", "roots.pem", "https://localhost/video"});
  ASSERT_TRUE(result.error.empty());
  ASSERT_TRUE(result.options.ca_bundle_path.has_value());
  EXPECT_EQ(*result.options.ca_bundle_path, "roots.pem");
  EXPECT_EQ(ParseArguments({"--ca-bundle"}).error,
            "--ca-bundle requires a value");
  EXPECT_EQ(ParseArguments({"--ca-bundle", "", "movie.mkv"}).error,
            "--ca-bundle requires a non-empty path");
}

TEST(ArgumentsTest, ParsesEvidencePath) {
  const auto result =
      ParseArguments({"--evidence", "out.jsonl", "--headless", "movie.mkv"});
  ASSERT_TRUE(result.error.empty());
  ASSERT_TRUE(result.options.evidence_path.has_value());
  EXPECT_EQ(*result.options.evidence_path, "out.jsonl");
  EXPECT_FALSE(ParseArguments({"movie.mkv"}).options.evidence_path.has_value());
  EXPECT_EQ(ParseArguments({"--evidence"}).error,
            "--evidence requires a value");
  EXPECT_EQ(ParseArguments({"--evidence", "", "movie.mkv"}).error,
            "--evidence requires a non-empty path");
  EXPECT_NE(HelpText().find("--evidence <path>"), std::string::npos);
}

TEST(ArgumentsTest, RejectsInvalidStartTime) {
  const ParseResult result = ParseArguments({"--start", "-1", "movie.mkv"});
  EXPECT_EQ(result.error, "--start requires a non-negative time in seconds");
}

TEST(ArgumentsTest, ParsesDecimalStartTimesWithPointOnly) {
  const ParseResult result = ParseArguments({"--start", "1.25e1", "movie.mkv"});
  const ParseResult comma = ParseArguments({"--start", "1,25", "movie.mkv"});
  EXPECT_TRUE(result.error.empty());
  ASSERT_TRUE(result.options.start_seconds.has_value());
  EXPECT_DOUBLE_EQ(*result.options.start_seconds, 12.5);
  EXPECT_FALSE(comma.error.empty());
}

TEST(ArgumentsTest, RejectsInvalidFloatingPointStartTimes) {
  for (const std::string value :
       {"", "+1", " 1", "1 ", "1x", "nan", "inf", "1e9999", "1e-9999"}) {
    EXPECT_FALSE(ParseArguments({"--start", value, "movie.mkv"}).error.empty())
        << value;
  }
}

TEST(ArgumentsTest, AcceptsRepresentableSubnormalStartTime) {
  const auto result = ParseArguments({"--start", "5e-324", "movie.mkv"});
  ASSERT_TRUE(result.error.empty());
  ASSERT_TRUE(result.options.start_seconds.has_value());
  EXPECT_GT(*result.options.start_seconds, 0.0);
}

TEST(SettingsTest, ListsGeneratedSettingsAndDefaults) {
  const std::string settings = ListSettings();
  EXPECT_NE(settings.find("network.http.read_timeout_ms=20000"),
            std::string::npos);
  EXPECT_NE(settings.find("abr.enabled=true"), std::string::npos);
}

TEST(SettingsTest, RejectsWrongTypeWithKeyValueAndExpectedType) {
  Options options;
  options.assignments.emplace_back("network.http.read_timeout_ms=abc");
  EXPECT_EQ(ValidateAssignments(options),
            "network.http.read_timeout_ms=abc expects a duration in integer "
            "milliseconds");
}

TEST(SettingsTest, RejectsUnknownKey) {
  Options options;
  options.assignments.emplace_back("unknown.key=1");
  EXPECT_EQ(ValidateAssignments(options), "unknown setting: unknown.key");
}

TEST(SettingsTest, ParsesAssignmentsIntoTypedValues) {
  Options options;
  options.assignments = {"abr.enabled=false", "buffer.start_threshold_ms=250",
                         "observability.trace.categories=player,buffer"};
  const AssignmentParseResult result = ParseAssignments(options);
  ASSERT_TRUE(result.error.empty());
  ASSERT_EQ(result.assignments.size(), 3U);
  EXPECT_EQ(std::get<bool>(result.assignments[0].value), false);
  EXPECT_EQ(std::get<std::int64_t>(result.assignments[1].value), 250);
  EXPECT_EQ(std::get<std::vector<std::string>>(result.assignments[2].value),
            (std::vector<std::string>{"player", "buffer"}));
}

TEST(SettingsTest, ParsesFiniteFloatingPointAssignments) {
  Options options;
  options.assignments = {"playback.rate.min=.5", "playback.rate.max=2e0"};
  const AssignmentParseResult result = ParseAssignments(options);
  ASSERT_TRUE(result.error.empty());
  ASSERT_EQ(result.assignments.size(), 2U);
  EXPECT_DOUBLE_EQ(std::get<double>(result.assignments[0].value), 0.5);
  EXPECT_DOUBLE_EQ(std::get<double>(result.assignments[1].value), 2.0);
  for (const std::string value : {"+1", "1 ", "nan", "1e9999", "1e-9999"}) {
    options.assignments = {"playback.rate.min=" + value};
    EXPECT_FALSE(ParseAssignments(options).error.empty()) << value;
  }
}

TEST(ArgumentsTest, ParsesTheScenarioPath) {
  const ParseResult result =
      ParseArguments({"--headless", "--scenario", "seek.json", "movie.mp4"});
  ASSERT_TRUE(result.error.empty());
  ASSERT_TRUE(result.options.scenario_path.has_value());
  EXPECT_EQ(*result.options.scenario_path, "seek.json");
  EXPECT_FALSE(ParseArguments({"movie.mp4"}).options.scenario_path.has_value());
  EXPECT_EQ(ParseArguments({"--scenario"}).error,
            "--scenario requires a value");
  EXPECT_EQ(ParseArguments({"--scenario", "", "movie.mp4"}).error,
            "--scenario requires a non-empty path");
  EXPECT_EQ(ParseArguments({"--scenario", "--headless", "movie.mp4"}).error,
            "--scenario requires a value");
}

TEST(ArgumentsTest, RefusesAStartPositionWithAScenario) {
  EXPECT_EQ(
      ParseArguments({"--start", "1", "--scenario", "a.json", "m.mp4"}).error,
      "--start cannot be combined with --scenario");
  EXPECT_EQ(
      ParseArguments({"--scenario", "a.json", "--start", "1", "m.mp4"}).error,
      "--start cannot be combined with --scenario");
}

TEST(ArgumentsTest, HelpListsTheScenarioOption) {
  EXPECT_NE(HelpText().find("--scenario <path>"), std::string::npos);
}

}
}
