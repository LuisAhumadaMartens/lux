#include "umbra/text/ttml_parser.h"

#include <array>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>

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

TEST(TtmlParserTest, RejectsInvalidOffsetTimeExpressions) {
  constexpr std::array<std::string_view, 9> invalid = {
      "1", "-1s", "+1s", "1e2s", "1E2ms", ".5s", "1.s", "1  s", "1ss"};
  constexpr std::array<std::string_view, 3> attributes = {"begin", "end",
                                                          "dur"};
  for (const std::string_view attribute : attributes) {
    for (const std::string_view value : invalid) {
      const std::string input =
          "<tt><body><p " + std::string(attribute) + "='" + std::string(value) +
          (attribute == "begin" ? "' dur='1s" : "") + "'>x</p></body></tt>";
      EXPECT_FALSE(ParseTtml(input).ok()) << attribute << "=" << value;
    }
  }
}

TEST(TtmlParserTest, AcceptsDecimalOffsetTimesWithEachMetric) {
  constexpr std::array<std::string_view, 6> valid = {
      "1.25h", "1.25m", "1.25s", "1.25ms", "1.25f", "1.25t"};
  constexpr std::array<double, 6> seconds = {4500.0,        75.0,        1.25,
                                             1.25 / 1000.0, 1.25 / 30.0, 1.25};
  for (std::size_t index = 0; index < valid.size(); ++index) {
    const std::string_view value = valid.at(index);
    const std::string input = "<tt><body><p begin='" + std::string(value) +
                              "' dur='1s'>x</p></body></tt>";
    const auto parsed = ParseTtml(input);
    ASSERT_TRUE(parsed.ok()) << value << ": " << parsed.status();
    ASSERT_EQ(parsed->text_cues.size(), 1U) << value;
    EXPECT_DOUBLE_EQ(parsed->text_cues[0].start_time, seconds.at(index))
        << value;
  }
}

TEST(TtmlParserTest, PreservesMixedContentOrderAndStyles) {
  const auto parsed = ParseTtml(
      "<tt><body><p dur='1s'>Before "
      "<span fontStyle='italic'>inside <span fontWeight='bold'>bold</span>"
      " after</span> between<br/>last<span/> end</p></body></tt>");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->text_cues.size(), 1U);
  const auto& runs = parsed->text_cues[0].runs;
  ASSERT_EQ(runs.size(), 8U);
  EXPECT_EQ(runs[0].text, "Before ");
  EXPECT_EQ(runs[1].text, "inside ");
  EXPECT_TRUE(runs[1].italic);
  EXPECT_EQ(runs[2].text, "bold");
  EXPECT_TRUE(runs[2].italic);
  EXPECT_TRUE(runs[2].bold);
  EXPECT_EQ(runs[3].text, " after");
  EXPECT_TRUE(runs[3].italic);
  EXPECT_EQ(runs[4].text, " between");
  EXPECT_FALSE(runs[4].italic);
  EXPECT_EQ(runs[5].text, "\n");
  EXPECT_EQ(runs[6].text, "last");
  EXPECT_EQ(runs[7].text, " end");
}

TEST(TtmlParserTest, InheritsInlineStylesAndAllowsNestedOverrides) {
  const auto parsed = ParseTtml(
      "<tt><body fontWeight='bold'><div fontStyle='italic'>"
      "<p dur='1s' textDecoration='underline'>one "
      "<span fontWeight='normal' fontStyle='normal' "
      "textDecoration='noUnderline'>two "
      "<span fontWeight='bold' textDecoration='underline'>three</span>"
      "</span> four</p></div></body></tt>");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->text_cues.size(), 1U);
  const auto& runs = parsed->text_cues[0].runs;
  ASSERT_EQ(runs.size(), 4U);
  EXPECT_EQ(runs[0].text, "one ");
  EXPECT_TRUE(runs[0].bold);
  EXPECT_TRUE(runs[0].italic);
  EXPECT_TRUE(runs[0].underline);
  EXPECT_EQ(runs[1].text, "two ");
  EXPECT_FALSE(runs[1].bold);
  EXPECT_FALSE(runs[1].italic);
  EXPECT_FALSE(runs[1].underline);
  EXPECT_EQ(runs[2].text, "three");
  EXPECT_TRUE(runs[2].bold);
  EXPECT_FALSE(runs[2].italic);
  EXPECT_TRUE(runs[2].underline);
  EXPECT_EQ(runs[3].text, " four");
  EXPECT_TRUE(runs[3].bold);
  EXPECT_TRUE(runs[3].italic);
  EXPECT_TRUE(runs[3].underline);
}

