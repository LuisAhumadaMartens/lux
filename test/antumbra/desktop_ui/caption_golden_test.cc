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

#include "absl/strings/escaping.h"
#include "caption_conformance_fixture.h"
#include "fake_system_fonts.h"
#include "golden_expect.h"
#include "golden_image.h"
#include "lux/desktop_ui/compose.h"
#include "lux/desktop_ui/desktop_ui.h"
#include "offscreen_presenter.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/shared_bytes.h"
#include "scenarios.h"
#include "ui_rig.h"
#include "umbra/player/ass_parser.h"
#include "umbra/player/text_limits.h"
#include "umbra/player/text_track.h"
#include "umbra/player/text_track_routing.h"
#include "umbra/settings/platform.h"
#include "umbra/settings/settings_keys.h"
#include "umbra/settings/store.h"
#include "umbra/text/caption_preferences.h"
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
using umbra::player::internal::test::VideoCodec;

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
                     const penumbra::CaptionPreferences& preferences = {},
                     const std::string& artefact_suffix = {}) {
    ASSERT_FALSE(cues.empty()) << name;
    std::unique_ptr<Rig> rig =
        CaptionRig(std::move(cues), seconds, preferences);
    if (rig == nullptr) {
      return;
    }
    testing::ExpectGolden(name, rig->Render(), artefact_suffix);
  }

  static void StyleGolden(const std::string& name,
                          const penumbra::CaptionPreferences& preferences) {
    Golden(name, {PlainCue("Style preference caption")},
           kPresentationOffsetSeconds, preferences);
  }

  static void LayoutGolden(const std::string& name,
                           const CaptionLayoutOptions& layout,
                           bool hide_controls = false) {
    std::unique_ptr<Rig> rig = CaptionRig({PlainCue("Layout setting caption")},
                                          kPresentationOffsetSeconds);
    if (rig == nullptr) {
      return;
    }
    rig->ui->SetCaptionLayout(layout);
    if (hide_controls) {
      constexpr std::int64_t kControlsHideMillis = 3500;
      rig->harness.AdvanceMillis(kControlsHideMillis);
    }
    testing::ExpectGolden(name, rig->Render());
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

  static void ImscImageGolden(TextTrack& track,
                              const std::string& artefact_suffix = {}) {
    ASSERT_TRUE(track.cues().empty());
    ASSERT_EQ(track.bitmap_cues().size(), 1U);
    constexpr double kBeginSeconds = 1.0;
    constexpr double kShownSeconds = 2.0;
    constexpr double kEndSeconds = 3.0;
    EXPECT_TRUE(track.ActiveBitmapCues(0.999).empty());
    EXPECT_EQ(track.ActiveBitmapCues(kBeginSeconds).size(), 1U);
    auto bitmaps = track.ActiveBitmapCues(kShownSeconds);
    ASSERT_EQ(bitmaps.size(), 1U);
    EXPECT_EQ(track.ActiveBitmapCues(2.999).size(), 1U);
    EXPECT_TRUE(track.ActiveBitmapCues(kEndSeconds).empty());
    auto rig = CaptionRig({}, kShownSeconds);
    if (rig == nullptr) {
      return;
    }
    const auto blank = rig->Render();
    rig->ui->SetCaptionBitmaps(std::move(bitmaps));
    testing::ExpectGolden("caption_imsc_image", rig->Render(), artefact_suffix);
    rig->ui->SetCaptionBitmaps(track.ActiveBitmapCues(kEndSeconds));
    rig->ui->SetCaptionCues({}, static_cast<std::int64_t>(kEndSeconds * 1.0e6));
    EXPECT_EQ(rig->Render().pixels, blank.pixels);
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
    const double seconds = std::midpoint(CaptionFrameSeconds(container, 4),
                                         CaptionFrameSeconds(container, 5));
    for (const VideoCodec codec : {VideoCodec::kH264, VideoCodec::kHevc}) {
      SCOPED_TRACE(codec == VideoCodec::kH264 ? "H.264" : "HEVC");
      const std::string artefact_suffix =
          codec == VideoCodec::kHevc ? "-hevc" : "";
      auto tracks = DecodeScriptedCaptions(container, codec);
      ASSERT_TRUE(tracks.contains("CC1"));
      ASSERT_TRUE(tracks.contains("SERVICE1"));
      CeaTrackGolden(cea608_golden, std::move(tracks.at("CC1")), seconds, "HI",
                     artefact_suffix);
      CeaTrackGolden(cea708_golden, std::move(tracks.at("SERVICE1")), seconds,
                     "OK", artefact_suffix);
    }
  }

 private:
  static void CeaTrackGolden(const std::string& name, std::vector<TextCue> cues,
                             double seconds, std::string_view expected_text,
                             const std::string& artefact_suffix) {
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
    Golden(name, std::move(active), seconds, preferences, artefact_suffix);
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

TEST_P(CaptionGoldenTest, WebVttFromHlsRendition) {
  auto cues =
      umbra::player::internal::test::DecodeHlsWebVtt(Fixture("hls.vtt"));
  ASSERT_EQ(cues.size(), 1U);
  EXPECT_EQ(cues.front().start_time, 2.0);
  EXPECT_EQ(cues.front().end_time, 4.0);
  auto track = NewTrack(TextTrackKind::kSubtitles);
  ASSERT_TRUE(track->AddCue(std::move(cues.front())));
  EXPECT_TRUE(ActiveAt(*track, 1.999).empty());
  Golden("caption_hls_webvtt", ActiveAt(*track, 2.0), 2.0, {}, "-rendition");
  EXPECT_TRUE(ActiveAt(*track, 4.0).empty());
}

TEST_P(CaptionGoldenTest, WebVttFromDashAdaptationSet) {
  auto cues =
      umbra::player::internal::test::DecodeDashWebVtt(Fixture("sidecar.vtt"));
  ASSERT_EQ(cues.size(), 2U);
  EXPECT_EQ(cues.front().start_time, 4.0);
  EXPECT_EQ(cues.front().end_time, 6.0);
  EXPECT_EQ(cues.back().start_time, 7.0);
  EXPECT_EQ(cues.back().end_time, 8.0);
  auto track = NewTrack(TextTrackKind::kSubtitles);
  for (auto& cue : cues) {
    ASSERT_TRUE(track->AddCue(std::move(cue)));
  }
  EXPECT_TRUE(ActiveAt(*track, 3.999).empty());
  Golden("caption_webvtt_sidecar", ActiveAt(*track, 4.0), 4.0, {}, "-dash");
  EXPECT_TRUE(ActiveAt(*track, 6.0).empty());
  EXPECT_EQ(ActiveAt(*track, 7.0).size(), 1U);
  EXPECT_TRUE(ActiveAt(*track, 8.0).empty());
}

TEST_P(CaptionGoldenTest, WebVttPlacement) {
  PayloadGolden("caption_webvtt_placement", "placement.vtt");
}

TEST_P(CaptionGoldenTest, WebVttStyleBlock) {
  PayloadGolden("caption_webvtt_style_block", "style_block.vtt");
}

TEST_P(CaptionGoldenTest, WebVttStyleBlockDisabled) {
  auto track = NewTrack(TextTrackKind::kSubtitles);
  ASSERT_TRUE(umbra::player::internal::LoadTextTrackPayload(
      *track, Fixture("style_block.vtt"), "", false, 0.0, nullptr,
      {.webvtt_style_blocks = false,
       .ttml_max_document_bytes =
           umbra::player::internal::kDefaultTtmlDocumentBytes,
       .live_limits = nullptr}));
  Golden("caption_webvtt_style_block_disabled",
         ActiveAt(*track, kPresentationOffsetSeconds),
         kPresentationOffsetSeconds);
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

TEST_P(CaptionGoldenTest, SubRipFromMatroska) {
  auto tracks = umbra::player::internal::test::DecodeMatroskaSubRip();
  ASSERT_EQ(tracks.size(), 1U);
  ASSERT_TRUE(tracks.contains("srt"));
  auto& cues = tracks.at("srt");
  ASSERT_EQ(cues.size(), 2U);
  EXPECT_NE(cues.front().id, cues.back().id);
  auto track = NewTrack(TextTrackKind::kSubtitles);
  for (auto& cue : cues) {
    ASSERT_TRUE(track->AddCue(std::move(cue)));
  }

  constexpr double kStartSeconds = 1.25;
  constexpr double kOverlapSeconds = 1.75;
  constexpr double kFirstEndSeconds = 2.0;
  constexpr double kSecondEndSeconds = 2.5;
  EXPECT_TRUE(ActiveAt(*track, 1.249).empty());
  auto active = ActiveAt(*track, kStartSeconds);
  ASSERT_EQ(active.size(), 1U);
  ASSERT_EQ(active.front().runs.size(), 1U);
  EXPECT_EQ(active.front().runs.front().text,
            "SubRip from Matroska\nCaf\xC3\xA9");
  Golden("caption_matroska_subrip", std::move(active), kStartSeconds);
  EXPECT_EQ(ActiveAt(*track, 1.749).size(), 1U);
  auto overlapping = ActiveAt(*track, kOverlapSeconds);
  ASSERT_EQ(overlapping.size(), 2U);
  ASSERT_EQ(overlapping.back().runs.size(), 1U);
  EXPECT_EQ(overlapping.back().runs.front().text, "Second Matroska cue");
  Golden("caption_matroska_subrip_overlap", std::move(overlapping),
         kOverlapSeconds);
  EXPECT_EQ(ActiveAt(*track, 1.999).size(), 2U);
  const auto remaining = ActiveAt(*track, kFirstEndSeconds);
  ASSERT_EQ(remaining.size(), 1U);
  ASSERT_EQ(remaining.front().runs.size(), 1U);
  EXPECT_EQ(remaining.front().runs.front().text, "Second Matroska cue");
  EXPECT_EQ(ActiveAt(*track, 2.499).size(), 1U);
  EXPECT_TRUE(ActiveAt(*track, kSecondEndSeconds).empty());
}

TEST_P(CaptionGoldenTest, ImscTextSidecar) {
  PayloadGolden("caption_imsc_text", "imsc_text.ttml");
}

TEST_P(CaptionGoldenTest, ImscImageSidecar) {
  auto track = NewTrack(TextTrackKind::kSubtitles);
  ASSERT_TRUE(umbra::player::internal::LoadTextTrackPayload(
      *track, Fixture("imsc_image.ttml"), "", false));
  ImscImageGolden(*track);
}

TEST_P(CaptionGoldenTest, ImscImageFromMp4) {
  const std::string document = Fixture("imsc_image.ttml");
  for (const auto& [container, name] :
       {std::pair{Container::kProgressiveMp4, "mp4"},
        std::pair{Container::kFragmentedMp4, "fmp4"}}) {
    SCOPED_TRACE(name);
    auto tracks =
        umbra::player::internal::test::DecodeMp4Imsc(container, document);
    ASSERT_EQ(tracks.size(), 1U);
    ASSERT_TRUE(tracks.contains("stpp"));
    auto& decoded = tracks.at("stpp");
    ASSERT_TRUE(decoded.text_cues.empty());
    auto track = NewTrack(TextTrackKind::kSubtitles);
    for (auto& cue : decoded.bitmap_cues) {
      ASSERT_TRUE(track->AddBitmapCue(std::move(cue)));
    }
    ImscImageGolden(*track, std::string("-") + name);
  }
}

TEST_P(CaptionGoldenTest, ImscImageFromMp4Subsamples) {
  std::string document = Fixture("imsc_image.ttml");
  constexpr std::string_view kEmbeddedReference = "\"#stripes\"";
  const std::size_t reference = document.find(kEmbeddedReference);
  ASSERT_NE(reference, std::string::npos);
  document.replace(reference, kEmbeddedReference.size(),
                   "\"urn:mpeg:14496-30:subs:1\"");
  constexpr std::string_view kImageOpen = "encoding=\"Base64\">";
  const std::size_t encoded = document.find(kImageOpen) + kImageOpen.size();
  std::string image;
  ASSERT_TRUE(absl::Base64Unescape(
      std::string_view(document).substr(
          encoded, document.find("</smpte:image>") - encoded),
      &image));
  const std::size_t metadata = document.find("<metadata>");
  constexpr std::string_view kMetadataClose = "</metadata>";
  document.erase(metadata, document.find(kMetadataClose) +
                               kMetadataClose.size() - metadata);
  const std::string sample = document + image;
  for (const auto& [container, name] :
       {std::pair{Container::kProgressiveMp4, "mp4"},
        std::pair{Container::kFragmentedMp4, "fmp4"}}) {
    SCOPED_TRACE(name);
    auto tracks =
        umbra::player::internal::test::DecodeMp4Imsc(container, sample);
    ASSERT_EQ(tracks.size(), 1U);
    ASSERT_TRUE(tracks.contains("stpp"));
    auto track = NewTrack(TextTrackKind::kSubtitles);
    for (auto& cue : tracks.at("stpp").bitmap_cues) {
      ASSERT_TRUE(track->AddBitmapCue(std::move(cue)));
    }
    ImscImageGolden(*track, std::string("-") + name);
  }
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
    auto& cues = tracks.at("stpp").text_cues;
    ASSERT_EQ(cues.size(), 2U);
    auto track = NewTrack(TextTrackKind::kSubtitles);
    for (auto& cue : cues) {
      ASSERT_TRUE(track->AddCue(std::move(cue)));
    }
    auto first = ActiveAt(*track, 0.0);
    ASSERT_EQ(first.size(), 1U);
    const auto& runs = first.front().runs;
    ASSERT_EQ(runs.size(), 2U);
    EXPECT_EQ(runs[0].text, "IMSC");
    EXPECT_FALSE(runs[0].underline);
    EXPECT_EQ(runs[1].text, " text profile");
    EXPECT_TRUE(runs[1].underline);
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

TEST_P(CaptionGoldenTest, AssUnderlineStyleAndOverrides) {
  PayloadGolden("caption_ass_underline", "underline.ass");
}

TEST_P(CaptionGoldenTest, AssBoldAndItalicRuns) {
  PayloadGolden("caption_ass_emphasis", "emphasis.ass");
}

TEST_P(CaptionGoldenTest, AssFromMatroska) {
  auto tracks = umbra::player::internal::test::DecodeMatroskaAss();
  ASSERT_EQ(tracks.size(), 1U);
  ASSERT_TRUE(tracks.contains("ass"));
  auto& cues = tracks.at("ass");
  ASSERT_EQ(cues.size(), 2U);

  auto track = NewTrack(TextTrackKind::kSubtitles);
  for (auto& cue : cues) {
    ASSERT_TRUE(track->AddCue(std::move(cue)));
  }
  EXPECT_TRUE(ActiveAt(*track, 1.249).empty());
  const auto first = ActiveAt(*track, 1.25);
  ASSERT_EQ(first.size(), 1U);
  EXPECT_EQ(first.front().id, 43U);
  ASSERT_EQ(first.front().runs.size(), 1U);
  EXPECT_EQ(first.front().runs.front().text, "Hello, Matroska");
  EXPECT_EQ(ActiveAt(*track, 1.749).size(), 1U);

  constexpr double kOverlapSeconds = 1.75;
  auto overlapping = ActiveAt(*track, kOverlapSeconds);
  ASSERT_EQ(overlapping.size(), 2U);
  EXPECT_EQ(overlapping.back().id, 44U);
  ASSERT_EQ(overlapping.back().runs.size(), 1U);
  EXPECT_EQ(overlapping.back().runs.front().text, "Second dialogue");
  Golden("caption_matroska_ass", std::move(overlapping), kOverlapSeconds);

  EXPECT_EQ(ActiveAt(*track, 1.999).size(), 2U);
  const auto remaining = ActiveAt(*track, 2.0);
  ASSERT_EQ(remaining.size(), 1U);
  EXPECT_EQ(remaining.front().id, 44U);
  EXPECT_EQ(ActiveAt(*track, 2.499).size(), 1U);
  EXPECT_TRUE(ActiveAt(*track, 2.5).empty());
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

TEST_P(CaptionGoldenTest, AssMixedDirectionStyledRuns) {
  auto track = NewTrack(TextTrackKind::kSubtitles);
  ASSERT_TRUE(umbra::player::internal::LoadTextTrackPayload(
      *track, Fixture("mixed_direction.ass"), "", false));
  auto active = ActiveAt(*track, kPresentationOffsetSeconds);
  ASSERT_EQ(active.size(), 2U);
  auto rig = CaptionRig(std::move(active), kPresentationOffsetSeconds);
  if (rig == nullptr) {
    return;
  }
  const auto font = testing::ReadFile(LUX_UI_FONT_COLLECTION);
  ASSERT_TRUE(font.has_value());
  rig->ui->SetCaptionFonts(
      std::make_shared<const std::vector<penumbra::SharedBytes>>(std::vector{
          penumbra::SharedBytes::Adopt({font->begin(), font->end()})}));
  testing::ExpectGolden("caption_ass_mixed_direction", rig->Render());
}

TEST_P(CaptionGoldenTest, AssJapaneseCaption) {
  auto track = NewTrack(TextTrackKind::kSubtitles);
  ASSERT_TRUE(umbra::player::internal::LoadTextTrackPayload(
      *track, Fixture("japanese.ass"), "", false));
  auto active = ActiveAt(*track, kPresentationOffsetSeconds);
  ASSERT_EQ(active.size(), 1U);
  ASSERT_EQ(active.front().runs.size(), 1U);
  EXPECT_EQ(active.front().runs.front().text, "日本語の字幕、映像。");
  const auto font = testing::ReadFile(std::string(LUX_UI_CAPTION_FIXTURE_DIR) +
                                      "/noto_sans_jp_subset.ttf");
  ASSERT_TRUE(font.has_value());
  auto rig = CaptionRig(std::move(active), kPresentationOffsetSeconds);
  if (rig == nullptr) {
    return;
  }
  rig->ui->SetCaptionFonts(
      std::make_shared<const std::vector<penumbra::SharedBytes>>(std::vector{
          penumbra::SharedBytes::Adopt({font->begin(), font->end()})}));
  testing::ExpectGolden("caption_ass_japanese", rig->Render());

  constexpr double kFontSwitchSeconds = 2.5;
  auto switched = ActiveAt(*track, kFontSwitchSeconds);
  ASSERT_EQ(switched.size(), 1U);
  const auto& runs = switched.front().runs;
  ASSERT_EQ(runs.size(), 3U);
  EXPECT_EQ(runs[0].font_family, "Inter");
  EXPECT_EQ(runs[1].font_family, "Noto Sans JP");
  EXPECT_EQ(runs[2].font_family, "Inter");
  rig->ui->SetCaptionCues(std::move(switched), static_cast<std::int64_t>(
                                                   kFontSwitchSeconds * 1.0e6));
  testing::ExpectGolden("caption_ass_inline_font_switch", rig->Render());
}

TEST_P(CaptionGoldenTest, AssArabicAndHebrewCaptionsUseRealGlyphs) {
  auto track = NewTrack(TextTrackKind::kSubtitles);
  ASSERT_TRUE(umbra::player::internal::LoadTextTrackPayload(
      *track, Fixture("rtl_scripts.ass"), "", false));
  auto arabic = ActiveAt(*track, kPresentationOffsetSeconds);
  ASSERT_EQ(arabic.size(), 1U);
  ASSERT_EQ(arabic.front().runs.size(), 1U);
  EXPECT_EQ(arabic.front().runs.front().text, "مرحبا بالعالم");
  EXPECT_EQ(arabic.front().runs.front().font_family, "Noto Sans Arabic");
  std::vector<penumbra::SharedBytes> fonts;
  for (const char* name :
       {"/noto_sans_arabic_subset.ttf", "/noto_sans_hebrew_subset.ttf"}) {
    const auto font =
        testing::ReadFile(std::string(LUX_UI_CAPTION_FIXTURE_DIR) + name);
    ASSERT_TRUE(font.has_value());
    fonts.push_back(penumbra::SharedBytes::Adopt({font->begin(), font->end()}));
  }
  auto rig = CaptionRig(std::move(arabic), kPresentationOffsetSeconds);
  if (rig == nullptr) {
    return;
  }
  rig->ui->SetCaptionFonts(
      std::make_shared<const std::vector<penumbra::SharedBytes>>(
          std::move(fonts)));
  testing::ExpectGolden("caption_ass_arabic", rig->Render());

  constexpr double kHebrewSeconds = 2.5;
  auto hebrew = ActiveAt(*track, kHebrewSeconds);
  ASSERT_EQ(hebrew.size(), 1U);
  const auto& runs = hebrew.front().runs;
  ASSERT_EQ(runs.size(), 3U);
  EXPECT_EQ(runs[0].font_family, "Noto Sans Hebrew");
  EXPECT_EQ(runs[1].font_family, "Inter");
  EXPECT_EQ(runs[2].font_family, "Noto Sans Hebrew");
  rig->ui->SetCaptionCues(std::move(hebrew),
                          static_cast<std::int64_t>(kHebrewSeconds * 1.0e6));
  testing::ExpectGolden("caption_ass_hebrew_latin_runs", rig->Render());
}

TEST_P(CaptionGoldenTest, AssViewerTextColourOverridesAuthorColour) {
  auto track = NewTrack(TextTrackKind::kSubtitles);
  ASSERT_TRUE(umbra::player::internal::LoadTextTrackPayload(
      *track, Fixture("placement.ass"), "", false, 0.0));
  auto active = ActiveAt(*track, kPresentationOffsetSeconds);
  ASSERT_EQ(active.size(), 2U);
  ASSERT_FALSE(active.front().runs.empty());
  ASSERT_TRUE(active.front().runs.front().has_foreground_color);
  EXPECT_EQ(active.front().runs.front().foreground_argb, 0xFFFFD060U);
  penumbra::CaptionPreferences preferences;
  preferences.text_color =
      penumbra::CaptionColor{.red = 255, .green = 64, .blue = 255};
  preferences.font_size_scale = 1.5;
  Golden("caption_ass_colour_override", std::move(active),
         kPresentationOffsetSeconds, preferences);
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
  ASSERT_EQ(parsed.warnings.size(), 2U);
  for (const auto& warning : parsed.warnings) {
    EXPECT_EQ(warning.reason,
              "out-of-subset override tags degraded to styled text");
  }
  auto track = NewTrack(TextTrackKind::kSubtitles);
  ASSERT_TRUE(umbra::player::internal::LoadTextTrackPayload(*track, script, "",
                                                            false, 0.0));
  auto active = ActiveAt(*track, kPresentationOffsetSeconds);
  ASSERT_FALSE(active.empty());
  EXPECT_EQ(active.size(), 1U);
  ASSERT_FALSE(active.front().runs.empty());
  EXPECT_EQ(active.front().runs.size(), 1U);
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

TEST_P(CaptionGoldenTest, VerticalRightToLeftCue) {
  TextCue cue = PlainCue("Vertical caption\nSecond column");
  cue.vertical = true;
  Golden("caption_vertical_right_to_left", {std::move(cue)},
         kPresentationOffsetSeconds);
}

TEST_P(CaptionGoldenTest, VerticalLeftToRightCue) {
  TextCue cue = PlainCue("Vertical caption\nSecond column");
  cue.vertical = true;
  cue.vertical_growing_right = true;
  Golden("caption_vertical_left_to_right", {std::move(cue)},
         kPresentationOffsetSeconds);
}

TEST_P(CaptionGoldenTest, VerticalJapaneseCueUsesASystemFallbackFont) {
  TextCue cue = PlainCue("日本語の字幕、\n映像。");
  cue.vertical = true;
  auto rig = CaptionRig({cue}, kPresentationOffsetSeconds);
  if (rig == nullptr) {
    return;
  }
  ASSERT_TRUE(
      rig->ui
          ->SetSystemFontProvider(std::make_shared<testing::FakeSystemFonts>(
              std::vector{testing::FixtureSystemFont(
                  std::string(LUX_UI_CAPTION_FIXTURE_DIR) +
                      "/noto_sans_jp_subset.ttf",
                  "NotoSansJP-Regular")}))
          .ok());
  rig->ui->SetCaptionCues(
      {std::move(cue)},
      static_cast<std::int64_t>(kPresentationOffsetSeconds * 1.0e6), {"ja"});
  testing::ExpectGolden("caption_vertical_japanese", rig->Render());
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

penumbra::CaptionPreferences ResolvedStylePreferences(
    umbra::settings::TextStyleSource source) {
  umbra::settings::Store store(umbra::settings::GetRegistry(),
                               umbra::settings::Platform::kMacos);
  EXPECT_TRUE(store
                  .Set(umbra::settings::Layer::kUser,
                       umbra::settings::kTextStyleSource, source)
                  .ok());
  EXPECT_TRUE(store
                  .Set(umbra::settings::Layer::kUser,
                       umbra::settings::kTextTextColour, std::string("#40C0FF"))
                  .ok());
  penumbra::CaptionPreferences platform;
  platform.font_size_scale = 1.5;
  platform.text_color =
      penumbra::CaptionColor{.red = 255, .green = 208, .blue = 96};
  return umbra::text::ResolveCaptionPreferences(store.TakeSnapshot(), platform);
}

TEST_P(CaptionGoldenTest, PlatformStyleSourceFillsUnsetPreferences) {
  StyleGolden(
      "caption_style_source_platform",
      ResolvedStylePreferences(umbra::settings::TextStyleSource::kPlatform));
}

TEST_P(CaptionGoldenTest, SettingsStyleSourceIgnoresPlatformPreferences) {
  StyleGolden(
      "caption_style_source_settings",
      ResolvedStylePreferences(umbra::settings::TextStyleSource::kSettings));
}

TEST_P(CaptionGoldenTest, ControlsAvoidanceKeepsCaptionsAboveTheControls) {
  LayoutGolden(
      "caption_layout_avoid_controls",
      CaptionLayoutOptions{.avoid_controls = true, .safe_area_percent = 100});
}

TEST_P(CaptionGoldenTest, AuthoredCaptionsAvoidOnlyTheOpenMenu) {
  auto rig = MakeRig(testing::RigOptions{});
  if (rig == nullptr) {
    return;
  }
  testing::MenuOpened(rig->harness);
  TextCue left = PlainCue("Left");
  left.id = 1;
  left.line_auto = false;
  left.snap_to_lines = false;
  left.line = 40;
  left.position = 10;
  TextCue right = left;
  right.id = 2;
  right.runs.front().text = "Right";
  right.position = 80;
  rig->ui->SetCaptionCues({left, right}, 0);
  testing::ExpectGolden("caption_layout_menu", rig->Render());
}

TEST_P(CaptionGoldenTest, DisabledControlsAvoidanceLetsCaptionsOverlap) {
  LayoutGolden(
      "caption_layout_controls_overlap",
      CaptionLayoutOptions{.avoid_controls = false, .safe_area_percent = 100});
}

TEST_P(CaptionGoldenTest, SafeAreaInsetsCaptionsFromTheViewportEdges) {
  LayoutGolden(
      "caption_layout_safe_area",
      CaptionLayoutOptions{.avoid_controls = true, .safe_area_percent = 80},
      true);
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
