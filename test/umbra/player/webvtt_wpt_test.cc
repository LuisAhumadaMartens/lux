#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "gtest/gtest.h"
#include "umbra/player/text_track.h"
#include "umbra/player/webvtt_parser.h"
#include "webvtt_wpt_inputs.h"

namespace umbra::player {
namespace {

constexpr std::string_view kReplacement = "\xEF\xBF\xBD";
constexpr std::string_view kByteOrderMark = "\xEF\xBB\xBF";

std::string CueText(const TextCue& cue) {
  std::string text;
  for (const StyledTextRun& run : cue.runs) {
    text += run.text;
  }
  return text;
}

std::string AnonymousDocument(const std::vector<std::string>& texts) {
  std::string document = "WEBVTT\n\n";
  for (const std::string& text : texts) {
    document += "00:00:00.000 --> 00:00:01.000\n" + text + "\n\n";
  }
  return document;
}

void ExpectIdentified(const WebVttResult& result,
                      const std::vector<std::string>& texts) {
  const WebVttResult anonymous = WebVttParser::Parse(AnonymousDocument(texts));
  ASSERT_EQ(result.cues.size(), texts.size());
  ASSERT_EQ(anonymous.cues.size(), texts.size());
  for (size_t index = 0; index < texts.size(); ++index) {
    SCOPED_TRACE(index);
    EXPECT_EQ(CueText(result.cues[index]), texts[index]);
    EXPECT_NE(result.cues[index].id, anonymous.cues[index].id);
  }
  for (size_t first = 0; first < result.cues.size(); ++first) {
    for (size_t second = first + 1; second < result.cues.size(); ++second) {
      EXPECT_NE(result.cues[first].id, result.cues[second].id);
    }
  }
}

void ExpectTimedCues(const WebVttResult& result,
                     const std::vector<std::string>& texts, double start,
                     double end) {
  ASSERT_EQ(result.cues.size(), texts.size());
  for (size_t index = 0; index < texts.size(); ++index) {
    SCOPED_TRACE(index);
    EXPECT_EQ(CueText(result.cues[index]), texts[index]);
    EXPECT_EQ(result.cues[index].start_time, start);
    EXPECT_EQ(result.cues[index].end_time, end);
  }
}

TEST(WebVttWptFileParsingTest, ArrowsRecoverAtTheNextTimingLine) {
  const WebVttResult result = WebVttParser::Parse(wpt::kArrows);
  const std::vector<std::string> texts = {"text0", "text1", "text2",
                                          "text3", "text4", "text5"};
  ExpectTimedCues(result, texts, 0.0, 1.0);
  const WebVttResult anonymous = WebVttParser::Parse(AnonymousDocument(texts));
  ASSERT_EQ(anonymous.cues.size(), texts.size());
  for (size_t index = 0; index < texts.size(); ++index) {
    EXPECT_EQ(result.cues[index].id, anonymous.cues[index].id);
  }
}

TEST(WebVttWptFileParsingTest, CommentsAndCueTextBeginningWithNote) {
  const WebVttResult result = WebVttParser::Parse(wpt::kCommentInCueText);
  ASSERT_EQ(result.cues.size(), 2U);
  EXPECT_EQ(CueText(result.cues[0]), "NOTE text");
  EXPECT_EQ(result.cues[0].start_time, 0.0);
  EXPECT_EQ(result.cues[0].end_time, 1.0);
  EXPECT_EQ(CueText(result.cues[1]), "NOTE text\nNOTE text2");
  EXPECT_EQ(result.cues[1].start_time, 1.0);
  EXPECT_EQ(result.cues[1].end_time, 2.0);
}

TEST(WebVttWptFileParsingTest, HeaderLinesDoNotBecomeCues) {
  const WebVttResult garbage = WebVttParser::Parse(wpt::kHeaderGarbage);
  ExpectTimedCues(garbage, {"text"}, 0.0, 1.0);
  EXPECT_EQ(garbage.header_metadata, (std::vector<std::string>{"foobar"}));

  const WebVttResult space = WebVttParser::Parse(wpt::kHeaderSpace);
  ExpectTimedCues(space, {"text"}, 0.0, 1.0);
  EXPECT_EQ(space.header_metadata, (std::vector<std::string>{" "}));

  const WebVttResult tab = WebVttParser::Parse(wpt::kHeaderTab);
  ExpectTimedCues(tab, {"text"}, 0.0, 1.0);
  EXPECT_EQ(tab.header_metadata, (std::vector<std::string>{"\t"}));

  const WebVttResult timings = WebVttParser::Parse(wpt::kHeaderTimings);
  ExpectTimedCues(timings, {"text"}, 0.0, 1.0);
  EXPECT_TRUE(timings.header_metadata.empty());
  EXPECT_TRUE(timings.warnings.empty());
}

TEST(WebVttWptFileParsingTest, IdentifiersAreRetainedVerbatim) {
  const WebVttResult result = WebVttParser::Parse(wpt::kIds);
  EXPECT_TRUE(result.warnings.empty());
  ExpectIdentified(result, {"text0", "text1", "text2", "text3", "text4"});
}

TEST(WebVttWptFileParsingTest, StrayLinesBeforeBlocksAreNotIdentifiers) {
  const WebVttResult anonymous =
      WebVttParser::Parse(AnonymousDocument({"text"}));
  ASSERT_EQ(anonymous.cues.size(), 1U);

  const WebVttResult region = WebVttParser::Parse(wpt::kIdsAcrossRegionBlock);
  ASSERT_EQ(region.cues.size(), 1U);
  EXPECT_EQ(region.cues[0].id, anonymous.cues[0].id);
  EXPECT_EQ(CueText(region.cues[0]), "text");

  const WebVttResult style = WebVttParser::Parse(wpt::kIdsAcrossStyleBlock);
  ASSERT_EQ(style.cues.size(), 1U);
  EXPECT_EQ(style.cues[0].id, anonymous.cues[0].id);
  EXPECT_EQ(CueText(style.cues[0]), "text");
}

TEST(WebVttWptFileParsingTest, NewlinesAcceptCarriageReturnAndLineFeed) {
  const WebVttResult result = WebVttParser::Parse(wpt::kNewlines);
  EXPECT_TRUE(result.warnings.empty());
  ExpectIdentified(result, {"text0", "text1", "text2", "text3"});
}

TEST(WebVttWptFileParsingTest, NullsBecomeReplacementCharacters) {
  const WebVttResult result = WebVttParser::Parse(wpt::kNulls);
  ASSERT_EQ(result.cues.size(), 7U);
  const std::string replaced =
      std::string(kReplacement) + "text" + std::string(kReplacement) + "2";
  const std::vector<std::string> texts = {"text0", "text1", replaced, "text3",
                                          "text4", "text5", "text6"};
  for (size_t index = 0; index < texts.size(); ++index) {
    SCOPED_TRACE(index);
    EXPECT_EQ(CueText(result.cues[index]), texts[index]);
  }
  EXPECT_EQ(result.header_metadata.size(), 2U);
  EXPECT_EQ(result.header_metadata[0], std::string(kReplacement));
  const WebVttResult anonymous =
      WebVttParser::Parse(AnonymousDocument({"text0", "text1", "text2"}));
  EXPECT_NE(result.cues[1].id, anonymous.cues[1].id);
  EXPECT_NE(result.cues[2].id, anonymous.cues[2].id);
  for (size_t index = 3; index < 6; ++index) {
    EXPECT_EQ(result.cues[index].alignment, "center");
  }
  EXPECT_EQ(result.cues[6].alignment, "end");
}

TEST(WebVttWptFileParsingTest, SignatureWithTrailingWhitespaceIsAccepted) {
  const std::vector<std::string_view> inputs = {wpt::kSignatureBom,
                                                wpt::kSignatureNoNewline,
                                                wpt::kSignatureSpaceNoNewline,
                                                wpt::kSignatureSpace,
                                                wpt::kSignatureTabNoNewline,
                                                wpt::kSignatureTab,
                                                wpt::kSignatureTimings};
  for (const std::string_view input : inputs) {
    SCOPED_TRACE(std::string(input));
    const WebVttResult result = WebVttParser::Parse(input);
    EXPECT_TRUE(result.cues.empty());
    EXPECT_TRUE(result.warnings.empty());
  }
}

TEST(WebVttWptFileParsingTest, TimingsAbove59UseTheHoursField) {
  const WebVttResult result = WebVttParser::Parse(wpt::kTimings60);
  ASSERT_EQ(result.cues.size(), 2U);
  EXPECT_EQ(CueText(result.cues[0]), "text1");
  EXPECT_EQ(result.cues[0].start_time, 0.0);
  EXPECT_EQ(result.cues[0].end_time, 216001.0);
  EXPECT_EQ(CueText(result.cues[1]), "text2");
  EXPECT_EQ(result.cues[1].start_time, 216000.0);
  EXPECT_EQ(result.cues[1].end_time, 216001.0);
}

TEST(WebVttWptFileParsingTest, TruncatedAndGarbledTimingsProduceNoCues) {
  EXPECT_TRUE(WebVttParser::Parse(wpt::kTimingsEof).cues.empty());
  const WebVttResult garbage = WebVttParser::Parse(wpt::kTimingsGarbage);
  EXPECT_TRUE(garbage.cues.empty());
  EXPECT_FALSE(garbage.warnings.empty());
}

TEST(WebVttWptFileParsingTest, EndBeforeStartCuesAreRetained) {
  const WebVttResult result = WebVttParser::Parse(wpt::kTimingsNegative);
  ASSERT_EQ(result.cues.size(), 4U);
  const std::vector<double> starts = {0.0, 1.0, 60.0, 3600.0};
  const std::vector<double> ends = {0.0, 0.999, 59.999, 3599.999};
  for (size_t index = 0; index < starts.size(); ++index) {
    SCOPED_TRACE(index);
    EXPECT_EQ(CueText(result.cues[index]), "text" + std::to_string(index));
    EXPECT_EQ(result.cues[index].start_time, starts[index]);
    EXPECT_EQ(result.cues[index].end_time, ends[index]);
  }
}

TEST(WebVttWptFileParsingTest, OmittedHoursAreAccepted) {
  const WebVttResult result = WebVttParser::Parse(wpt::kTimingsOmittedHours);
  ExpectTimedCues(result, {"text0", "text1", "text2"}, 0.0, 1.0);
  EXPECT_TRUE(result.warnings.empty());
}

TEST(WebVttWptFileParsingTest, OverlongTimestampFieldsAreRejected) {
  const WebVttResult result = WebVttParser::Parse(wpt::kTimingsTooLong);
  ExpectTimedCues(result, {"text0", "text1"}, 0.0, 1.0);
}

TEST(WebVttWptFileParsingTest, UnderlongTimestampFieldsAreRejected) {
  const WebVttResult result = WebVttParser::Parse(wpt::kTimingsTooShort);
  ExpectTimedCues(result, {"text0", "text1"}, 0.0, 1.0);
}

TEST(WebVttWptFileParsingTest, WhitespaceAroundTimingsFollowsTheSpecSet) {
  const WebVttResult result = WebVttParser::Parse(wpt::kWhitespaceChars);
  ASSERT_EQ(result.cues.size(), 3U);
  EXPECT_EQ(CueText(result.cues[0]), "   text0");
  EXPECT_EQ(CueText(result.cues[1]), "text1");
  EXPECT_EQ(CueText(result.cues[2]), "text2");
  for (const TextCue& cue : result.cues) {
    EXPECT_EQ(cue.start_time, 0.0);
    EXPECT_EQ(cue.end_time, 1.0);
  }
  ExpectIdentified(result, {"   text0", "text1", "text2"});
}

TEST(WebVttWptFileParsingTest, AlignSettingsKeepTheLastValidKeyword) {
  const WebVttResult result = WebVttParser::Parse(wpt::kSettingsAlign);
  ASSERT_EQ(result.cues.size(), 13U);
  const std::vector<std::string> expected = {
      "center", "start", "center", "end", "left", "right", "end",
      "end",    "end",   "end",    "end", "end",  "center"};
  for (size_t index = 0; index < expected.size(); ++index) {
    SCOPED_TRACE(index);
    EXPECT_EQ(result.cues[index].alignment, expected[index]);
  }
}

TEST(WebVttWptFileParsingTest, VerticalSettingsIgnoreInvalidKeywords) {
  const WebVttResult result = WebVttParser::Parse(wpt::kSettingsVertical);
  ASSERT_EQ(result.cues.size(), 8U);
  const std::vector<bool> expected = {false, true,  true,  true,
                                      false, false, false, false};
  for (size_t index = 0; index < expected.size(); ++index) {
    SCOPED_TRACE(index);
    EXPECT_EQ(result.cues[index].vertical, expected[index]);
  }
}

TEST(WebVttWptFileParsingTest, SizeSettingsRequireAPercentageUpToOneHundred) {
  const WebVttResult result = WebVttParser::Parse(wpt::kSettingsSize);
  ASSERT_EQ(result.cues.size(), 16U);
  const std::vector<double> valid = {100.0, 2.0, 0.0, 0.0, 100.0, 50.0, 1.5};
  for (size_t index = 0; index < valid.size(); ++index) {
    SCOPED_TRACE(index);
    EXPECT_EQ(result.cues[index].size, valid[index]);
  }
  for (size_t index = valid.size(); index < result.cues.size(); ++index) {
    SCOPED_TRACE(index);
    EXPECT_EQ(result.cues[index].size, 100.0);
  }
}

TEST(WebVttWptFileParsingTest, PositionSettingsAreAppliedAtomically) {
  const WebVttResult result = WebVttParser::Parse(wpt::kSettingsPosition);
  ASSERT_EQ(result.cues.size(), 25U);
  struct Position {
    double value;
    const char* alignment;
  };
  const std::vector<Position> valid = {
      {1.0, "auto"},      {100.0, "auto"}, {1.0, "auto"},       {1.5, "auto"},
      {1.0, "line-left"}, {1.0, "center"}, {1.0, "line-right"}, {1.0, "auto"}};
  for (size_t index = 0; index < valid.size(); ++index) {
    SCOPED_TRACE(index);
    EXPECT_EQ(result.cues[index].position, valid[index].value);
    EXPECT_EQ(result.cues[index].position_alignment, valid[index].alignment);
  }
  const TextCue defaults;
  for (size_t index = valid.size(); index < result.cues.size(); ++index) {
    SCOPED_TRACE(index);
    EXPECT_EQ(result.cues[index].position, defaults.position);
    EXPECT_EQ(result.cues[index].position_alignment,
              defaults.position_alignment);
  }
}

TEST(WebVttWptFileParsingTest, MultipleSettingsApplyTogether) {
  const WebVttResult result = WebVttParser::Parse(wpt::kSettingsMultiple);
  ASSERT_EQ(result.cues.size(), 2U);
  const WebVttResult anonymous =
      WebVttParser::Parse(AnonymousDocument({"text0", "text1"}));
  ASSERT_EQ(anonymous.cues.size(), 2U);
  const TextCue& first = result.cues[0];
  EXPECT_NE(first.id, anonymous.cues[0].id);
  EXPECT_EQ(CueText(first), "text0");
  EXPECT_EQ(first.alignment, "start");
  EXPECT_EQ(first.line, 1.0);
  EXPECT_FALSE(first.snap_to_lines);
  EXPECT_TRUE(first.vertical);
  EXPECT_EQ(first.size, 50.0);
  EXPECT_EQ(first.position, 25.0);
  const TextCue& second = result.cues[1];
  EXPECT_NE(second.id, anonymous.cues[1].id);
  EXPECT_EQ(CueText(second), "text1");
  EXPECT_EQ(second.alignment, "center");
  EXPECT_EQ(second.line, 1.0);
  EXPECT_TRUE(second.snap_to_lines);
  EXPECT_TRUE(second.vertical);
  EXPECT_EQ(second.size, 0.0);
  EXPECT_EQ(second.position, 100.0);
}

TEST(WebVttWptFileParsingTest, CueTextTagsMapToStyledRuns) {
  const WebVttResult result = WebVttParser::Parse(
      "WEBVTT\n\n00:00.000 --> 00:01.000\n"
      "<c.red.blue>colour</c> <b>bold <i>both</i></b> <v Speaker>voice</v> "
      "<lang en>English</lang> <ruby>base<rt>reading</rt></ruby> "
      "&#x1F600; &amp; <00:00:00.500>end\n");
  ASSERT_EQ(result.cues.size(), 1);
  ASSERT_GE(result.cues[0].runs.size(), 6);
  EXPECT_EQ(result.cues[0].runs[0].classes,
            (std::vector<std::string>{"red", "blue"}));
  EXPECT_TRUE(std::any_of(result.cues[0].runs.begin(),
                          result.cues[0].runs.end(),
                          [](const StyledTextRun& run) { return run.bold; }));
  EXPECT_TRUE(std::any_of(
      result.cues[0].runs.begin(), result.cues[0].runs.end(),
      [](const StyledTextRun& run) { return run.bold && run.italic; }));
  EXPECT_TRUE(std::any_of(
      result.cues[0].runs.begin(), result.cues[0].runs.end(),
      [](const StyledTextRun& run) { return run.voice == "Speaker"; }));
  EXPECT_TRUE(std::any_of(
      result.cues[0].runs.begin(), result.cues[0].runs.end(),
      [](const StyledTextRun& run) { return run.language == "en"; }));
  EXPECT_EQ(result.cues[0].ruby_annotation, "reading");
  EXPECT_TRUE(std::any_of(result.cues[0].runs.begin(),
                          result.cues[0].runs.end(),
                          [](const StyledTextRun& run) {
                            return run.has_timestamp && run.timestamp == 0.5;
                          }));
}

TEST(WebVttWptFileParsingTest, CueSettingsRetainAlignmentAndLineMode) {
  const WebVttResult result = WebVttParser::Parse(
      "WEBVTT\n\n"
      "00:00.000 --> 00:01.000 align:start position:25%,line-left\na\n\n"
      "00:01.000 --> 00:02.000 align:right line:50%,center\nb\n");
  ASSERT_EQ(result.cues.size(), 2);
  EXPECT_EQ(result.cues[0].alignment, "start");
  EXPECT_EQ(result.cues[0].position, 25.0);
  EXPECT_EQ(result.cues[0].position_alignment, "line-left");
  EXPECT_TRUE(result.cues[0].snap_to_lines);
  EXPECT_EQ(result.cues[1].alignment, "right");
  EXPECT_EQ(result.cues[1].line, 50.0);
  EXPECT_FALSE(result.cues[1].snap_to_lines);
  EXPECT_EQ(result.cues[1].line_alignment, "center");
}

TEST(WebVttRecoveryTest, RejectsMalformedSignatures) {
  const std::vector<std::string> inputs = {
      "VTTWEB\n",
      "WEBVTT\f\n",
      std::string("WEBVTT") + "\xC2\xA0" + "foo\n",
      "webvtt\n",
      "WEBVTTfoo\n",
      "WEBVT",
      "WEBSRT\n",
      std::string("WEBVTT\0\n", 8),
      "00:00:00.000 --> 00:00:01.000\ninvalid\n",
      std::string(kByteOrderMark) + std::string(kByteOrderMark) + "WEBVTT\n"};
  for (const std::string& input : inputs) {
    SCOPED_TRACE(input);
    const WebVttResult result =
        WebVttParser::Parse(input + "\n\n00:00:00.000 --> 00:00:01.000\nx\n");
    EXPECT_TRUE(result.cues.empty());
    EXPECT_FALSE(result.warnings.empty());
  }
}

TEST(WebVttRecoveryTest, ByteOrderMarkSplitAcrossFeedsIsStripped) {
  const std::string input = std::string(kByteOrderMark) +
                            "WEBVTT\n\n00:00:00.000 --> 00:00:01.000\ntext\n";
  for (const size_t chunk : {size_t{1}, size_t{2}, size_t{4}}) {
    SCOPED_TRACE(chunk);
    WebVttParser parser;
    std::vector<TextCue> cues;
    const auto callback = [&cues](TextCue cue) {
      cues.push_back(std::move(cue));
    };
    for (size_t offset = 0; offset < input.size(); offset += chunk) {
      parser.Feed(std::string_view(input).substr(offset, chunk), callback);
    }
    const WebVttResult finished = parser.Finish();
    EXPECT_TRUE(finished.warnings.empty());
    ASSERT_EQ(cues.size(), 1U);
    EXPECT_EQ(CueText(cues[0]), "text");
  }
}

TEST(WebVttRecoveryTest, PartialByteOrderMarkPrefixIsNotSwallowed) {
  WebVttParser parser;
  parser.Feed("\xEF\xBB", nullptr);
  parser.Feed("WEBVTT\n", nullptr);
  const WebVttResult result = parser.Finish();
  ASSERT_FALSE(result.warnings.empty());
  EXPECT_EQ(result.warnings[0].reason, "missing WEBVTT signature");
}

TEST(WebVttRecoveryTest,
     TimingLineAfterIdentifierKeepsIdentifierWithoutWarning) {
  const WebVttResult result = WebVttParser::Parse(
      "WEBVTT\n\nfirst\n00:00:00.000 --> 00:00:01.000\none\n\n"
      "second\n00:00:01.000 --> 00:00:02.000\ntwo\n");
  EXPECT_TRUE(result.warnings.empty());
  ASSERT_EQ(result.cues.size(), 2U);
  const WebVttResult anonymous = WebVttParser::Parse(
      "WEBVTT\n\n00:00:00.000 --> 00:00:01.000\none\n\n"
      "00:00:01.000 --> 00:00:02.000\ntwo\n");
  ASSERT_EQ(anonymous.cues.size(), 2U);
  EXPECT_NE(result.cues[0].id, anonymous.cues[0].id);
  EXPECT_NE(result.cues[1].id, anonymous.cues[1].id);
}

TEST(WebVttRecoveryTest, MalformedTimingDoesNotLeakIdentifierToNextCue) {
  const WebVttResult result = WebVttParser::Parse(
      "WEBVTT\n\nlost\n00:00:00.000 --> broken\nignored\n"
      "00:00:01.000 --> 00:00:02.000\nkept\n");
  ASSERT_EQ(result.cues.size(), 1U);
  EXPECT_EQ(CueText(result.cues[0]), "kept");
  const WebVttResult anonymous =
      WebVttParser::Parse("WEBVTT\n\n00:00:01.000 --> 00:00:02.000\nkept\n");
  ASSERT_EQ(anonymous.cues.size(), 1U);
  EXPECT_EQ(result.cues[0].id, anonymous.cues[0].id);
}

TEST(WebVttRecoveryTest, TimingLinesInsideStyleAndRegionBlocksStartNewBlocks) {
  const WebVttResult result = WebVttParser::Parse(
      "WEBVTT\n\nSTYLE\n::cue { color: red }\n"
      "00:00:00.000 --> 00:00:01.000\nstyled\n\n"
      "REGION\nid:area\nwidth:40%\n"
      "00:00:01.000 --> 00:00:02.000 region:area\nplaced\n");
  ASSERT_EQ(result.styles.size(), 1U);
  ASSERT_EQ(result.regions.size(), 1U);
  EXPECT_EQ(result.regions[0].id, "area");
  ASSERT_EQ(result.cues.size(), 2U);
  EXPECT_EQ(CueText(result.cues[0]), "styled");
  EXPECT_EQ(CueText(result.cues[1]), "placed");
  EXPECT_EQ(result.cues[1].region, "area");
}

TEST(WebVttRecoveryTest, KeywordBlocksNeedOnlyTrailingWhitespace) {
  const WebVttResult result = WebVttParser::Parse(
      "WEBVTT\n\nSTYLE \t\n::cue { color: red }\n\n"
      "REGION\t \nid:area\n\nSTYLES\n::cue { color: blue }\n");
  EXPECT_EQ(result.styles.size(), 1U);
  EXPECT_EQ(result.regions.size(), 1U);
}

TEST(WebVttRecoveryTest, NoteBlockWithArrowOnLaterLineIsDiscarded) {
  const WebVttResult result = WebVttParser::Parse(
      "WEBVTT\n\nNOTE\nfirst\nsecond --> third\n\n"
      "00:00:00.000 --> 00:00:01.000\ntext\n");
  ASSERT_EQ(result.cues.size(), 1U);
  EXPECT_EQ(CueText(result.cues[0]), "text");
}

TEST(WebVttRecoveryTest, TimingsAcceptTrailingJunkAsSettings) {
  const WebVttResult result = WebVttParser::Parse(
      "WEBVTT\n\n00:00:00.000 --> 00:00:01.000junk align:end\ntext\n");
  ASSERT_EQ(result.cues.size(), 1U);
  EXPECT_EQ(result.cues[0].end_time, 1.0);
  EXPECT_EQ(result.cues[0].alignment, "end");
}

TEST(WebVttRecoveryTest, FormFeedSeparatesCueSettings) {
  const WebVttResult result = WebVttParser::Parse(
      "WEBVTT\n\n00:00:00.000 --> 00:00:01.000\fsize:50%\falign:end\ntext\n");
  ASSERT_EQ(result.cues.size(), 1U);
  EXPECT_EQ(result.cues[0].size, 50.0);
  EXPECT_EQ(result.cues[0].alignment, "end");
}

TEST(WebVttRecoveryTest, OversizedBlockStillSplitsAtTheNextTimingLine) {
  WebVttOptions options;
  options.max_cue_text_bytes = 16;
  options.max_line_bytes = 64;
  const WebVttResult result = WebVttParser::Parse(
      "WEBVTT\n\n00:00:00.000 --> 00:00:01.000\n" + std::string(60, 'x') +
          "\n" + std::string(60, 'y') + "\n" +
          "00:00:02.000 --> 00:00:03.000\nok\n",
      options);
  ASSERT_EQ(result.cues.size(), 1U);
  EXPECT_EQ(CueText(result.cues[0]), "ok");
}

TEST(WebVttWptFileParsingTest, RejectsCueTextBeyondNestingLimit) {
  WebVttOptions options;
  options.max_nesting_depth = 2;
  const WebVttResult result = WebVttParser::Parse(
      "WEBVTT\n\n00:00.000 --> 00:01.000\n<b><i><u>x</u></i></b>\n", options);
  EXPECT_TRUE(result.cues.empty());
  ASSERT_EQ(result.warnings.size(), 1);
  EXPECT_EQ(result.warnings[0].reason, "cue text nesting limit exceeded");
}

TEST(WebVttWptFileParsingTest, EmitsCueWhenItsBlockCompletes) {
  WebVttParser parser;
  size_t count = 0;
  const auto callback = [&count](TextCue cue) {
    EXPECT_EQ(cue.runs.front().text, "ready");
    ++count;
  };
  parser.Feed("WEBVTT\n\n00:00.000 --> 00:01.000\nready\n\n", callback);
  EXPECT_EQ(count, 1);
  EXPECT_TRUE(parser.Finish().cues.empty());
}

}
}