TEST(TtmlParserTest, ResolvesObliqueWithInheritanceAndOverrides) {
  const auto parsed = ParseTtml(
      "<tt><head><styling>"
      "<style xml:id='slanted' fontStyle='oblique'/>"
      "</styling></head><body style='slanted'><div>"
      "<p dur='1s'>one<span fontStyle='normal'>two"
      "<span fontStyle='oblique'>three</span>four</span>five</p>"
      "</div></body></tt>");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->text_cues.size(), 1U);
  const auto& runs = parsed->text_cues[0].runs;
  ASSERT_EQ(runs.size(), 5U);
  EXPECT_EQ(runs[0].text, "one");
  EXPECT_TRUE(runs[0].italic);
  EXPECT_EQ(runs[1].text, "two");
  EXPECT_FALSE(runs[1].italic);
  EXPECT_EQ(runs[2].text, "three");
  EXPECT_TRUE(runs[2].italic);
  EXPECT_EQ(runs[3].text, "four");
  EXPECT_FALSE(runs[3].italic);
  EXPECT_EQ(runs[4].text, "five");
  EXPECT_TRUE(runs[4].italic);
}

TEST(TtmlParserTest, ResolvesReferencedStylesInOrderWithInlineOverrides) {
  const auto parsed = ParseTtml(
      "<tt xmlns:tts='http://www.w3.org/ns/ttml#styling'><head><styling>"
      "<style xml:id='chain' style='base reset' tts:fontStyle='italic'/>"
      "<style xml:id='base' tts:fontWeight='bold' "
      "tts:fontStyle='normal' tts:textDecoration='underline'/>"
      "<style xml:id='reset' tts:fontWeight='normal' "
      "tts:textDecoration='noUnderline'/>"
      "</styling></head><body style='base'><div style='chain'>"
      "<p dur='1s'>one<span style='reset base' fontWeight='normal'>two"
      "<span style='chain' textDecoration='underline'>three</span>"
      "</span>four</p></div></body></tt>");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->text_cues.size(), 1U);
  const auto& runs = parsed->text_cues[0].runs;
  ASSERT_EQ(runs.size(), 4U);
  EXPECT_EQ(runs[0].text, "one");
  EXPECT_FALSE(runs[0].bold);
  EXPECT_TRUE(runs[0].italic);
  EXPECT_FALSE(runs[0].underline);
  EXPECT_EQ(runs[1].text, "two");
  EXPECT_FALSE(runs[1].bold);
  EXPECT_FALSE(runs[1].italic);
  EXPECT_TRUE(runs[1].underline);
  EXPECT_EQ(runs[2].text, "three");
  EXPECT_FALSE(runs[2].bold);
  EXPECT_TRUE(runs[2].italic);
  EXPECT_TRUE(runs[2].underline);
  EXPECT_EQ(runs[3].text, "four");
  EXPECT_FALSE(runs[3].bold);
  EXPECT_TRUE(runs[3].italic);
  EXPECT_FALSE(runs[3].underline);
}

TEST(TtmlParserTest, ResolvesSharedChainedReferencesAndXmlWhitespace) {
  const auto parsed = ParseTtml(
      "<tt><head><styling>"
      "<style xml:id='shared' fontWeight='bold'/>"
      "<style xml:id='first' style='shared' fontStyle='italic'/>"
      "<style xml:id='second' style='shared' fontWeight='normal'/>"
      "<style xml:id='combined' style='first&#x9;second'/>"
      "</styling></head><body><p dur='1s' style='combined'>x</p>"
      "</body></tt>");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->text_cues.size(), 1U);
  ASSERT_EQ(parsed->text_cues[0].runs.size(), 1U);
  const auto& run = parsed->text_cues[0].runs[0];
  EXPECT_FALSE(run.bold);
  EXPECT_TRUE(run.italic);
}

TEST(TtmlParserTest, InheritsPropertiesAbsentFromReferencedStyles) {
  const auto parsed = ParseTtml(
      "<tt><head><styling><style xml:id='italic' fontStyle='italic'/>"
      "<style xml:id='reset' fontWeight='normal'/></styling></head>"
      "<body fontWeight='bold' textDecoration='underline'>"
      "<p dur='1s' style='italic'>a<span style='reset'>b</span>c</p>"
      "</body></tt>");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->text_cues.size(), 1U);
  const auto& runs = parsed->text_cues[0].runs;
  ASSERT_EQ(runs.size(), 3U);
  EXPECT_TRUE(runs[0].bold);
  EXPECT_TRUE(runs[0].italic);
  EXPECT_TRUE(runs[0].underline);
  EXPECT_FALSE(runs[1].bold);
  EXPECT_TRUE(runs[1].italic);
  EXPECT_TRUE(runs[1].underline);
  EXPECT_TRUE(runs[2].bold);
}

