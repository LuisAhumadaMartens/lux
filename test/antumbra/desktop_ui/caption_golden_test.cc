#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <initializer_list>
#include <memory>
#include <numeric>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "caption_conformance_fixture.h"
#include "golden_expect.h"
#include "golden_image.h"
#include "lux/desktop_ui/desktop_ui.h"
#include "offscreen_presenter.h"
#include "penumbra/interface/port_types.h"
#include "scenarios.h"
#include "ui_rig.h"
#include "umbra/player/ass_parser.h"
#include "umbra/player/text_track.h"
#include "umbra/player/text_track_routing.h"
#include "umbra/text/cea_decoder.h"

namespace lux::desktop_ui {
namespace {

using testing::Rig;
using testing::UiGpuTest;
using umbra::player::TextCue;
using umbra::player::TextTrack;
using umbra::player::TextTrackKind;
using umbra::player::TextTrackMode;
using umbra::player::internal::test::Container;

constexpr std::size_t kTrackBudgetBytes = 1U << 20;
constexpr double kPresentationOffsetSeconds = 0.5;

std::string Fixture(const std::string& name) {
  const std::optional<std::string> bytes =
      testing::ReadFile(std::string(LUX_UI_CAPTION_FIXTURE_DIR) + "/" + name);
  EXPECT_TRUE(bytes.has_value()) << name;
  return bytes.value_or(std::string());
}

std::unique_ptr<TextTrack> NewTrack(TextTrackKind kind) {
  auto track = std::make_unique<TextTrack>(kind, "", "en", kTrackBudgetBytes);
  track->set_mode(TextTrackMode::kShowing);
  return track;
}

std::vector<TextCue> ActiveAt(TextTrack& track, double seconds) {
  track.Update(seconds);
  return track.active_cues();
}

std::vector<std::uint8_t> Cc608(const std::vector<std::uint8_t>& bytes) {
  constexpr std::uint8_t kField1Valid = 0xFC;
  std::vector<std::uint8_t> padded = bytes;
  if (padded.size() % 2 != 0) {
    padded.push_back(0);
  }
  std::vector<std::uint8_t> data;
  for (std::size_t index = 0; index < padded.size(); index += 2) {
    data.insert(data.end(), {kField1Valid, padded[index], padded[index + 1]});
  }
  return data;
}

std::vector<std::uint8_t> Cc708(
    std::uint8_t sequence,
    std::initializer_list<std::vector<std::uint8_t>> parts) {
  constexpr std::uint8_t kPacketStart = 0xFF;
  constexpr std::uint8_t kPacketData = 0xFE;
  constexpr std::uint8_t kServiceOne = 0x20;
  std::vector<std::uint8_t> packet = {kServiceOne};
  for (const auto& part : parts) {
    packet.insert(packet.end(), part.begin(), part.end());
  }
  packet.front() |= static_cast<std::uint8_t>(packet.size() - 1);
  if (packet.size() % 2 == 0) {
    packet.push_back(0);
  }
  std::vector<std::uint8_t> data = {
      kPacketStart,
      static_cast<std::uint8_t>((sequence << 6) | ((packet.size() + 1) / 2)),
      packet.front()};
  for (std::size_t index = 1; index < packet.size(); index += 2) {
    data.insert(data.end(), {kPacketData, packet[index], packet[index + 1]});
  }
  return data;
}

std::vector<std::uint8_t> Ascii(std::string_view text) {
  return {text.begin(), text.end()};
}

std::vector<std::uint8_t> Join(
    std::initializer_list<std::vector<std::uint8_t>> parts) {
  std::vector<std::uint8_t> joined;
  for (const auto& part : parts) {
    joined.insert(joined.end(), part.begin(), part.end());
  }
  return joined;
}

struct CeaStep {
  std::string golden;
  std::string_view visible_text;
  std::vector<std::uint8_t> data;
};

TextCue PlainCue(std::string text) {
  TextCue cue;
  cue.start_time = 0;
  cue.end_time = 1;
  umbra::player::StyledTextRun run;
  run.text = std::move(text);
  cue.runs.push_back(std::move(run));
  return cue;
}

class CaptionGoldenTest : public UiGpuTest {
 protected:
  static std::unique_ptr<Rig> CaptionRig(
      std::vector<TextCue> cues, double seconds,
      const penumbra::CaptionPreferences& preferences = {}) {
    std::unique_ptr<Rig> rig = MakeRig(testing::RigOptions{});
    if (rig == nullptr) {
      return nullptr;
    }
    testing::Playing(rig->harness);
    rig->ui->SetCaptionPreferences(preferences);
    rig->ui->SetCaptionCues(std::move(cues),
                            static_cast<std::int64_t>(seconds * 1.0e6));
    return rig;
  }

