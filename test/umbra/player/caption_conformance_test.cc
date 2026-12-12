#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

#include "caption_conformance_fixture.h"
#include "gtest/gtest.h"
#include "umbra/player/text_track.h"

namespace umbra::player::internal {
namespace {

using test::Container;
using test::VideoCodec;

struct ExpectedCue {
  std::string text;
  double start = 0.0;
  double end = 0.0;
};

struct CaseParameters {
  Container container;
  VideoCodec codec;
  const char* name;
};

class CaptionConformanceTest : public ::testing::TestWithParam<CaseParameters> {
 protected:
  static std::vector<ExpectedCue> CuesOf(const std::vector<TextCue>& track) {
    std::vector<ExpectedCue> cues;
    for (const TextCue& cue : track) {
      std::string text;
      for (const StyledTextRun& run : cue.runs) {
        text += run.text;
      }
      cues.push_back({text, cue.start_time, cue.end_time});
    }
    std::ranges::sort(cues, {}, &ExpectedCue::start);
    return cues;
  }

  static void ExpectCues(const std::vector<ExpectedCue>& actual,
                         const std::vector<ExpectedCue>& expected) {
    ASSERT_EQ(actual.size(), expected.size());
    for (size_t index = 0; index < expected.size(); ++index) {
      EXPECT_EQ(actual[index].text, expected[index].text) << index;
      EXPECT_NEAR(actual[index].start, expected[index].start, 1e-6) << index;
      EXPECT_NEAR(actual[index].end, expected[index].end, 1e-6) << index;
    }
  }
};

TEST_P(CaptionConformanceTest,
       DecodesTheScriptedCaptionsAtTheirPresentationTimes) {
  const CaseParameters parameters = GetParam();
  const auto captions =
      test::DecodeScriptedCaptions(parameters.container, parameters.codec);
  ASSERT_EQ(captions.size(), 2U);
  ASSERT_TRUE(captions.contains("CC1"));
  ASSERT_TRUE(captions.contains("SERVICE1"));
  const auto seconds = [&parameters](size_t index) {
    return test::CaptionFrameSeconds(parameters.container, index);
  };
  const std::vector<ExpectedCue> popon_and_roll_up = {
      {"HI", seconds(3), seconds(5)},  {"AB", seconds(7), seconds(8)},
      {"AB", seconds(8), seconds(9)},  {"AB\nCD", seconds(9), seconds(10)},
      {"X", seconds(12), seconds(13)},
  };
  const std::vector<ExpectedCue> window = {
      {"OK", seconds(4), seconds(14)},
  };
  ExpectCues(CuesOf(captions.at("CC1")), popon_and_roll_up);
  ExpectCues(CuesOf(captions.at("SERVICE1")), window);
}

INSTANTIATE_TEST_SUITE_P(
    Conformance, CaptionConformanceTest,
    ::testing::Values(
        CaseParameters{Container::kTs, VideoCodec::kH264, "TsH264"},
        CaseParameters{Container::kTs, VideoCodec::kHevc, "TsHevc"},
        CaseParameters{Container::kProgressiveMp4, VideoCodec::kH264,
                       "Mp4H264"},
        CaseParameters{Container::kProgressiveMp4, VideoCodec::kHevc,
                       "Mp4Hevc"},
        CaseParameters{Container::kFragmentedMp4, VideoCodec::kH264,
                       "Fmp4H264"},
        CaseParameters{Container::kFragmentedMp4, VideoCodec::kHevc,
                       "Fmp4Hevc"}),
    [](const ::testing::TestParamInfo<CaseParameters>& info) {
      return std::string(info.param.name);
    });

}
}