TEST(TtmlParserTest, OmitsHiddenContentBeforeCollapsingWhitespace) {
  constexpr std::string_view kDocument = R"ttml(
    <tt xmlns="http://www.w3.org/ns/ttml" xmlns:tts="http://www.w3.org/ns/ttml#styling">
      <head>
        <styling>
          <style xml:id="hidden" tts:display="none"/>
          <style xml:id="chained" style="hidden"/>
          <style xml:id="shown" tts:display="auto"/>
        </styling>
        <layout>
          <region xml:id="hidden-region"><style style="chained"/></region>
          <region xml:id="shown-region"/>
        </layout>
      </head>
      <body dur="4s" region="shown-region">
        <div style="chained"><p tts:display="auto">Hidden division</p></div>
        <div>
          <p region="hidden-region">Hidden region</p>
          <p style="shown chained">Hidden by last reference</p>
          <p style="chained" tts:display="auto">First <span style="chained">
            <span tts:display="auto">Hidden span</span><br/>
          </span> second</p>
          <p style="chained shown">Third</p>
        </div>
      </body>
    </tt>)ttml";
  const auto parsed = ParseTtml(kDocument);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->text_cues.size(), 2);
  std::string text;
  for (const auto& run : parsed->text_cues[0].runs) {
    text += run.text;
  }
  EXPECT_EQ(text, "First second");
  ASSERT_EQ(parsed->text_cues[1].runs.size(), 1);
  EXPECT_EQ(parsed->text_cues[1].runs[0].text, "Third");
}

TEST(TtmlParserTest, OmitsHiddenBodyEvenWhenParagraphUsesAuto) {
  const auto parsed = ParseTtml(R"ttml(
    <tt xmlns="http://www.w3.org/ns/ttml" xmlns:tts="http://www.w3.org/ns/ttml#styling">
      <body tts:display="none">
        <div><p dur="1s" tts:display="auto">Hidden body</p></div>
      </body>
    </tt>)ttml");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  EXPECT_TRUE(parsed->text_cues.empty());
}

TEST(TtmlParserTest, ResolvesAndInheritsParagraphDirection) {
  const auto parsed = ParseTtml(
      "<tt xmlns:tts='http://www.w3.org/ns/ttml#styling'><head><styling>"
      "<style xml:id='rtl' tts:direction='rtl'/>"
      "<style xml:id='ltr' tts:direction='ltr'/>"
      "<style xml:id='chain' style='ltr rtl'/>"
      "<style xml:id='unset' fontWeight='bold'/>"
      "</styling></head><body style='chain'><div>"
      "<p dur='1s'>inherited</p>"
      "<p dur='1s' style='unset'>still inherited</p>"
      "<p dur='1s' style='rtl ltr'>reference override</p>"
      "<p dur='1s' style='ltr' tts:direction='rtl'>inline override</p>"
      "<p dur='1s' tts:direction='ltr'>inline reset</p>"
      "<p dur='1s' tts:direction='invalid'>fallback</p>"
      "</div></body></tt>");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->text_cues.size(), 6U);
  EXPECT_TRUE(parsed->text_cues[0].right_to_left);
  EXPECT_TRUE(parsed->text_cues[1].right_to_left);
  EXPECT_FALSE(parsed->text_cues[2].right_to_left);
  EXPECT_TRUE(parsed->text_cues[3].right_to_left);
  EXPECT_FALSE(parsed->text_cues[4].right_to_left);
  EXPECT_FALSE(parsed->text_cues[5].right_to_left);
}

TEST(TtmlParserTest, ParagraphDirectionDefaultsAndDoesNotLeakAcrossSiblings) {
  const auto parsed = ParseTtml(
      "<tt><body><p dur='1s'>default</p>"
      "<div direction='rtl'><p dur='1s'>rtl</p>"
      "<p dur='1s' direction='ltr'>ltr</p>"
      "<p dur='1s'>rtl again</p></div>"
      "<p dur='1s'>default again</p></body></tt>");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->text_cues.size(), 5U);
  EXPECT_FALSE(parsed->text_cues[0].right_to_left);
  EXPECT_TRUE(parsed->text_cues[1].right_to_left);
  EXPECT_FALSE(parsed->text_cues[2].right_to_left);
  EXPECT_TRUE(parsed->text_cues[3].right_to_left);
  EXPECT_FALSE(parsed->text_cues[4].right_to_left);
}

TEST(TtmlParserTest, ContentDirectionOverridesRegionDirection) {
  const auto parsed = ParseTtml(
      "<tt><head><layout>"
      "<region xml:id='rtl' writingMode='rltb'/>"
      "<region xml:id='ltr' writingMode='rl' direction='ltr'/>"
      "</layout></head><body>"
      "<div region='rtl'>"
      "<p dur='1s'>regional default</p>"
      "<p dur='1s' direction='ltr'>paragraph override</p>"
      "</div>"
      "<div region='rtl' direction='ltr'>"
      "<p dur='1s'>ancestor override</p>"
      "</div>"
      "<p dur='1s' region='ltr'>explicit region direction</p>"
      "<p dur='1s'>default direction</p>"
      "</body></tt>");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->text_cues.size(), 5U);
  EXPECT_TRUE(parsed->text_cues[0].right_to_left);
  EXPECT_FALSE(parsed->text_cues[1].right_to_left);
  EXPECT_FALSE(parsed->text_cues[2].right_to_left);
  EXPECT_FALSE(parsed->text_cues[3].right_to_left);
  EXPECT_FALSE(parsed->text_cues[4].right_to_left);
}