  static void Golden(const std::string& name, std::vector<TextCue> cues,
                     double seconds,
                     const penumbra::CaptionPreferences& preferences = {}) {
    ASSERT_FALSE(cues.empty()) << name;
    std::unique_ptr<Rig> rig =
        CaptionRig(std::move(cues), seconds, preferences);
    if (rig == nullptr) {
      return;
    }
    testing::ExpectGolden(name, rig->Render());
  }

  static void StyleGolden(const std::string& name,
                          const penumbra::CaptionPreferences& preferences) {
    Golden(name, {PlainCue("Style preference caption")},
           kPresentationOffsetSeconds, preferences);
  }

  static void PayloadGolden(const std::string& name,
                            const std::string& fixture) {
    auto track = NewTrack(TextTrackKind::kSubtitles);
    ASSERT_TRUE(umbra::player::internal::LoadTextTrackPayload(
        *track, Fixture(fixture), "", false))
        << fixture;
    const std::vector<TextCue> all = track->cues();
    ASSERT_FALSE(all.empty());
    const double seconds = all.front().start_time + kPresentationOffsetSeconds;
    Golden(name, ActiveAt(*track, seconds), seconds);
  }

  static void CeaGoldenSequence(std::initializer_list<CeaStep> steps) {
    auto track = NewTrack(TextTrackKind::kCaptions);
    umbra::player::internal::CaptionCueTimeline timeline;
    umbra::text::CeaDecoder decoder;
    constexpr double kStartSeconds = 1.0;
    constexpr double kStepSeconds = 1.0;
    double time = kStartSeconds;
    for (const auto& step : steps) {
      for (const auto& snapshot : decoder.Push(step.data, time)) {
        timeline.Apply(*track, snapshot);
      }
      time += kStepSeconds;
    }

    std::unique_ptr<Rig> rig = CaptionRig({}, kStartSeconds);
    if (rig == nullptr) {
      return;
    }
    time = kStartSeconds + kPresentationOffsetSeconds;
    for (const auto& step : steps) {
      SCOPED_TRACE(::testing::Message() << "Media time " << time << " s");
      std::vector<TextCue> cues = ActiveAt(*track, time);
      std::string visible_text;
      for (const auto& cue : cues) {
        for (const auto& run : cue.runs) {
          visible_text += run.text;
        }
      }
      EXPECT_EQ(visible_text, step.visible_text);
      rig->ui->SetCaptionCues(std::move(cues),
                              static_cast<std::int64_t>(time * 1.0e6));
      testing::ExpectGolden(step.golden, rig->Render());
      time += kStepSeconds;
    }
  }

  static void CeaContainerGoldens(Container container,
                                  const std::string& cea608_golden,
                                  const std::string& cea708_golden) {
    using umbra::player::internal::test::CaptionFrameSeconds;
    using umbra::player::internal::test::DecodeScriptedCaptions;
    using umbra::player::internal::test::VideoCodec;
    auto tracks = DecodeScriptedCaptions(container, VideoCodec::kH264);
    ASSERT_TRUE(tracks.contains("CC1"));
    ASSERT_TRUE(tracks.contains("SERVICE1"));
    const double seconds = std::midpoint(CaptionFrameSeconds(container, 4),
                                         CaptionFrameSeconds(container, 5));
    CeaTrackGolden(cea608_golden, std::move(tracks.at("CC1")), seconds, "HI");
    CeaTrackGolden(cea708_golden, std::move(tracks.at("SERVICE1")), seconds,
                   "OK");
  }

