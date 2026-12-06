#include "umbra/text/ttml_parser.h"

#include <string>
#include <string_view>

#include "absl/status/status.h"
#include "gtest/gtest.h"
#include "umbra/player/text_track.h"

namespace umbra::text {
namespace {

TEST(TtmlParserTest, ParsesOffsetTimesAndStyledText) {
  constexpr std::string_view input =
      "<tt xmlns='http://www.w3.org/ns/ttml' "
      "xmlns:tts='http://www.w3.org/ns/ttml#styling'>"
      "<body begin='1s'><div><p begin='500ms' dur='2s'>"
      "Hello <span tts:fontStyle='italic'>world</span>"
      "</p></div></body></tt>";
  const auto parsed = ParseTtml(input);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->text_cues.size(), 1U);
  const player::TextCue& cue = parsed->text_cues.front();
  EXPECT_DOUBLE_EQ(cue.start_time, 1.5);
  EXPECT_DOUBLE_EQ(cue.end_time, 3.5);
  ASSERT_EQ(cue.runs.size(), 2U);
  EXPECT_EQ(cue.runs[0].text, "Hello ");
  EXPECT_EQ(cue.runs[1].text, "world");
  EXPECT_TRUE(cue.runs[1].italic);
}

TEST(TtmlParserTest, ResolvesEndAndDurationAgainstParentTiming) {
  constexpr std::string_view input =
      "<tt><body begin='2s'><div begin='1s' end='8s' dur='6s'>"
      "<p begin='1s' end='5s' dur='2s'>duration</p>"
      "<p begin='1s' end='3s' dur='4s'>end</p>"
      "<p begin='1s' end='9s' dur='8s'>parent</p>"
      "</div></body></tt>";
  const auto parsed = ParseTtml(input);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->text_cues.size(), 3U);
  EXPECT_DOUBLE_EQ(parsed->text_cues[0].start_time, 4.0);
  EXPECT_DOUBLE_EQ(parsed->text_cues[0].end_time, 6.0);
  EXPECT_DOUBLE_EQ(parsed->text_cues[1].start_time, 4.0);
  EXPECT_DOUBLE_EQ(parsed->text_cues[1].end_time, 6.0);
  EXPECT_DOUBLE_EQ(parsed->text_cues[2].start_time, 4.0);
  EXPECT_DOUBLE_EQ(parsed->text_cues[2].end_time, 9.0);
}

TEST(TtmlParserTest, RejectsInvalidEndOrDurationWhenBothSpecified) {
  EXPECT_FALSE(ParseTtml("<tt><body><p end='2s' dur='invalid'>x</p>"
                         "</body></tt>")
                   .ok());
  EXPECT_FALSE(ParseTtml("<tt><body><p end='invalid' dur='2s'>x</p>"
                         "</body></tt>")
                   .ok());
}

TEST(TtmlParserTest, AppliesFrameAndTickRates) {
  constexpr std::string_view input =
      "<tt ttp:frameRate='25' ttp:tickRate='100'>"
      "<body><div><p begin='50t' dur='25f'>x</p></div></body></tt>";
  const auto parsed = ParseTtml(input);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->text_cues.size(), 1U);
  EXPECT_DOUBLE_EQ(parsed->text_cues[0].start_time, 0.5);
  EXPECT_DOUBLE_EQ(parsed->text_cues[0].end_time, 1.5);
}