TEST(TtmlParserTest, RejectsInvalidStyleReferenceGraphs) {
  constexpr std::array<std::string_view, 7> invalid = {
      "<tt><head><styling><style xml:id='a' style='a'/></styling></head></tt>",
      "<tt><head><styling><style xml:id='a' style='b'/>"
      "<style xml:id='b' style='a'/></styling></head></tt>",
      "<tt><head><styling><style xml:id='a' style='missing'/>"
      "</styling></head></tt>",
      "<tt><head><styling><style xml:id='a'/><style xml:id='a'/>"
      "</styling></head></tt>",
      "<tt><body><p dur='1s' style='missing'>x</p></body></tt>",
      "<tt><body><p dur='1s'>x<br style='missing'/></p></body></tt>",
      "<tt><head><style xml:id='a'/></head>"
      "<body><p dur='1s' style='a'>x</p></body></tt>"};
  for (const auto input : invalid) {
    EXPECT_FALSE(ParseTtml(input).ok()) << input;
  }
}

TEST(TtmlParserTest, ResolvesLongStyleChainsWithoutRecursiveExpansion) {
  std::string input = "<tt><head><styling>";
  for (int i = 0; i < 5000; ++i) {
    input += "<style xml:id='s" + std::to_string(i) + "'";
    if (i != 0) {
      input += " style='s" + std::to_string(i - 1) + "'";
      if (i > 1) {
        input.pop_back();
        input += " s" + std::to_string(i - 2) + "'";
      }
    } else {
      input += " fontWeight='bold'";
    }
    input += "/>";
  }
  input += "</styling></head><body><p dur='1s' style='s4999'>x</p></body></tt>";
  const auto parsed = ParseTtml(input);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->text_cues.size(), 1U);
  ASSERT_EQ(parsed->text_cues[0].runs.size(), 1U);
  EXPECT_TRUE(parsed->text_cues[0].runs[0].bold);
}

TEST(TtmlParserTest, ResolvesTextDecorationTokensWithoutSubstringMatches) {
  const auto parsed = ParseTtml(
      "<tt><body><p dur='1s' textDecoration='underline'>"
      "<span textDecoration='lineThrough noUnderline'>one</span>"
      "<span textDecoration='lineThrough'>two</span>"
      "<span textDecoration='none'>three</span>"
      "</p></body></tt>");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->text_cues.size(), 1U);
  const auto& runs = parsed->text_cues[0].runs;
  ASSERT_EQ(runs.size(), 3U);
  EXPECT_FALSE(runs[0].underline);
  EXPECT_TRUE(runs[1].underline);
  EXPECT_FALSE(runs[2].underline);
}

TEST(TtmlParserTest, CollapsesDefaultWhitespaceAcrossInlineBoundaries) {
  const auto parsed = ParseTtml(
      "<tt><body><p dur='1s'> \t A \n <span fontStyle='italic'> \tB "
      "<span/>  C </span>  D \r\n </p></body></tt>");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->text_cues.size(), 1U);
  const auto& runs = parsed->text_cues[0].runs;
  ASSERT_EQ(runs.size(), 4U);
  EXPECT_EQ(runs[0].text, "A ");
  EXPECT_EQ(runs[1].text, "B ");
  EXPECT_TRUE(runs[1].italic);
  EXPECT_EQ(runs[2].text, "C ");
  EXPECT_TRUE(runs[2].italic);
  EXPECT_EQ(runs[3].text, "D");
}

TEST(TtmlParserTest, PreservesWhitespaceAndNormalizesXmlLineEndings) {
  const auto parsed = ParseTtml(
      "<tt xml:space='preserve'><body><p dur='1s'> \tA\r\nB\rC&#13;"
      "<span>  D\n</span><br/>  E </p></body></tt>");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->text_cues.size(), 1U);
  const auto& runs = parsed->text_cues[0].runs;
  ASSERT_EQ(runs.size(), 4U);
  EXPECT_EQ(runs[0].text, " \tA\nB\nC\r");
  EXPECT_EQ(runs[1].text, "  D\n");
  EXPECT_EQ(runs[2].text, "\n");
  EXPECT_EQ(runs[3].text, "  E ");
}