 private:
  static void CeaTrackGolden(const std::string& name, std::vector<TextCue> cues,
                             double seconds, std::string_view expected_text) {
    SCOPED_TRACE(name);
    auto track = NewTrack(TextTrackKind::kCaptions);
    for (auto& cue : cues) {
      ASSERT_TRUE(track->AddCue(std::move(cue)));
    }
    auto active = ActiveAt(*track, seconds);
    ASSERT_EQ(active.size(), 1U);
    ASSERT_EQ(active.front().runs.size(), 1U);
    EXPECT_EQ(active.front().runs.front().text, expected_text);
    penumbra::CaptionPreferences preferences;
    preferences.font_size_scale = 2.5;
    Golden(name, std::move(active), seconds, preferences);
  }
};

TEST_P(CaptionGoldenTest, WebVttSidecar) {
  PayloadGolden("caption_webvtt_sidecar", "sidecar.vtt");
}

TEST_P(CaptionGoldenTest, WebVttHlsSegmentWithTimestampMap) {
  auto track = NewTrack(TextTrackKind::kSubtitles);
  constexpr double kPtsRolloverSeconds = (std::uint64_t{1} << 33) / 90000.0;
  ASSERT_TRUE(umbra::player::internal::LoadTextTrackPayload(
      *track, Fixture("hls.vtt"), "", false, kPtsRolloverSeconds));
  EXPECT_TRUE(ActiveAt(*track, kPtsRolloverSeconds + 1.5).empty());
  const double seconds = kPtsRolloverSeconds + 2.5;
  Golden("caption_hls_webvtt", ActiveAt(*track, seconds), seconds);
  EXPECT_TRUE(ActiveAt(*track, kPtsRolloverSeconds + 4.5).empty());
}

TEST_P(CaptionGoldenTest, WebVttPlacement) {
  PayloadGolden("caption_webvtt_placement", "placement.vtt");
}

TEST_P(CaptionGoldenTest, WebVttFromMp4) {
  for (const auto& [container, name] :
       {std::pair{Container::kProgressiveMp4, "progressive MP4"},
        std::pair{Container::kFragmentedMp4, "fragmented MP4"}}) {
    SCOPED_TRACE(name);
    auto tracks = umbra::player::internal::test::DecodeMp4WebVtt(container);
    ASSERT_EQ(tracks.size(), 1U);
    ASSERT_TRUE(tracks.contains("wvtt"));
    auto& cues = tracks.at("wvtt");
    ASSERT_EQ(cues.size(), 1U);
    ASSERT_EQ(cues.front().runs.size(), 1U);
    EXPECT_EQ(cues.front().runs.front().text, "WebVTT from MP4");
    auto track = NewTrack(TextTrackKind::kSubtitles);
    ASSERT_TRUE(track->AddCue(std::move(cues.front())));
    EXPECT_TRUE(ActiveAt(*track, 0.999).empty());
    constexpr double kStartSeconds = 1.0;
    Golden("caption_mp4_webvtt", ActiveAt(*track, kStartSeconds),
           kStartSeconds);
    EXPECT_EQ(ActiveAt(*track, 1.999).size(), 1U);
    EXPECT_TRUE(ActiveAt(*track, 2.0).empty());
  }
}

TEST_P(CaptionGoldenTest, SubRipSidecar) {
  PayloadGolden("caption_subrip", "sidecar.srt");
}

TEST_P(CaptionGoldenTest, ImscTextSidecar) {
  PayloadGolden("caption_imsc_text", "imsc_text.ttml");
}

TEST_P(CaptionGoldenTest, ImscTextRegionsAtFixedTimes) {
  auto track = NewTrack(TextTrackKind::kSubtitles);
  ASSERT_TRUE(umbra::player::internal::LoadTextTrackPayload(
      *track, Fixture("imsc_regions.ttml"), "", false));
  constexpr double kBothRegionsSeconds = 1.5;
  auto both = ActiveAt(*track, kBothRegionsSeconds);
  ASSERT_EQ(both.size(), 2U);
  Golden("caption_imsc_text_regions", std::move(both), kBothRegionsSeconds);
  constexpr double kLowerRegionSeconds = 2.5;
  auto lower = ActiveAt(*track, kLowerRegionSeconds);
  ASSERT_EQ(lower.size(), 1U);
  EXPECT_EQ(lower.front().region, "lower");
  Golden("caption_imsc_text_lower_region", std::move(lower),
         kLowerRegionSeconds);
  EXPECT_TRUE(ActiveAt(*track, 3.5).empty());
}

TEST_P(CaptionGoldenTest, ImscTextFromMp4) {
  const std::string document = Fixture("imsc_text.ttml");
  for (const auto& [container, name] :
       {std::pair{Container::kProgressiveMp4, "progressive MP4"},
        std::pair{Container::kFragmentedMp4, "fragmented MP4"}}) {
    SCOPED_TRACE(name);
    auto tracks =
        umbra::player::internal::test::DecodeMp4Imsc(container, document);
    ASSERT_EQ(tracks.size(), 1U);
    ASSERT_TRUE(tracks.contains("stpp"));
    auto& cues = tracks.at("stpp");
    ASSERT_EQ(cues.size(), 2U);
    auto track = NewTrack(TextTrackKind::kSubtitles);
    for (auto& cue : cues) {
      ASSERT_TRUE(track->AddCue(std::move(cue)));
    }
    auto first = ActiveAt(*track, 0.0);
    ASSERT_EQ(first.size(), 1U);
    ASSERT_EQ(first.front().runs.size(), 1U);
    EXPECT_EQ(first.front().runs.front().text, "IMSC text profile");
    Golden("caption_imsc_text_mp4", std::move(first), 0.0);
    EXPECT_EQ(ActiveAt(*track, 1.999).size(), 1U);
    EXPECT_TRUE(ActiveAt(*track, 2.0).empty());
    EXPECT_TRUE(ActiveAt(*track, 2.999).empty());
    auto second = ActiveAt(*track, 3.0);
    ASSERT_EQ(second.size(), 1U);
    ASSERT_EQ(second.front().runs.size(), 1U);
    EXPECT_EQ(second.front().runs.front().text, "Second cue");
    Golden("caption_imsc_text_mp4_second", std::move(second), 3.0);
    EXPECT_EQ(ActiveAt(*track, 3.999).size(), 1U);
    EXPECT_TRUE(ActiveAt(*track, 4.0).empty());
  }
}

TEST_P(CaptionGoldenTest, AssSubset) {
  PayloadGolden("caption_ass_subset", "subset.ass");
}

TEST_P(CaptionGoldenTest, AssPlacementAndOverrides) {
  auto track = NewTrack(TextTrackKind::kSubtitles);
  ASSERT_TRUE(umbra::player::internal::LoadTextTrackPayload(
      *track, Fixture("placement.ass"), "", false, 0.0));
  auto active = ActiveAt(*track, kPresentationOffsetSeconds);
  ASSERT_EQ(active.size(), 2U);
  ASSERT_EQ(active.front().runs.size(), 1U);
  EXPECT_EQ(active.front().runs.front().text,
            "Event margin\nSecond\xC2\xA0line");
  Golden("caption_ass_placement", std::move(active),
         kPresentationOffsetSeconds);
}

TEST_P(CaptionGoldenTest, SsaLegacyAlignmentAndFade) {
  auto track = NewTrack(TextTrackKind::kSubtitles);
  ASSERT_TRUE(umbra::player::internal::LoadTextTrackPayload(
      *track, Fixture("fade.ssa"), "", false, 0.0));
  constexpr double kFadeInSeconds = 1.25;
  constexpr double kOpaqueSeconds = 2.5;
  constexpr double kFadeOutSeconds = 4.0;
  Golden("caption_ssa_fade_in", ActiveAt(*track, kFadeInSeconds),
         kFadeInSeconds);
  Golden("caption_ssa_opaque", ActiveAt(*track, kOpaqueSeconds),
         kOpaqueSeconds);
  Golden("caption_ssa_fade_out", ActiveAt(*track, kFadeOutSeconds),
         kFadeOutSeconds);
}

TEST_P(CaptionGoldenTest, AssUnsupportedTagsRenderStyledFallback) {
  const std::string script = Fixture("degraded.ass");
  const auto parsed = umbra::player::AssParser::Parse(script);
  ASSERT_EQ(parsed.warnings.size(), 1U);
  EXPECT_EQ(parsed.warnings.front().reason,
            "out-of-subset override tags degraded to styled text");
  auto track = NewTrack(TextTrackKind::kSubtitles);
  ASSERT_TRUE(umbra::player::internal::LoadTextTrackPayload(*track, script, "",
                                                            false, 0.0));
  auto active = ActiveAt(*track, kPresentationOffsetSeconds);
  ASSERT_EQ(active.size(), 1U);
  ASSERT_EQ(active.front().runs.size(), 1U);
  const auto& run = active.front().runs.front();
  EXPECT_EQ(run.text, "Styled fallback");
  EXPECT_DOUBLE_EQ(run.font_size, 12.0);
  EXPECT_EQ(run.foreground_argb, 0xFFFFD060U);
  Golden("caption_ass_degraded", std::move(active), kPresentationOffsetSeconds);
}

TEST_P(CaptionGoldenTest, Cea608PopOn) {
  CeaGoldenSequence({
      {.golden = "caption_cea608_blank",
       .visible_text = "",
       .data =
           Cc608(Join({{0x14, 0x20, 0x14, 0x20}, Ascii("POP-ON CAPTION")}))},
      {.golden = "caption_cea608_pop_on",
       .visible_text = "POP-ON CAPTION",
       .data = Cc608({0x14, 0x2F, 0x14, 0x2F})},
      {.golden = "caption_cea608_pop_on",
       .visible_text = "POP-ON CAPTION",
       .data = Cc608(Ascii("SECOND PAGE"))},
      {.golden = "caption_cea608_pop_on_replaced",
       .visible_text = "SECOND PAGE",
       .data = Cc608({0x14, 0x2F, 0x14, 0x2F})},
  });
}

TEST_P(CaptionGoldenTest, Cea608PositionedRows) {
  CeaGoldenSequence({
      {.golden = "caption_cea608_positioned",
       .visible_text = "    THIRD ROW TEXT\nFOURTH ROW, TEXT",
       .data = Cc608(Join({{0x14, 0x20},
                           {0x12, 0x54},
                           Ascii("THIRD ROW TEXT"),
                           {0x12, 0x72},
                           Ascii("FOURTH ROW, TEXT"),
                           {0x14, 0x2F, 0x14, 0x2F}}))},
  });
}

TEST_P(CaptionGoldenTest, Cea608RollUp) {
  CeaGoldenSequence({
      {.golden = "caption_cea608_roll_up",
       .visible_text = "ROLL-UP CAPTION",
       .data =
           Cc608(Join({{0x14, 0x25, 0x14, 0x25}, Ascii("ROLL-UP CAPTION")}))},
      {.golden = "caption_cea608_roll_up_two_rows",
       .visible_text = "ROLL-UP CAPTION\nSECOND LINE",
       .data = Cc608(Join({{0x14, 0x2D}, Ascii("SECOND LINE")}))},
      {.golden = "caption_cea608_roll_up_scrolled",
       .visible_text = "SECOND LINE\nTHIRD LINE",
       .data = Cc608(Join({{0x14, 0x2D}, Ascii("THIRD LINE")}))},
  });
}

TEST_P(CaptionGoldenTest, Cea608PaintOn) {
  CeaGoldenSequence({
      {.golden = "caption_cea608_paint_on_partial",
       .visible_text = "PAINT-ON",
       .data = Cc608(
           Join({{0x14, 0x29, 0x14, 0x29, 0x14, 0x60}, Ascii("PAINT-ON")}))},
      {.golden = "caption_cea608_paint_on",
       .visible_text = "PAINT-ON CAPTION",
       .data = Cc608(Ascii(" CAPTION"))},
      {.golden = "caption_cea608_blank",
       .visible_text = "",
       .data = Cc608({0x14, 0x2C, 0x14, 0x2C})},
  });
}

TEST_P(CaptionGoldenTest, Cea708WindowVisibility) {
  constexpr std::uint8_t kShowWindows = 0x89;
  constexpr std::uint8_t kHideWindows = 0x8A;
  constexpr std::uint8_t kDeleteWindows = 0x8C;
  constexpr std::uint8_t kFirstWindow = 0x01;
  constexpr std::uint8_t kSecondWindow = 0x02;
  CeaGoldenSequence({
      {.golden = "caption_cea708_window",
       .visible_text = "708 WINDOW CAPTION",
       .data = Cc708(0, {{0x98, 0x20, 30, 209, 0x82, 0x11, 0x00},
                         Ascii("708 WINDOW CAPTION")})},
      {.golden = "caption_cea708_window",
       .visible_text = "708 WINDOW CAPTION",
       .data = Cc708(1, {{0x99, 0x00, 59, 20, 0x60, 0x0F, 0x00},
                         Ascii("SECOND WINDOW")})},
      {.golden = "caption_cea708_two_windows",
       .visible_text = "708 WINDOW CAPTIONSECOND WINDOW",
       .data = Cc708(2, {{kShowWindows, kSecondWindow}})},
      {.golden = "caption_cea708_window",
       .visible_text = "708 WINDOW CAPTION",
       .data = Cc708(3, {{kHideWindows, kSecondWindow}})},
      {.golden = "caption_cea708_two_windows",
       .visible_text = "708 WINDOW CAPTIONSECOND WINDOW",
       .data = Cc708(0, {{kShowWindows, kSecondWindow}})},
      {.golden = "caption_cea708_second_window",
       .visible_text = "SECOND WINDOW",
       .data = Cc708(1, {{kDeleteWindows, kFirstWindow}})},
      {.golden = "caption_cea608_blank",
       .visible_text = "",
       .data = Cc708(2, {{kDeleteWindows, kSecondWindow}})},
  });
}

TEST_P(CaptionGoldenTest, CeaFromMpegTs) {
  CeaContainerGoldens(Container::kTs, "caption_cea608_ts", "caption_cea708_ts");
}

TEST_P(CaptionGoldenTest, CeaFromProgressiveMp4) {
  CeaContainerGoldens(Container::kProgressiveMp4, "caption_cea608_mp4",
                      "caption_cea708_mp4");
}

TEST_P(CaptionGoldenTest, CeaFromFragmentedMp4) {
  CeaContainerGoldens(Container::kFragmentedMp4, "caption_cea608_fmp4",
                      "caption_cea708_fmp4");
}

TEST_P(CaptionGoldenTest, RightToLeftCue) {
  TextCue cue = PlainCue("abc");
  cue.right_to_left = true;
  Golden("caption_right_to_left", {std::move(cue)}, kPresentationOffsetSeconds);
}

TEST_P(CaptionGoldenTest, TextColourPreference) {
  penumbra::CaptionPreferences preferences;
  preferences.text_color =
      penumbra::CaptionColor{.red = 255, .green = 208, .blue = 96};
  StyleGolden("caption_style_text_colour", preferences);
}

TEST_P(CaptionGoldenTest, TextOpacityPreference) {
  penumbra::CaptionPreferences preferences;
  preferences.text_opacity = 0.4;
  StyleGolden("caption_style_text_opacity", preferences);
}

TEST_P(CaptionGoldenTest, BackgroundColourPreference) {
  penumbra::CaptionPreferences preferences;
  preferences.background_color =
      penumbra::CaptionColor{.red = 0, .green = 64, .blue = 160};
  preferences.background_opacity = 1.0;
  StyleGolden("caption_style_background_colour", preferences);
}

TEST_P(CaptionGoldenTest, BackgroundOpacityPreference) {
  penumbra::CaptionPreferences preferences;
  preferences.background_opacity = 0.0;
  StyleGolden("caption_style_background_opacity", preferences);
}

penumbra::CaptionPreferences EdgePreferences(penumbra::CaptionEdgeStyle edge) {
  penumbra::CaptionPreferences preferences;
  preferences.edge_style = edge;
  preferences.font_size_scale = 2.5;
  preferences.text_color =
      penumbra::CaptionColor{.red = 255, .green = 255, .blue = 255};
  preferences.background_opacity = 0.0;
  return preferences;
}

TEST_P(CaptionGoldenTest, UniformEdgePreference) {
  StyleGolden("caption_style_edge_uniform",
              EdgePreferences(penumbra::CaptionEdgeStyle::kUniform));
}

TEST_P(CaptionGoldenTest, DropShadowEdgePreference) {
  StyleGolden("caption_style_edge_drop_shadow",
              EdgePreferences(penumbra::CaptionEdgeStyle::kDropShadow));
}

TEST_P(CaptionGoldenTest, RaisedEdgePreference) {
  StyleGolden("caption_style_edge_raised",
              EdgePreferences(penumbra::CaptionEdgeStyle::kRaised));
}

TEST_P(CaptionGoldenTest, DepressedEdgePreference) {
  StyleGolden("caption_style_edge_depressed",
              EdgePreferences(penumbra::CaptionEdgeStyle::kDepressed));
}

TEST_P(CaptionGoldenTest, WindowColourPreference) {
  penumbra::CaptionPreferences preferences;
  preferences.window_color =
      penumbra::CaptionColor{.red = 160, .green = 32, .blue = 32};
  preferences.window_opacity = 1.0;
  StyleGolden("caption_style_window_colour", preferences);
}

TEST_P(CaptionGoldenTest, WindowOpacityPreference) {
  penumbra::CaptionPreferences preferences;
  preferences.window_opacity = 0.5;
  StyleGolden("caption_style_window_opacity", preferences);
}

TEST_P(CaptionGoldenTest, FontSizeScalePreference) {
  penumbra::CaptionPreferences preferences;
  preferences.font_size_scale = 1.5;
  StyleGolden("caption_style_font_size", preferences);
}

TEST_P(CaptionGoldenTest, PositionOffsetPreference) {
  penumbra::CaptionPreferences preferences;
  preferences.position_offset_percent = -20;
  StyleGolden("caption_style_position_offset", preferences);
}

TEST_P(CaptionGoldenTest, DisabledCaptionsPaintNothing) {
  penumbra::CaptionPreferences preferences;
  preferences.enabled = false;
  StyleGolden("caption_style_disabled", preferences);
}

TEST_P(CaptionGoldenTest, OnePixelLayoutShiftFailsWithDiffArtefacts) {
  constexpr double kViewportWidth = testing::kLogicalWidth;
  constexpr double kOnePixelPercent = 100.0 / kViewportWidth;
  const std::string artefact =
      "regression_caption_webvtt_sidecar_" +
      penumbra::desktop::testing::BackendName(GetParam());
  std::filesystem::remove(testing::ActualPath(artefact));
  std::filesystem::remove(testing::DiffPath(artefact));
  auto track = NewTrack(TextTrackKind::kSubtitles);
  ASSERT_TRUE(umbra::player::internal::LoadTextTrackPayload(
      *track, Fixture("sidecar.vtt"), "", false));
  std::vector<TextCue> cues = ActiveAt(*track, kPresentationOffsetSeconds);
  ASSERT_EQ(cues.size(), 1U);
  const double seconds = kPresentationOffsetSeconds;
  std::unique_ptr<Rig> reference = CaptionRig(cues, seconds);
  if (reference == nullptr) {
    return;
  }
  const testing::GoldenComparison same = testing::CompareGolden(
      "caption_webvtt_sidecar", reference->Render(), artefact);
  ASSERT_TRUE(same.loaded);
  EXPECT_TRUE(same.within);
  EXPECT_FALSE(std::filesystem::exists(same.diff_path));

  cues.front().position += kOnePixelPercent;
  std::unique_ptr<Rig> shifted = CaptionRig(cues, seconds);
  ASSERT_NE(shifted, nullptr);
  const testing::GoldenComparison regression = testing::CompareGolden(
      "caption_webvtt_sidecar", shifted->Render(), artefact);
  ASSERT_TRUE(regression.loaded);
  EXPECT_FALSE(regression.within)
      << "exceeding " << regression.result.exceeding_fraction << ", mean "
      << regression.result.mean_difference;
  EXPECT_TRUE(std::filesystem::exists(regression.actual_path));
  EXPECT_TRUE(std::filesystem::exists(regression.diff_path));
  std::filesystem::remove(regression.actual_path);
  std::filesystem::remove(regression.diff_path);
}

INSTANTIATE_TEST_SUITE_P(
    Presenters, CaptionGoldenTest,
    ::testing::ValuesIn(penumbra::desktop::testing::AvailableBackends()),
    [](const ::testing::TestParamInfo<
        penumbra::desktop::testing::PresenterBackend>& info) {
      return penumbra::desktop::testing::BackendName(info.param);
    });

}
}