TEST(TtmlParserTest, DefaultsTickRateAccordingToExplicitFrameRate) {
  const auto default_rate =
      ParseTtml("<tt><body><p begin='100t' dur='1t'>x</p></body></tt>");
  ASSERT_TRUE(default_rate.ok()) << default_rate.status();
  ASSERT_EQ(default_rate->text_cues.size(), 1U);
  EXPECT_DOUBLE_EQ(default_rate->text_cues[0].start_time, 100.0);
  EXPECT_DOUBLE_EQ(default_rate->text_cues[0].end_time, 101.0);
  const auto frame_rate = ParseTtml(
      "<tt frameRate='25' frameRateMultiplier='2 1'>"
      "<body><p begin='100t' dur='50t'>x</p></body></tt>");
  ASSERT_TRUE(frame_rate.ok()) << frame_rate.status();
  ASSERT_EQ(frame_rate->text_cues.size(), 1U);
  EXPECT_DOUBLE_EQ(frame_rate->text_cues[0].start_time, 2.0);
  EXPECT_DOUBLE_EQ(frame_rate->text_cues[0].end_time, 3.0);
  const auto sub_frames = ParseTtml(
      "<tt frameRate='25' subFrameRate='2'><body>"
      "<p begin='100t' dur='50t'>x</p></body></tt>");
  ASSERT_TRUE(sub_frames.ok()) << sub_frames.status();
  ASSERT_EQ(sub_frames->text_cues.size(), 1U);
  EXPECT_DOUBLE_EQ(sub_frames->text_cues[0].start_time, 2.0);
  EXPECT_DOUBLE_EQ(sub_frames->text_cues[0].end_time, 3.0);
  EXPECT_FALSE(ParseTtml("<tt frameRate='25' subFrameRate='0'/>").ok());
}

TEST(TtmlParserTest, RejectsNonFiniteComputedTimes) {
  EXPECT_FALSE(ParseTtml("<tt><body><p begin='1e308h' dur='1s'>x</p>"
                         "</body></tt>")
                   .ok());
  EXPECT_FALSE(ParseTtml("<tt tickRate='1e-308'><body>"
                         "<p begin='2t' dur='1s'>x</p></body></tt>")
                   .ok());
  EXPECT_FALSE(ParseTtml("<tt><body><p begin='1e308s' dur='1e308s'>x</p>"
                         "</body></tt>")
                   .ok());
  EXPECT_FALSE(ParseTtml("<tt><body end='2s'><p end='1e308h'>x</p>"
                         "</body></tt>")
                   .ok());
  TtmlParserOptions options;
  options.sample_time_offset = 1e308;
  EXPECT_FALSE(ParseTtml("<tt><body><p begin='1e308s' dur='1s'>x</p>"
                         "</body></tt>",
                         options)
                   .ok());
}

TEST(TtmlParserTest, AcceptsCommentsAndLeadingPredefinedEntities) {
  const auto parsed = ParseTtml(
      "<!-- <!DOCTYPE tt> --><tt><body><p dur='1s'>&quot;Hi&quot;"
      "<!-- note --></p></body></tt>");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->text_cues.size(), 1U);
  ASSERT_EQ(parsed->text_cues[0].runs.size(), 1U);
  EXPECT_EQ(parsed->text_cues[0].runs[0].text, "\"Hi\"");
  EXPECT_FALSE(
      ParseTtml("<tt><body><p dur='1s'>&unknown;</p></body></tt>").ok());
  EXPECT_FALSE(ParseTtml("<tt><!ENTITY x 'x'></tt>").ok());
}

TEST(TtmlParserTest, InheritsLanguageAndRegionFromAncestors) {
  const auto parsed = ParseTtml(
      "<tt xml:lang='en'><body region='body'><div region='div'>"
      "<p dur='1s'>A<span>B</span><span xml:lang='fr'>C</span>"
      "<span xml:lang=''>D</span></p>"
      "<p dur='1s' region='local' xml:lang='de'>E</p>"
      "</div><p dur='1s'>F</p></body></tt>");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->text_cues.size(), 3U);
  EXPECT_EQ(parsed->text_cues[0].region, "div");
  ASSERT_EQ(parsed->text_cues[0].runs.size(), 4U);
  EXPECT_EQ(parsed->text_cues[0].runs[0].language, "en");
  EXPECT_EQ(parsed->text_cues[0].runs[1].language, "en");
  EXPECT_EQ(parsed->text_cues[0].runs[2].language, "fr");
  EXPECT_EQ(parsed->text_cues[0].runs[3].language, "");
  EXPECT_EQ(parsed->text_cues[1].region, "local");
  EXPECT_EQ(parsed->text_cues[1].runs[0].language, "de");
  EXPECT_EQ(parsed->text_cues[2].region, "body");
}