TEST(TtmlParserTest, InheritsAndResetsXmlSpace) {
  const auto parsed = ParseTtml(
      "<tt xml:space='preserve'><body><div><p dur='1s'> A "
      "<span xml:space='default'>  B  <span> C </span> D  </span>"
      "<span xml:space='preserve'>  E\n F  </span> G </p>"
      "<p dur='1s' xml:space='default'>  H <span xml:space='preserve'>"
      " I  </span>  J  </p></div></body></tt>");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->text_cues.size(), 2U);
  const auto& first = parsed->text_cues[0].runs;
  ASSERT_EQ(first.size(), 6U);
  EXPECT_EQ(first[0].text, " A ");
  EXPECT_EQ(first[1].text, "B ");
  EXPECT_EQ(first[2].text, "C ");
  EXPECT_EQ(first[3].text, "D ");
  EXPECT_EQ(first[4].text, "  E\n F  ");
  EXPECT_EQ(first[5].text, " G ");
  const auto& second = parsed->text_cues[1].runs;
  ASSERT_EQ(second.size(), 3U);
  EXPECT_EQ(second[0].text, "H ");
  EXPECT_EQ(second[1].text, " I  ");
  EXPECT_EQ(second[2].text, "J");
  EXPECT_FALSE(ParseTtml("<tt xml:space='invalid'/>").ok());
}

TEST(TtmlParserTest, TreatsBreaksAndPreservedLinefeedsAsBoundaries) {
  const auto parsed = ParseTtml(
      "<tt><body><p dur='1s'>  A <span>  <br/>  B  </span> <br/>"
      " <span xml:space='preserve'>\n  C \n</span>  D "
      "<span xml:space='preserve'>\n</span> E  </p></body></tt>");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->text_cues.size(), 1U);
  const auto& runs = parsed->text_cues[0].runs;
  ASSERT_EQ(runs.size(), 8U);
  EXPECT_EQ(runs[0].text, "A");
  EXPECT_EQ(runs[1].text, "\n");
  EXPECT_EQ(runs[2].text, "B");
  EXPECT_EQ(runs[3].text, "\n");
  EXPECT_EQ(runs[4].text, "\n  C \n");
  EXPECT_EQ(runs[5].text, "D");
  EXPECT_EQ(runs[6].text, "\n");
  EXPECT_EQ(runs[7].text, "E");
}

TEST(TtmlParserTest, PreservesNestedRubyAnnotationTextInOrder) {
  const auto parsed = ParseTtml(
      "<tt><body><p dur='1s'><span ruby='text'>before "
      "<span>nested</span> after<br/>last</span></p></body></tt>");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->text_cues.size(), 1U);
  EXPECT_EQ(parsed->text_cues[0].ruby_annotation, "before nested after\nlast");
}

TEST(TtmlParserTest, NormalizesRubyAndKeepsNonXmlWhitespace) {
  const auto parsed = ParseTtml(
      "<tt><body><p dur='1s'><span ruby='text'>  A&#160;"
      "  <span> B </span> <br/> C  </span></p></body></tt>");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->text_cues.size(), 1U);
  EXPECT_EQ(parsed->text_cues[0].ruby_annotation, "A\xc2\xa0 B\nC");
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

TEST(TtmlParserTest, IntersectsRegionAndImplicitEndBeforeAddingSampleOffset) {
  constexpr std::string_view input =
      "<tt tickRate='10'><head><layout>"
      "<region xml:id='r' begin='20t' dur='5s'/>"
      "</layout></head><body region='r'>"
      "<p end='2s'>before</p>"
      "<p begin='7s' dur='1s'>after</p>"
      "<p>visible</p>"
      "</body></tt>";
  TtmlParserOptions options;
  options.implicit_end = 5.0;
  options.sample_time_offset = 10.0;
  options.max_cues = 1;
  const auto parsed = ParseTtml(input, options);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->text_cues.size(), 1U);
  EXPECT_DOUBLE_EQ(parsed->text_cues.front().start_time, 12.0);
  EXPECT_DOUBLE_EQ(parsed->text_cues.front().end_time, 15.0);
  ASSERT_EQ(parsed->text_cues.front().runs.size(), 1U);
  EXPECT_EQ(parsed->text_cues.front().runs.front().text, "visible");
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

