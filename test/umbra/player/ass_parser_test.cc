#include "umbra/player/ass_parser.h"

#include <gtest/gtest.h>

#include <string>
#include <string_view>

#include "umbra/player/text_track.h"

namespace umbra::player {
namespace {

constexpr std::string_view kScript =
    "[Script Info]\n"
    "PlayResX: 1280\n"
    "PlayResY: 720\n"
    "[V4+ Styles]\n"
    "Format: Name, Fontname, Fontsize, PrimaryColour, Bold, Italic, Underline, "
    "Alignment\n"
    "Style: Main,Arial,40,&H0000FF00,1,0,0,2\n"
    "[Events]\n"
    "Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, "
    "Effect, Text\n"
    "Dialogue: "
    "0,0:00:01.00,0:00:04.00,Main,,0,0,0,,{\\pos(640,600)}Hello\\Nworld\n";

TEST(AssParserTest, ParsesStylePositionColourAndLineBreaks) {
  const AssResult result = AssParser::Parse(kScript);

  ASSERT_EQ(result.cues.size(), 1U)
      << (result.warnings.empty() ? "no warning"
                                  : result.warnings.front().reason);
  const TextCue& cue = result.cues.front();
  ASSERT_EQ(cue.runs.size(), 1U);
  EXPECT_EQ(cue.runs.front().text, "Hello\nworld");
  EXPECT_EQ(cue.runs.front().font_family, "Arial");
  EXPECT_DOUBLE_EQ(cue.runs.front().font_size, 40.0);
  EXPECT_TRUE(cue.runs.front().bold);
  EXPECT_TRUE(cue.runs.front().has_foreground_color);
  EXPECT_EQ(cue.runs.front().foreground_argb, 0xFF00FF00U);
  EXPECT_DOUBLE_EQ(cue.position, 50.0);
  EXPECT_DOUBLE_EQ(cue.line, 600.0 * 100.0 / 720.0);
  EXPECT_EQ(cue.ass_placement, AssCuePlacement::kPositioned);
  EXPECT_EQ(result.play_res_x, 1280);
}

TEST(AssParserTest, ParsesFadeAndDegradesUnsupportedTags) {
  constexpr std::string_view script =
      "[Events]\n"
      "Format: Start,End,Style,Text\n"
      "Dialogue: "
      "0:00:00.00,0:00:02.00,Default,{\\fad(250,500)\\t(0,500,\\fs48)}Text\n";
  const AssResult result = AssParser::Parse(script);

  ASSERT_EQ(result.cues.size(), 1U);
  EXPECT_DOUBLE_EQ(result.cues.front().fade_in_seconds, 0.25);
  EXPECT_DOUBLE_EQ(result.cues.front().fade_out_seconds, 0.5);
  ASSERT_EQ(result.cues.front().runs.size(), 1U);
  EXPECT_EQ(result.cues.front().runs.front().text, "Text");
  ASSERT_FALSE(result.warnings.empty());
}

TEST(AssParserTest, SixDigitColourOverrideIsOpaque) {
  constexpr std::string_view script =
      "[Events]\n"
      "Format: Start,End,Text\n"
      "Dialogue: 0:00:00.00,0:00:02.00,{\\1c&H50FF70&}Opaque"
      "{\\c&H8050FF70&}Translucent\n";
  const AssResult result = AssParser::Parse(script);

  ASSERT_TRUE(result.warnings.empty());
  ASSERT_EQ(result.cues.size(), 1U);
  const auto& runs = result.cues.front().runs;
  ASSERT_EQ(runs.size(), 2U);
  EXPECT_TRUE(runs[0].has_foreground_color);
  EXPECT_EQ(runs[0].foreground_argb, 0xFF70FF50U);
  EXPECT_TRUE(runs[1].has_foreground_color);
  EXPECT_EQ(runs[1].foreground_argb, 0x7F70FF50U);
}

TEST(AssParserTest, AlignmentDoesNotReplaceExplicitPosition) {
  const AssResult result = AssParser::Parse(
      "[Script Info]\nPlayResX: 400\nPlayResY: 200\n"
      "[Events]\nFormat: Start,End,Text\n"
      "Dialogue: 0:00:00.00,0:00:02.00,{\\pos(100,80)\\an9}Text\n"
      "Dialogue: 0:00:00.00,0:00:02.00,{\\an7}Text\n"
      "Dialogue: 0:00:00.00,0:00:02.00,{\\pos(bad,80)}Text\n");
  ASSERT_EQ(result.cues.size(), 3U);
  EXPECT_DOUBLE_EQ(result.cues[0].position, 25.0);
  EXPECT_DOUBLE_EQ(result.cues[0].line, 40.0);
  EXPECT_EQ(result.cues[0].position_alignment, "line-right");
  EXPECT_EQ(result.cues[0].line_alignment, "start");
  EXPECT_EQ(result.cues[0].ass_placement, AssCuePlacement::kPositioned);
  EXPECT_DOUBLE_EQ(result.cues[1].position, 0.0);
  EXPECT_DOUBLE_EQ(result.cues[1].line, 0.0);
  EXPECT_EQ(result.cues[1].ass_placement, AssCuePlacement::kAligned);
  EXPECT_EQ(result.cues[2].ass_placement, AssCuePlacement::kAligned);
  ASSERT_EQ(result.warnings.size(), 1U);
  EXPECT_EQ(result.warnings[0].line, 8U);
}

TEST(AssParserTest, ParsesMatroskaEventUsingCodecPrivateHeader) {
  constexpr std::string_view header =
      "[Script Info]\nPlayResX: 640\nPlayResY: 360\n"
      "[V4+ Styles]\nFormat: Name, Fontname, Fontsize, PrimaryColour, Bold, "
      "Italic, Underline, Alignment\n"
      "Style: Default,Arial,32,&H00FFFFFF,0,0,0,2\n"
      "[Events]\nFormat: Layer, Style, Name, MarginL, MarginR, MarginV, "
      "Effect, Text\n";
  const AssResult result = AssParser::ParseMatroskaEvent(
      header, "0,Default,,0,0,0,,Attached font line", 3.0, 5.0);

  ASSERT_EQ(result.cues.size(), 1U)
      << (result.warnings.empty() ? "no warning"
                                  : result.warnings.front().reason);
  EXPECT_DOUBLE_EQ(result.cues.front().start_time, 3.0);
  EXPECT_DOUBLE_EQ(result.cues.front().end_time, 5.0);
  ASSERT_EQ(result.cues.front().runs.size(), 1U);
  EXPECT_EQ(result.cues.front().runs.front().text, "Attached font line");
  EXPECT_DOUBLE_EQ(result.cues.front().ass_script_height, 360.0);
}

TEST(AssParserTest, MatroskaHeaderWithoutTimesPreservesNumericStyleAndCommas) {
  constexpr std::string_view header =
      "[V4+ Styles]\nFormat: Name, Fontname\n"
      "Style: Default,Fallback\nStyle: 2,Attached Family\n"
      "[Events]\nFormat: Layer, Style, Name, MarginL, MarginR, MarginV, "
      "Effect, Text\n";
  const AssResult result =
      AssParser::ParseMatroskaEvent(header, "0,2,,0,0,0,,one, two", 1.0, 2.0);
  ASSERT_EQ(result.cues.size(), 1U);
  ASSERT_EQ(result.cues.front().runs.size(), 1U);
  EXPECT_EQ(result.cues.front().runs.front().font_family, "Attached Family");
  EXPECT_EQ(result.cues.front().runs.front().text, "one, two");
}

TEST(AssParserTest, MatroskaReadOrderPrecedesLayerAndNamedStyle) {
  constexpr std::string_view header =
      "[Script Info]\nPlayResX: 480\nPlayResY: 300\n"
      "[V4+ Styles]\nFormat: Name, Fontname\n"
      "Style: Default,Fallback\nStyle: Caption,Attached Family\n"
      "[Events]\nFormat: Layer, Start, End, Style, Name, MarginL, MarginR, "
      "MarginV, Effect, Text\n";
  const AssResult result = AssParser::ParseMatroskaEvent(
      header, "42,2,Caption,,0,0,0,,one, two", 1.0, 2.0);
  EXPECT_TRUE(result.warnings.empty());
  ASSERT_EQ(result.cues.size(), 1U);
  ASSERT_EQ(result.cues.front().runs.size(), 1U);
  EXPECT_EQ(result.cues.front().id, 43U);
  EXPECT_EQ(result.cues.front().runs.front().font_family, "Attached Family");
  EXPECT_EQ(result.cues.front().runs.front().text, "one, two");
}

TEST(AssParserTest, RecordsTheScriptHeightOnEveryCue) {
  const AssResult result = AssParser::Parse(
      "[Script Info]\nPlayResX: 640\nPlayResY: 360\n"
      "[Events]\nFormat: Start,End,Text\n"
      "Dialogue: 0:00:00.00,0:00:02.00,A\n"
      "Dialogue: 0:00:00.00,0:00:02.00,{\\pos(10,10)}B\n");
  ASSERT_EQ(result.cues.size(), 2U);
  EXPECT_DOUBLE_EQ(result.cues[0].ass_script_height, 360.0);
  EXPECT_DOUBLE_EQ(result.cues[1].ass_script_height, 360.0);
}

TEST(AssParserTest, UsesTheDefaultScriptHeightWhenPlayResIsMissingOrInvalid) {
  const AssResult missing = AssParser::Parse(
      "[Events]\nFormat: Start,End,Text\n"
      "Dialogue: 0:00:00.00,0:00:02.00,A\n");
  ASSERT_EQ(missing.cues.size(), 1U);
  EXPECT_DOUBLE_EQ(missing.cues[0].ass_script_height, 288.0);
  const AssResult invalid = AssParser::Parse(
      "[Script Info]\nPlayResX: 0\nPlayResY: 0\n"
      "[Events]\nFormat: Start,End,Text\n"
      "Dialogue: 0:00:00.00,0:00:02.00,A\n");
  ASSERT_EQ(invalid.cues.size(), 1U);
  EXPECT_DOUBLE_EQ(invalid.cues[0].ass_script_height, 288.0);
}

constexpr std::string_view kMarginScript =
    "[Script Info]\nPlayResX: 400\nPlayResY: 200\n"
    "[V4+ Styles]\n"
    "Format: Name, Fontname, Fontsize, PrimaryColour, Bold, Italic, Underline, "
    "Alignment, MarginL, MarginR, MarginV\n"
    "Style: Default,Arial,20,&H00FFFFFF,0,0,0,2,40,20,10\n"
    "Style: Top,Arial,20,&H00FFFFFF,0,0,0,8,0,0,30\n"
    "[Events]\n"
    "Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, "
    "Effect, Text\n";

TEST(AssParserTest, StyleMarginsInsetBottomCentredCues) {
  const AssResult result = AssParser::Parse(
      std::string(kMarginScript) +
      "Dialogue: 0,0:00:00.00,0:00:02.00,Default,,0,0,0,,Text\n");
  ASSERT_EQ(result.cues.size(), 1U);
  const TextCue& cue = result.cues.front();
  EXPECT_DOUBLE_EQ(cue.size, 85.0);
  EXPECT_DOUBLE_EQ(cue.position, 52.5);
  EXPECT_DOUBLE_EQ(cue.line, 95.0);
  EXPECT_EQ(cue.line_alignment, "end");
  EXPECT_EQ(cue.ass_placement, AssCuePlacement::kAligned);
}

TEST(AssParserTest, MarginsFollowTheHorizontalAndVerticalAlignment) {
  const AssResult result = AssParser::Parse(
      std::string(kMarginScript) +
      "Dialogue: 0,0:00:00.00,0:00:02.00,Default,,0,0,0,,{\\an1}Left\n"
      "Dialogue: 0,0:00:00.00,0:00:02.00,Default,,0,0,0,,{\\an3}Right\n"
      "Dialogue: 0,0:00:00.00,0:00:02.00,Top,,0,0,0,,Top\n"
      "Dialogue: 0,0:00:00.00,0:00:02.00,Default,,0,0,0,,{\\an5}Middle\n");
  ASSERT_EQ(result.cues.size(), 4U);
  EXPECT_DOUBLE_EQ(result.cues[0].position, 10.0);
  EXPECT_DOUBLE_EQ(result.cues[0].size, 85.0);
  EXPECT_DOUBLE_EQ(result.cues[1].position, 95.0);
  EXPECT_DOUBLE_EQ(result.cues[2].position, 50.0);
  EXPECT_DOUBLE_EQ(result.cues[2].size, 100.0);
  EXPECT_DOUBLE_EQ(result.cues[2].line, 15.0);
  EXPECT_DOUBLE_EQ(result.cues[3].line, 50.0);
}

TEST(AssParserTest, NonZeroEventMarginsOverrideTheStyle) {
  const AssResult result = AssParser::Parse(
      std::string(kMarginScript) +
      "Dialogue: 0,0:00:00.00,0:00:02.00,Default,,100,0,40,,Text\n");
  ASSERT_EQ(result.cues.size(), 1U);
  EXPECT_DOUBLE_EQ(result.cues[0].size, 70.0);
  EXPECT_DOUBLE_EQ(result.cues[0].position, 60.0);
  EXPECT_DOUBLE_EQ(result.cues[0].line, 80.0);
}

TEST(AssParserTest, MarginsDoNotMoveExplicitlyPositionedCues) {
  const AssResult result = AssParser::Parse(
      std::string(kMarginScript) +
      "Dialogue: "
      "0,0:00:00.00,0:00:02.00,Default,,0,0,0,,{\\pos(100,80)}Text\n");
  ASSERT_EQ(result.cues.size(), 1U);
  EXPECT_DOUBLE_EQ(result.cues[0].size, 100.0);
  EXPECT_DOUBLE_EQ(result.cues[0].position, 25.0);
  EXPECT_DOUBLE_EQ(result.cues[0].line, 40.0);
}

TEST(AssParserTest, MarginsThatLeaveNoWidthKeepTheFullWidth) {
  const AssResult result = AssParser::Parse(
      std::string(kMarginScript) +
      "Dialogue: 0,0:00:00.00,0:00:02.00,Default,,300,100,0,,Text\n");
  ASSERT_EQ(result.cues.size(), 1U);
  EXPECT_DOUBLE_EQ(result.cues[0].size, 100.0);
  EXPECT_DOUBLE_EQ(result.cues[0].position, 50.0);
}

TEST(AssParserTest, UnknownAndMissingStylesFallBackToTheDefaultStyle) {
  const AssResult result = AssParser::Parse(
      "[V4+ Styles]\nFormat: Name, Fontname, Fontsize, Alignment\n"
      "Style: Other,Serif,12,8\n"
      "Style: DEFAULT,Arial,30,3\n"
      "[Events]\nFormat: Start,End,Style,Text\n"
      "Dialogue: 0:00:00.00,0:00:02.00,Missing,A\n"
      "Dialogue: 0:00:00.00,0:00:02.00,*Default,B\n"
      "Dialogue: 0:00:00.00,0:00:02.00,other,C\n");
  ASSERT_EQ(result.cues.size(), 3U);
  EXPECT_EQ(result.cues[0].runs.front().font_family, "Arial");
  EXPECT_DOUBLE_EQ(result.cues[0].runs.front().font_size, 30.0);
  EXPECT_EQ(result.cues[0].alignment, "right");
  EXPECT_EQ(result.cues[1].runs.front().font_family, "Arial");
  EXPECT_EQ(result.cues[2].runs.front().font_family, "Serif");
  EXPECT_EQ(result.cues[2].line_alignment, "start");
  ASSERT_EQ(result.warnings.size(), 1U);
  EXPECT_EQ(result.warnings.front().reason,
            "unknown ASS style; using the default style");
}

TEST(AssParserTest, EventsWithoutAStyleFieldUseTheDefaultStyle) {
  const AssResult result = AssParser::Parse(
      "[V4+ Styles]\nFormat: Name, Fontname, Fontsize\n"
      "Style: Lead,Serif,24\nStyle: Default,Arial,30\n"
      "[Events]\nFormat: Start,End,Text\n"
      "Dialogue: 0:00:00.00,0:00:02.00,A\n");
  ASSERT_EQ(result.cues.size(), 1U);
  EXPECT_EQ(result.cues[0].runs.front().font_family, "Arial");
  const AssResult first = AssParser::Parse(
      "[V4+ Styles]\nFormat: Name, Fontname, Fontsize\n"
      "Style: Lead,Serif,24\nStyle: Second,Arial,30\n"
      "[Events]\nFormat: Start,End,Text\n"
      "Dialogue: 0:00:00.00,0:00:02.00,A\n");
  ASSERT_EQ(first.cues.size(), 1U);
  EXPECT_EQ(first.cues[0].runs.front().font_family, "Serif");
}

TEST(AssParserTest, SsaStylesUseTheLegacyAlignmentNumbers) {
  const AssResult result = AssParser::Parse(
      "[V4 Styles]\nFormat: Name, Fontname, Fontsize, Alignment\n"
      "Style: Sub,Arial,20,2\nStyle: Top,Arial,20,6\n"
      "Style: Mid,Arial,20,11\nStyle: Bad,Arial,20,4\n"
      "[Events]\nFormat: Start,End,Style,Text\n"
      "Dialogue: 0:00:00.00,0:00:02.00,Sub,A\n"
      "Dialogue: 0:00:00.00,0:00:02.00,Top,B\n"
      "Dialogue: 0:00:00.00,0:00:02.00,Mid,C\n"
      "Dialogue: 0:00:00.00,0:00:02.00,Bad,D\n");
  ASSERT_EQ(result.cues.size(), 4U);
  EXPECT_EQ(result.cues[0].line_alignment, "end");
  EXPECT_EQ(result.cues[0].alignment, "center");
  EXPECT_EQ(result.cues[1].line_alignment, "start");
  EXPECT_EQ(result.cues[1].alignment, "center");
  EXPECT_EQ(result.cues[2].line_alignment, "center");
  EXPECT_EQ(result.cues[2].alignment, "right");
  EXPECT_EQ(result.cues[3].line_alignment, "end");
  EXPECT_EQ(result.cues[3].alignment, "center");
}

TEST(AssParserTest, LegacyAlignmentOverrideTagMapsToTheNumpadLayout) {
  const AssResult result = AssParser::Parse(
      "[Events]\nFormat: Start,End,Text\n"
      "Dialogue: 0:00:00.00,0:00:02.00,{\\a5}A\n"
      "Dialogue: 0:00:00.00,0:00:02.00,{\\a9}B\n"
      "Dialogue: 0:00:00.00,0:00:02.00,{\\a3}C\n");
  ASSERT_EQ(result.cues.size(), 3U);
  EXPECT_EQ(result.cues[0].line_alignment, "start");
  EXPECT_EQ(result.cues[0].alignment, "left");
  EXPECT_EQ(result.cues[1].line_alignment, "center");
  EXPECT_EQ(result.cues[1].alignment, "left");
  EXPECT_EQ(result.cues[2].line_alignment, "end");
  EXPECT_EQ(result.cues[2].alignment, "right");
  EXPECT_TRUE(result.warnings.empty());
}

TEST(AssParserTest, FontNameAndSizeOverridesApplyUntilReset) {
  const AssResult result = AssParser::Parse(
      "[V4+ Styles]\nFormat: Name, Fontname, Fontsize\n"
      "Style: Default,Arial,30\n"
      "[Events]\nFormat: Start,End,Text\n"
      "Dialogue: 0:00:00.00,0:00:02.00,"
      "A{\\fnSerif\\fs48}B{\\fn\\fs}C{\\fs20.5}D\n");
  ASSERT_EQ(result.cues.size(), 1U);
  const auto& runs = result.cues[0].runs;
  ASSERT_EQ(runs.size(), 4U);
  EXPECT_EQ(runs[0].font_family, "Arial");
  EXPECT_DOUBLE_EQ(runs[0].font_size, 30.0);
  EXPECT_EQ(runs[1].font_family, "Serif");
  EXPECT_DOUBLE_EQ(runs[1].font_size, 48.0);
  EXPECT_EQ(runs[2].font_family, "Arial");
  EXPECT_DOUBLE_EQ(runs[2].font_size, 30.0);
  EXPECT_DOUBLE_EQ(runs[3].font_size, 20.5);
  EXPECT_TRUE(result.warnings.empty());
}

TEST(AssParserTest, BoldWeightsFromSixHundredAreBold) {
  const AssResult result = AssParser::Parse(
      "[Events]\nFormat: Start,End,Text\n"
      "Dialogue: 0:00:00.00,0:00:02.00,"
      "{\\b700}A{\\b400}B{\\b1}C{\\b0}D\n");
  ASSERT_EQ(result.cues.size(), 1U);
  const auto& runs = result.cues[0].runs;
  ASSERT_EQ(runs.size(), 4U);
  EXPECT_TRUE(runs[0].bold);
  EXPECT_FALSE(runs[1].bold);
  EXPECT_TRUE(runs[2].bold);
  EXPECT_FALSE(runs[3].bold);
}

TEST(AssParserTest, TagsInsideATransformDoNotChangeTheStyle) {
  const AssResult result = AssParser::Parse(
      "[V4+ Styles]\nFormat: Name, Fontname, Fontsize\n"
      "Style: Default,Arial,30\n"
      "[Events]\nFormat: Start,End,Text\n"
      "Dialogue: 0:00:00.00,0:00:02.00,"
      "{\\t(0,500,\\fs60\\i1)\\fs40}A\n");
  ASSERT_EQ(result.cues.size(), 1U);
  ASSERT_EQ(result.cues[0].runs.size(), 1U);
  EXPECT_DOUBLE_EQ(result.cues[0].runs[0].font_size, 40.0);
  EXPECT_FALSE(result.cues[0].runs[0].italic);
  EXPECT_FALSE(result.warnings.empty());
}

TEST(AssParserTest, MatroskaEventsApplyMarginsFromTheirFields) {
  constexpr std::string_view header =
      "[Script Info]\nPlayResX: 400\nPlayResY: 200\n"
      "[V4+ Styles]\nFormat: Name, Fontname, Fontsize, Alignment, MarginL, "
      "MarginR, MarginV\n"
      "Style: Default,Arial,20,2,10,10,10\n"
      "[Events]\nFormat: Layer, Style, Name, MarginL, MarginR, MarginV, "
      "Effect, Text\n";
  const AssResult result = AssParser::ParseMatroskaEvent(
      header, "0,Default,,0,0,50,,Text", 1.0, 2.0);
  ASSERT_EQ(result.cues.size(), 1U);
  EXPECT_DOUBLE_EQ(result.cues[0].size, 95.0);
  EXPECT_DOUBLE_EQ(result.cues[0].position, 50.0);
  EXPECT_DOUBLE_EQ(result.cues[0].line, 75.0);
}

TEST(AssParserTest, BoundsScriptAndEventInput) {
  AssOptions options;
  options.max_script_bytes = 4;
  EXPECT_TRUE(AssParser::Parse("[Events]", options).cues.empty());
}

}
}