TEST(TtmlParserTest, AppliesFrameRateMultiplierToClockTime) {
  constexpr std::string_view input =
      "<tt ttp:frameRate='30' ttp:frameRateMultiplier=' \t1000 \r\n1001\t '>"
      "<body><div><p begin='00:00:01:15' dur='30f'>x</p></div></body></tt>";
  const auto parsed = ParseTtml(input);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->text_cues.size(), 1U);
  EXPECT_NEAR(parsed->text_cues[0].start_time, 1.5005, 0.000001);
  EXPECT_NEAR(parsed->text_cues[0].end_time, 2.5015, 0.000001);
}

TEST(TtmlParserTest, RejectsInvalidFrameRateMultipliers) {
  constexpr std::string_view prefix = "<tt ttp:frameRateMultiplier='";
  constexpr std::string_view suffix =
      "'><body><div><p begin='0s' dur='1s'>x</p></div></body></tt>";
  EXPECT_FALSE(
      ParseTtml(std::string(prefix) + "0 1001" + std::string(suffix)).ok());
  EXPECT_FALSE(
      ParseTtml(std::string(prefix) + "1000 2.5" + std::string(suffix)).ok());
  EXPECT_FALSE(
      ParseTtml(std::string(prefix) + "1000.0 1001" + std::string(suffix))
          .ok());
  EXPECT_FALSE(
      ParseTtml(std::string(prefix) + "1000 1001 extra" + std::string(suffix))
          .ok());
}

TEST(TtmlParserTest, RejectsExternalEntityPayloads) {
  constexpr std::string_view input =
      "<!DOCTYPE tt [<!ENTITY x SYSTEM 'file:///etc/passwd'>]>"
      "<tt><body><div><p begin='0s' dur='1s'>&x;</p></div></body></tt>";
  const auto parsed = ParseTtml(input);
  ASSERT_FALSE(parsed.ok());
  EXPECT_EQ(parsed.status().code(), absl::StatusCode::kDataLoss);
}

TEST(TtmlParserTest, RejectsBillionLaughsPayload) {
  constexpr std::string_view input =
      "<!DOCTYPE tt [<!ENTITY a 'ha'><!ENTITY b '&a;&a;&a;&a;'>]>"
      "<tt><body><div><p begin='0s' dur='1s'>&b;</p></div></body></tt>";
  EXPECT_FALSE(ParseTtml(input).ok());
}

TEST(TtmlParserTest, EnforcesDocumentAndDepthLimits) {
  TtmlParserOptions options;
  options.max_document_bytes = 8;
  EXPECT_FALSE(ParseTtml("<tt><body/></tt>", options).ok());
  options.max_document_bytes = 1024;
  options.max_depth = 2;
  EXPECT_FALSE(ParseTtml("<tt><body><div/></body></tt>", options).ok());
  options.max_depth = 64;
  options.max_cues = 1;
  EXPECT_FALSE(ParseTtml("<tt><body><div><p begin='0s' dur='1s'>a</p>"
                         "<p begin='1s' dur='1s'>b</p></div></body></tt>",
                         options)
                   .ok());
}

TEST(TtmlParserTest, AppliesSampleTimeOffset) {
  constexpr std::string_view input =
      "<tt><body><div><p begin='1s' dur='2s'>x</p></div></body></tt>";
  TtmlParserOptions options;
  options.sample_time_offset = 8.0;
  const auto parsed = ParseTtml(input, options);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->text_cues.size(), 1U);
  EXPECT_DOUBLE_EQ(parsed->text_cues[0].start_time, 9.0);
  EXPECT_DOUBLE_EQ(parsed->text_cues[0].end_time, 11.0);
}

}
}