TEST(TtmlParserTest, DecodesNumericReferencesInTextAndAttributes) {
  for (const auto& [reference, expected] :
       {std::pair{"&#9;&#10;&#13;&#32;", "\x09\x0a\x0d\x20"},
        std::pair{"&#x7F;&#128;&#x7ff;&#2048;",
                  "\x7f\xc2\x80\xdf\xbf\xe0\xa0\x80"},
        std::pair{"&#xD7FF;&#xE000;&#65533;",
                  "\xed\x9f\xbf\xee\x80\x80\xef\xbf\xbd"},
        std::pair{"&#x10000;&#128512;&#x10FFFF;",
                  "\xf0\x90\x80\x80\xf0\x9f\x98\x80\xf4\x8f\xbf\xbf"},
        std::pair{"&#000000000000000000065;&#x0004a;&#38;#60;&#60;&#34;"
                  "&#38;xxe;",
                  "AJ&#60;<\"&xxe;"}}) {
    const std::string input =
        "<tt><body><p dur='1s' xml:space='preserve' xml:lang='" +
        std::string(reference) + "'>" + std::string(reference) +
        "</p></body></tt>";
    const auto parsed = ParseTtml(input);
    ASSERT_TRUE(parsed.ok()) << reference << ": " << parsed.status();
    ASSERT_EQ(parsed->text_cues.size(), 1U);
    ASSERT_EQ(parsed->text_cues[0].runs.size(), 1U);
    EXPECT_EQ(parsed->text_cues[0].runs[0].text, expected) << reference;
    EXPECT_EQ(parsed->text_cues[0].runs[0].language, expected) << reference;
  }
}

TEST(TtmlParserTest, RejectsInvalidNumericReferencesInTextAndAttributes) {
  for (const std::string_view reference :
       {"&#0;",          "&#8;",
        "&#11;",         "&#12;",
        "&#14;",         "&#31;",
        "&#xD800;",      "&#xDFFF;",
        "&#xFFFE;",      "&#xFFFF;",
        "&#x110000;",    "&#1114112;",
        "&#4294967296;", "&#999999999999999999999999;",
        "&#x100000000;", "&#;",
        "&#x;",          "&#X41;",
        "&#-1;",         "&# +1;",
        "&#1a;",         "&#x1g;",
        "&#x 41;",       "&#65",
        "&#x41"}) {
    for (const bool attribute : {false, true}) {
      const std::string input =
          attribute ? "<tt><body><p dur='1s' xml:lang='" +
                          std::string(reference) + "'>x</p></body></tt>"
                    : "<tt><body><p dur='1s'>" + std::string(reference) +
                          "</p></body></tt>";
      const auto parsed = ParseTtml(input);
      ASSERT_FALSE(parsed.ok()) << reference << " attribute=" << attribute;
      EXPECT_EQ(parsed.status().code(), absl::StatusCode::kDataLoss)
          << reference << " attribute=" << attribute;
    }
  }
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

TEST(TtmlParserTest, ResolvesRegionLayoutAndContentOverrides) {
  const auto parsed = ParseTtml(
      "<tt xmlns:tts='http://www.w3.org/ns/ttml#styling'><head><styling>"
      "<style xml:id='chain' style='base later'/>"
      "<style xml:id='later' tts:origin='30% 40%'/>"
      "<style xml:id='base' tts:origin='10% 20%' "
      "tts:writingMode='tbrl'/>"
      "<style xml:id='horizontal' tts:writingMode='lrtb'/>"
      "<style xml:id='place' tts:origin='60% 70%'/>"
      "</styling><layout>"
      "<region xml:id='a' style='chain' tts:origin=' 15%&#xA;25% '/>"
      "<region xml:id='b' style='base'/>"
      "<region xml:id='c' style='chain'/>"
      "</layout></head><body region='a'><div>"
      "<p dur='1s'>region</p>"
      "<p dur='1s' style='horizontal place'>content</p>"
      "<p dur='1s' region='b' writingMode='tblr'>other</p>"
      "<p dur='1s' region='missing'>unknown</p>"
      "<p dur='1s' region='c'>chained</p>"
      "<p dur='1s' style='place' origin='5% 6%' "
      "writingMode='lrtb'>inline</p>"
      "</div><div style='horizontal'><p dur='1s'>inherited</p></div>"
      "</body></tt>");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->text_cues.size(), 7U);
  const auto& vertical = parsed->text_cues[0];
  EXPECT_EQ(vertical.region, "a");
  EXPECT_TRUE(vertical.vertical);
  EXPECT_DOUBLE_EQ(vertical.position, 25);
  EXPECT_DOUBLE_EQ(vertical.line, 15);
  EXPECT_FALSE(vertical.snap_to_lines);
  EXPECT_EQ(vertical.position_alignment, "line-left");
  EXPECT_EQ(vertical.line_alignment, "start");
  EXPECT_FALSE(parsed->text_cues[1].vertical);
  EXPECT_DOUBLE_EQ(parsed->text_cues[1].position, 60);
  EXPECT_DOUBLE_EQ(parsed->text_cues[1].line, 70);
  EXPECT_TRUE(parsed->text_cues[2].vertical);
  EXPECT_DOUBLE_EQ(parsed->text_cues[2].position, 20);
  EXPECT_DOUBLE_EQ(parsed->text_cues[2].line, 10);
  EXPECT_EQ(parsed->text_cues[3].region, "missing");
  EXPECT_DOUBLE_EQ(parsed->text_cues[3].position, 50);
  EXPECT_TRUE(parsed->text_cues[3].snap_to_lines);
  EXPECT_TRUE(parsed->text_cues[4].vertical);
  EXPECT_DOUBLE_EQ(parsed->text_cues[4].position, 40);
  EXPECT_DOUBLE_EQ(parsed->text_cues[4].line, 30);
  EXPECT_FALSE(parsed->text_cues[5].vertical);
  EXPECT_DOUBLE_EQ(parsed->text_cues[5].position, 5);
  EXPECT_DOUBLE_EQ(parsed->text_cues[5].line, 6);
  EXPECT_FALSE(parsed->text_cues[6].vertical);
  EXPECT_DOUBLE_EQ(parsed->text_cues[6].position, 15);
  EXPECT_DOUBLE_EQ(parsed->text_cues[6].line, 25);
}

TEST(TtmlParserTest, ResolvesNestedRegionStylesBeforeInlineStyles) {
  const auto parsed = ParseTtml(
      "<tt><head><styling>"
      "<style xml:id='base' origin='10% 20%' writingMode='lrtb'/>"
      "<style xml:id='nested' origin='30% 40%' writingMode='tbrl'/>"
      "</styling><layout>"
      "<region xml:id='r' style='base' writingMode='lrtb'>"
      "<style style='nested'/><style origin='50% 60%'/>"
      "</region><region xml:id='r2' style='base'>"
      "<style style='nested'/></region></layout></head>"
      "<body region='r'><p dur='1s'>x</p>"
      "<p dur='1s' region='r2'>y</p></body></tt>");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->text_cues.size(), 2U);
  const auto& cue = parsed->text_cues.front();
  EXPECT_FALSE(cue.vertical);
  EXPECT_DOUBLE_EQ(cue.position, 50);
  EXPECT_DOUBLE_EQ(cue.line, 60);
  const auto& nested = parsed->text_cues.back();
  EXPECT_TRUE(nested.vertical);
  EXPECT_DOUBLE_EQ(nested.position, 40);
  EXPECT_DOUBLE_EQ(nested.line, 30);
}

TEST(TtmlParserTest, ValidatesSupportedRegionOriginsAndWritingModes) {
  for (const std::string_view origin :
       {"", "10px 20px", "10% 20px", "10% 20% 30%", "nan% 20%", "1e2% 20%",
        "10%20%", "10.% 20%"}) {
    const auto parsed = ParseTtml(
        "<tt><head><layout><region xml:id='r' origin='" + std::string(origin) +
        "' writingMode='tbrl-invalid'/></layout></head>"
        "<body region='r'><p dur='1s'>x</p></body></tt>");
    ASSERT_TRUE(parsed.ok()) << origin << ": " << parsed.status();
    ASSERT_EQ(parsed->text_cues.size(), 1U);
    EXPECT_DOUBLE_EQ(parsed->text_cues[0].position, 50) << origin;
    EXPECT_TRUE(parsed->text_cues[0].snap_to_lines) << origin;
    EXPECT_FALSE(parsed->text_cues[0].vertical);
  }
  const auto parsed = ParseTtml(
      "<tt><head><layout><region xml:id='r' origin='-.5% +120.5%' "
      "writingMode='tb-lr'/></layout></head><body region='r'>"
      "<p dur='1s'>x</p></body></tt>");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->text_cues.size(), 1U);
  EXPECT_TRUE(parsed->text_cues[0].vertical);
  EXPECT_DOUBLE_EQ(parsed->text_cues[0].position, 100);
  EXPECT_DOUBLE_EQ(parsed->text_cues[0].line, 0);
}

TEST(TtmlParserTest, ResolvesMixedUnitOriginsAgainstRootPixelExtent) {
  const auto parsed = ParseTtml(
      "<tt tts:extent='400px 200px'><head><layout>"
      "<region xml:id='r' tts:origin='100px 60%' tts:writingMode='tbrl' "
      "tts:extent='20px 30px'/></layout></head><body region='r'>"
      "<p dur='1s'>mixed</p><p dur='1s' tts:origin='-10px 300px'>clamped</p>"
      "</body></tt>");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->text_cues.size(), 2U);
  const auto& mixed = parsed->text_cues[0];
  EXPECT_TRUE(mixed.vertical);
  EXPECT_FALSE(mixed.snap_to_lines);
  EXPECT_DOUBLE_EQ(mixed.position, 60);
  EXPECT_DOUBLE_EQ(mixed.line, 25);
  const auto& clamped = parsed->text_cues[1];
  EXPECT_FALSE(clamped.snap_to_lines);
  EXPECT_DOUBLE_EQ(clamped.position, 100);
  EXPECT_DOUBLE_EQ(clamped.line, 0);
}

TEST(TtmlParserTest, RequiresPositivePixelExtentForPixelOrigins) {
  for (const std::string_view extent :
       {"auto", "400px 0px", "-400px 200px", "400px 100%", "400px 200px 1px"}) {
    const auto parsed =
        ParseTtml("<tt tts:extent='" + std::string(extent) +
                  "'><body><p dur='1s' tts:origin='100px 10%'>pixel</p>"
                  "<p dur='1s' tts:origin='0% 0%'>percentage</p></body></tt>");
    ASSERT_TRUE(parsed.ok()) << parsed.status();
    ASSERT_EQ(parsed->text_cues.size(), 2U);
    EXPECT_TRUE(parsed->text_cues[0].snap_to_lines) << extent;
    EXPECT_FALSE(parsed->text_cues[1].snap_to_lines) << extent;
    EXPECT_DOUBLE_EQ(parsed->text_cues[1].position, 0) << extent;
    EXPECT_DOUBLE_EQ(parsed->text_cues[1].line, 0) << extent;
  }
}

TEST(TtmlParserTest, RejectsInvalidRegionStyleReferencesAndDuplicateIds) {
  for (const std::string_view input :
       {"<tt><head><layout><region xml:id='r' style='missing'/></layout>"
        "</head><body><p dur='1s'>x</p></body></tt>",
        "<tt><head><layout><region xml:id='r'><style style='missing'/>"
        "</region></layout></head><body><p dur='1s'>x</p></body></tt>",
        "<tt><head><layout><region xml:id='r'/><region xml:id='r'/>"
        "</layout></head><body><p dur='1s'>x</p></body></tt>"}) {
    const auto parsed = ParseTtml(input);
    ASSERT_FALSE(parsed.ok());
    EXPECT_EQ(parsed.status().code(), absl::StatusCode::kDataLoss);
  }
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

TEST(TtmlParserTest, ValidatesClockTimeSyntaxAndRanges) {
  for (const std::string_view value :
       {"0:00:00", "00:0:00", "00:00:0", "-1:00:00", "00:+1:00", "00:00:1e1",
        "00:00:01.", "00:00:01.5:01", "00:00:01:1", "00:60:00", "00:00:61",
        "00:00:60.1", "00:00:60.0000000000000000001", "00:00:01:30",
        "00:00:01:01.", "00:00:01:01.1"}) {
    for (const std::string_view attribute : {"begin", "end", "dur"}) {
      const auto parsed = ParseTtml(
          "<tt><body><p " + std::string(attribute) + "='" + std::string(value) +
          (attribute == "begin" ? "' dur='2s" : "' begin='0s") +
          "'>x</p></body></tt>");
      EXPECT_FALSE(parsed.ok()) << attribute << "=" << value;
    }
  }
}

TEST(TtmlParserTest, ResolvesClockFramesAndSubframes) {
  const auto parsed = ParseTtml(
      "<tt frameRate='30' frameRateMultiplier='1000 1001' subFrameRate='4'>"
      "<body><p begin='00:00:01:29.3' dur='00:00:00.5'>x</p>"
      "</body></tt>");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_EQ(parsed->text_cues.size(), 1U);
  EXPECT_NEAR(parsed->text_cues[0].start_time, 1.0 + (29.75 / (30.0 / 1.001)),
              0.000001);
  EXPECT_NEAR(parsed->text_cues[0].end_time, 1.5 + (29.75 / (30.0 / 1.001)),
              0.000001);
  EXPECT_FALSE(ParseTtml("<tt frameRate='30' frameRateMultiplier='2 1' "
                         "subFrameRate='4'><body><p begin='00:00:00:30.0' "
                         "dur='1s'>x</p></body></tt>")
                   .ok());
  EXPECT_FALSE(ParseTtml("<tt subFrameRate='4'><body><p "
                         "begin='00:00:00:01.4' dur='1s'>x</p></body></tt>")
                   .ok());
  EXPECT_FALSE(ParseTtml("<tt subFrameRate='0'/>").ok());
  const auto default_subframes = ParseTtml(
      "<tt><body><p begin='00:00:00:01.0' dur='1s'>x</p></body></tt>");
  ASSERT_TRUE(default_subframes.ok()) << default_subframes.status();
  ASSERT_EQ(default_subframes->text_cues.size(), 1U);
  EXPECT_NEAR(default_subframes->text_cues[0].start_time, 1.0 / 30.0, 0.000001);
  const auto high_rate = ParseTtml(
      "<tt frameRate='120'><body><p begin='00:00:00:100' "
      "dur='1s'>x</p></body></tt>");
  ASSERT_TRUE(high_rate.ok()) << high_rate.status();
  ASSERT_EQ(high_rate->text_cues.size(), 1U);
  EXPECT_NEAR(high_rate->text_cues[0].start_time, 100.0 / 120.0, 0.000001);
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
