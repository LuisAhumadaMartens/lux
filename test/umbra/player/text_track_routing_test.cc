#include "umbra/player/text_track_routing.h"

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/strings/escaping.h"
#include "fake_subtitle_charset_converter.h"
#include "gtest/gtest.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/stream_info.h"
#include "umbra/observability/category.h"
#include "umbra/observability/log.h"
#include "umbra/player/text_limits.h"
#include "umbra/player/text_track.h"
#include "umbra/text/cea_decoder.h"

namespace umbra::player::internal {
namespace {

class CaptionLogSink final : public observability::Sink {
 public:
  void Write(const observability::LogRecord& record) override {
    records.push_back(record);
  }

  std::vector<observability::LogRecord> records;
};

TextCue Cue(double start, double end) {
  TextCue cue;
  cue.start_time = start;
  cue.end_time = end;
  return cue;
}

std::vector<uint8_t> Box(std::string_view type,
                         const std::vector<uint8_t>& payload) {
  const auto size = static_cast<uint32_t>(payload.size() + 8);
  std::vector<uint8_t> bytes = {
      static_cast<uint8_t>(size >> 24), static_cast<uint8_t>(size >> 16),
      static_cast<uint8_t>(size >> 8),  static_cast<uint8_t>(size),
      static_cast<uint8_t>(type[0]),    static_cast<uint8_t>(type[1]),
      static_cast<uint8_t>(type[2]),    static_cast<uint8_t>(type[3])};
  bytes.insert(bytes.end(), payload.begin(), payload.end());
  return bytes;
}

penumbra::EncodedSample TextSample(std::vector<uint8_t> bytes) {
  penumbra::EncodedSample sample;
  sample.track_id = 1;
  sample.data = penumbra::SharedBytes::Copy(bytes);
  sample.pts.value = 2000;
  sample.pts.time_base = penumbra::Rational::Of(1, 1000);
  sample.duration.value = 1000;
  sample.duration.time_base = penumbra::Rational::Of(1, 1000);
  return sample;
}

}

TEST(CeaCaptionSelectionTest, KeepsCaptionsOffWhenViewerDisablesFallback) {
  TextTrackList tracks;
  CeaCaptionSelection selection(tracks);
  auto fallback =
      std::make_shared<TextTrack>(TextTrackKind::kCaptions, "CC1", "", 4096);
  auto preferred = std::make_shared<TextTrack>(TextTrackKind::kCaptions,
                                               "SERVICE1", "", 4096);
  tracks.Add(fallback);
  tracks.Add(preferred);
  selection.SetPreferences(1, true, true);
  selection.AddCandidate(false, 1, fallback);
  ASSERT_EQ(fallback->mode(), TextTrackMode::kShowing);
  fallback->set_mode(TextTrackMode::kDisabled);
  selection.AddCandidate(true, 1, preferred);
  EXPECT_EQ(fallback->mode(), TextTrackMode::kDisabled);
  EXPECT_EQ(preferred->mode(), TextTrackMode::kDisabled);
}

TEST(CeaCaptionSelectionTest, KeepsTheTrackChosenByTheViewer) {
  TextTrackList tracks;
  CeaCaptionSelection selection(tracks);
  auto chosen = std::make_shared<TextTrack>(TextTrackKind::kSubtitles,
                                            "English", "en", 4096);
  auto preferred = std::make_shared<TextTrack>(TextTrackKind::kCaptions,
                                               "SERVICE1", "", 4096);
  auto fallback =
      std::make_shared<TextTrack>(TextTrackKind::kCaptions, "CC1", "", 4096);
  tracks.Add(chosen);
  tracks.Add(preferred);
  tracks.Add(fallback);
  selection.SetPreferences(1, true, true);
  selection.AddCandidate(false, 1, fallback);
  ASSERT_EQ(fallback->mode(), TextTrackMode::kShowing);
  chosen->set_mode(TextTrackMode::kShowing);
  selection.AddCandidate(true, 1, preferred);
  EXPECT_EQ(chosen->mode(), TextTrackMode::kShowing);
  EXPECT_EQ(preferred->mode(), TextTrackMode::kDisabled);
  EXPECT_EQ(fallback->mode(), TextTrackMode::kDisabled);
}

TEST(CeaCaptionSelectionTest, KeepsFallbackReselectedByTheViewer) {
  TextTrackList tracks;
  CeaCaptionSelection selection(tracks);
  auto fallback =
      std::make_shared<TextTrack>(TextTrackKind::kCaptions, "CC1", "", 4096);
  auto preferred = std::make_shared<TextTrack>(TextTrackKind::kCaptions,
                                               "SERVICE1", "", 4096);
  tracks.Add(fallback);
  tracks.Add(preferred);
  selection.SetPreferences(1, true, true);
  selection.AddCandidate(false, 1, fallback);
  ASSERT_EQ(fallback->mode(), TextTrackMode::kShowing);

  fallback->set_mode(TextTrackMode::kDisabled);
  fallback->set_mode(TextTrackMode::kShowing);
  selection.AddCandidate(true, 1, preferred);
  EXPECT_EQ(fallback->mode(), TextTrackMode::kShowing);
  EXPECT_EQ(preferred->mode(), TextTrackMode::kDisabled);
}

TEST(CeaCaptionSelectionTest, ShowingMetadataDoesNotSuppressCaptions) {
  TextTrackList tracks;
  CeaCaptionSelection selection(tracks);
  auto metadata = std::make_shared<TextTrack>(TextTrackKind::kMetadata,
                                              "Markers", "", 4096);
  auto caption =
      std::make_shared<TextTrack>(TextTrackKind::kCaptions, "CC1", "", 4096);
  tracks.Add(metadata);
  tracks.Add(caption);
  metadata->set_mode(TextTrackMode::kShowing);
  selection.SetPreferences(1, true, true);
  selection.AddCandidate(false, 1, caption);
  EXPECT_EQ(metadata->mode(), TextTrackMode::kShowing);
  EXPECT_EQ(caption->mode(), TextTrackMode::kShowing);
}

TEST(CeaCaptionSelectionTest, SkipsRemovedTracksWhenApplyingPreferences) {
  TextTrackList tracks;
  CeaCaptionSelection selection(tracks);
  auto preferred = std::make_shared<TextTrack>(TextTrackKind::kCaptions,
                                               "SERVICE1", "", 4096);
  auto fallback =
      std::make_shared<TextTrack>(TextTrackKind::kCaptions, "CC1", "", 4096);
  tracks.Add(preferred);
  tracks.Add(fallback);
  selection.SetPreferences(1, true, true);
  selection.AddCandidate(false, 1, fallback);
  selection.AddCandidate(true, 1, preferred);
  ASSERT_EQ(preferred->mode(), TextTrackMode::kShowing);

  ASSERT_TRUE(tracks.Remove(preferred->id()));
  selection.SetPreferences(1, false, true);
  selection.SetPreferences(1, true, true);
  EXPECT_EQ(fallback->mode(), TextTrackMode::kShowing);
  EXPECT_EQ(preferred->mode(), TextTrackMode::kDisabled);
}

TEST(CeaCaptionSelectionTest, NotifiesTrackListWhenLiveSelectionChanges) {
  TextTrackList tracks;
  CeaCaptionSelection selection(tracks);
  auto preferred = std::make_shared<TextTrack>(TextTrackKind::kCaptions,
                                               "SERVICE1", "", 4096);
  auto fallback =
      std::make_shared<TextTrack>(TextTrackKind::kCaptions, "CC1", "", 4096);
  tracks.Add(preferred);
  tracks.Add(fallback);
  selection.SetPreferences(1, true, true);
  selection.AddCandidate(false, 1, fallback);
  selection.AddCandidate(true, 1, preferred);

  int changes = 0;
  const auto listener = tracks.AddChangeListener([&] { ++changes; });
  selection.SetPreferences(1, false, true);
  EXPECT_EQ(changes, 2);
  EXPECT_EQ(fallback->mode(), TextTrackMode::kShowing);
  selection.SetPreferences(1, false, false);
  EXPECT_EQ(changes, 3);
  EXPECT_EQ(fallback->mode(), TextTrackMode::kDisabled);
}

struct ManifestTracks {
  TextTrackList list;
  std::shared_ptr<TextTrack> english = std::make_shared<TextTrack>(
      TextTrackKind::kSubtitles, "English", "en", 4096);
  std::shared_ptr<TextTrack> french = std::make_shared<TextTrack>(
      TextTrackKind::kSubtitles, "French", "fr-CA", 4096);
  std::shared_ptr<TextTrack> forced_french = std::make_shared<TextTrack>(
      TextTrackKind::kSubtitles, "French forced", "fr", 4096);
  std::shared_ptr<TextTrack> forced_english = std::make_shared<TextTrack>(
      TextTrackKind::kSubtitles, "English forced", "en", 4096);

  ManifestTracks() {
    list.Add(english);
    list.Add(french);
    list.Add(forced_french);
    list.Add(forced_english);
  }

  void AddAll(CeaCaptionSelection& selection, bool english_default) const {
    selection.AddManifestCandidate(english, english_default, false);
    selection.AddManifestCandidate(french, false, false);
    selection.AddManifestCandidate(forced_french, false, true);
    selection.AddManifestCandidate(forced_english, false, true);
  }
};

TEST(ManifestCaptionSelectionTest, PreferredLanguageSkipsForcedTracks) {
  ManifestTracks tracks;
  CeaCaptionSelection selection(tracks.list);
  selection.SetPreferences(1, true, true,
                           ManifestTextPreferences{.languages = {"fr", "en"},
                                                   .prefer_language = true});
  tracks.AddAll(selection, true);
  EXPECT_EQ(tracks.french->mode(), TextTrackMode::kShowing);
  EXPECT_EQ(tracks.english->mode(), TextTrackMode::kDisabled);
  EXPECT_EQ(tracks.forced_french->mode(), TextTrackMode::kDisabled);
}

TEST(ManifestCaptionSelectionTest,
     ForcedPolicyPrefersTheLanguageOfAForcedTrack) {
  ManifestTracks tracks;
  CeaCaptionSelection selection(tracks.list);
  selection.SetPreferences(
      1, true, true,
      ManifestTextPreferences{.languages = {"en"}, .prefer_language = false});
  tracks.AddAll(selection, true);
  EXPECT_EQ(tracks.forced_english->mode(), TextTrackMode::kShowing);
  EXPECT_EQ(tracks.forced_french->mode(), TextTrackMode::kDisabled);
  EXPECT_EQ(tracks.english->mode(), TextTrackMode::kDisabled);
}

TEST(ManifestCaptionSelectionTest, ForcedPolicyTakesTheFirstForcedTrack) {
  ManifestTracks tracks;
  CeaCaptionSelection selection(tracks.list);
  selection.SetPreferences(
      1, true, true,
      ManifestTextPreferences{.languages = {"de"}, .prefer_language = false});
  tracks.AddAll(selection, true);
  EXPECT_EQ(tracks.forced_french->mode(), TextTrackMode::kShowing);
  EXPECT_EQ(tracks.forced_english->mode(), TextTrackMode::kDisabled);
}

TEST(ManifestCaptionSelectionTest, FallsBackToTheDefaultTrack) {
  ManifestTracks tracks;
  CeaCaptionSelection selection(tracks.list);
  selection.SetPreferences(
      1, true, true,
      ManifestTextPreferences{.languages = {"de"}, .prefer_language = true});
  tracks.AddAll(selection, true);
  EXPECT_EQ(tracks.english->mode(), TextTrackMode::kShowing);
}

TEST(ManifestCaptionSelectionTest, SelectsNothingWithoutAMatchOrDefault) {
  ManifestTracks tracks;
  CeaCaptionSelection selection(tracks.list);
  selection.SetPreferences(
      1, true, true,
      ManifestTextPreferences{.languages = {"de"}, .prefer_language = true});
  tracks.AddAll(selection, false);
  for (size_t index = 0; index < tracks.list.length(); ++index) {
    EXPECT_EQ(tracks.list.item(index)->mode(), TextTrackMode::kDisabled);
  }
}

TEST(ManifestCaptionSelectionTest, StaysOffUntilCaptionsAreRequested) {
  ManifestTracks tracks;
  CeaCaptionSelection selection(tracks.list);
  selection.SetPreferences(
      1, true, false,
      ManifestTextPreferences{.languages = {"en"}, .prefer_language = true});
  tracks.AddAll(selection, true);
  EXPECT_EQ(tracks.english->mode(), TextTrackMode::kDisabled);
  selection.SetPreferences(
      1, true, true,
      ManifestTextPreferences{.languages = {"en"}, .prefer_language = true});
  EXPECT_EQ(tracks.english->mode(), TextTrackMode::kShowing);
  selection.SetPreferences(
      1, true, false,
      ManifestTextPreferences{.languages = {"en"}, .prefer_language = true});
  EXPECT_EQ(tracks.english->mode(), TextTrackMode::kDisabled);
}

TEST(ManifestCaptionSelectionTest, KeepsTheTrackTheViewerChose) {
  ManifestTracks tracks;
  CeaCaptionSelection selection(tracks.list);
  selection.SetPreferences(
      1, true, true,
      ManifestTextPreferences{.languages = {"en"}, .prefer_language = true});
  selection.AddManifestCandidate(tracks.english, false, false);
  ASSERT_EQ(tracks.english->mode(), TextTrackMode::kShowing);
  tracks.english->set_mode(TextTrackMode::kDisabled);
  tracks.french->set_mode(TextTrackMode::kShowing);
  selection.AddManifestCandidate(tracks.french, true, false);
  EXPECT_EQ(tracks.english->mode(), TextTrackMode::kDisabled);
  EXPECT_EQ(tracks.french->mode(), TextTrackMode::kShowing);
}

TEST(ManifestCaptionSelectionTest, ManifestTrackWinsOverInBandCaptions) {
  ManifestTracks tracks;
  auto cc1 =
      std::make_shared<TextTrack>(TextTrackKind::kCaptions, "CC1", "", 4096);
  tracks.list.Add(cc1);
  CeaCaptionSelection selection(tracks.list);
  selection.SetPreferences(
      1, true, true,
      ManifestTextPreferences{.languages = {"en"}, .prefer_language = true});
  selection.AddCandidate(false, 1, cc1);
  ASSERT_EQ(cc1->mode(), TextTrackMode::kShowing);
  selection.AddManifestCandidate(tracks.english, false, false);
  EXPECT_EQ(tracks.english->mode(), TextTrackMode::kShowing);
  EXPECT_EQ(cc1->mode(), TextTrackMode::kDisabled);
}

TEST(ManifestCaptionSelectionTest, InBandCaptionsServeWhenNoManifestTrackFits) {
  ManifestTracks tracks;
  auto cc1 =
      std::make_shared<TextTrack>(TextTrackKind::kCaptions, "CC1", "", 4096);
  tracks.list.Add(cc1);
  CeaCaptionSelection selection(tracks.list);
  selection.SetPreferences(
      1, true, true,
      ManifestTextPreferences{.languages = {"de"}, .prefer_language = true});
  tracks.AddAll(selection, false);
  selection.AddCandidate(false, 1, cc1);
  EXPECT_EQ(cc1->mode(), TextTrackMode::kShowing);
}

TEST(ManifestCaptionSelectionTest, ClearForgetsTheCandidates) {
  ManifestTracks tracks;
  CeaCaptionSelection selection(tracks.list);
  selection.SetPreferences(
      1, true, true,
      ManifestTextPreferences{.languages = {"en"}, .prefer_language = true});
  selection.AddManifestCandidate(tracks.english, false, false);
  ASSERT_EQ(tracks.english->mode(), TextTrackMode::kShowing);
  selection.Clear();
  EXPECT_EQ(tracks.english->mode(), TextTrackMode::kDisabled);
  selection.SetPreferences(
      1, true, true,
      ManifestTextPreferences{.languages = {"en"}, .prefer_language = true});
  EXPECT_EQ(tracks.english->mode(), TextTrackMode::kDisabled);
}

TEST(TextTrackRoutingTest, SniffsFormatsFromContent) {
  EXPECT_EQ(SniffTextFormat("WEBVTT\n"), TextFormat::kWebVtt);
  EXPECT_EQ(SniffTextFormat("1\n00:00:01,000 --> 00:00:02,000\n"),
            TextFormat::kSubRip);
  EXPECT_EQ(SniffTextFormat("[Script Info]\n"), TextFormat::kAss);
  EXPECT_EQ(SniffTextFormat("<?xml version=\"1.0\"?><tt></tt>"),
            TextFormat::kTtml);
  EXPECT_EQ(SniffTextFormat("not a subtitle"), std::nullopt);
}

TEST(TextTrackRoutingTest, AppliesWebVttStyleBlocksOnlyWhenEnabled) {
  constexpr std::string_view payload =
      "WEBVTT\n\nSTYLE\n::cue(.hot) { color: red; font-weight: bold }\n\n"
      "00:00:01.000 --> 00:00:02.000\n<c.hot>warm</c>\n";
  TextTrack styled(TextTrackKind::kSubtitles, "vtt", "en", 65536);
  ASSERT_TRUE(LoadTextTrackPayload(styled, payload, "windows-1252", true));
  const std::vector<TextCue> styled_cues = styled.cues();
  ASSERT_EQ(styled_cues.size(), 1U);
  const StyledTextRun& styled_run = styled_cues.front().runs.front();
  EXPECT_TRUE(styled_run.has_foreground_color);
  EXPECT_EQ(styled_run.foreground_argb, 0xFFFF0000U);
  EXPECT_TRUE(styled_run.bold);
  TextTrack plain(TextTrackKind::kSubtitles, "vtt", "en", 65536);
  ASSERT_TRUE(LoadTextTrackPayload(
      plain, payload, "windows-1252", true, 0.0, nullptr,
      {.webvtt_style_blocks = false,
       .ttml_max_document_bytes = kDefaultTtmlDocumentBytes,
       .live_limits = nullptr}));
  const std::vector<TextCue> plain_cues = plain.cues();
  ASSERT_EQ(plain_cues.size(), 1U);
  const StyledTextRun& plain_run = plain_cues.front().runs.front();
  EXPECT_FALSE(plain_run.has_foreground_color);
  EXPECT_FALSE(plain_run.bold);
}

TEST(TextTrackRoutingTest, ReportsOutOfSubsetAssPayloadFeatures) {
  constexpr std::string_view styled =
      "[Script Info]\nPlayResX: 384\nPlayResY: 288\n[Events]\n"
      "Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, "
      "Effect, Text\n"
      "Dialogue: 0,0:00:01.00,0:00:02.00,Default,,0,0,0,,{\\b1}Bold\n";
  constexpr std::string_view karaoke =
      "[Script Info]\nPlayResX: 384\nPlayResY: 288\n[Events]\n"
      "Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, "
      "Effect, Text\n"
      "Dialogue: 0,0:00:01.00,0:00:02.00,Default,,0,0,0,,{\\k50}Sing\n";
  TextTrack plain(TextTrackKind::kSubtitles, "ass", "en", 65536);
  TextTrackWarnings plain_warnings;
  ASSERT_TRUE(LoadTextTrackPayload(plain, styled, "windows-1252", true, 0.0,
                                   &plain_warnings));
  EXPECT_FALSE(plain_warnings.out_of_subset);
  TextTrack degraded(TextTrackKind::kSubtitles, "ass", "en", 65536);
  TextTrackWarnings degraded_warnings;
  ASSERT_TRUE(LoadTextTrackPayload(degraded, karaoke, "windows-1252", true, 0.0,
                                   &degraded_warnings));
  EXPECT_TRUE(degraded_warnings.out_of_subset);
  ASSERT_EQ(degraded.cues().size(), 1U);
  EXPECT_EQ(degraded.cues().front().runs.front().text, "Sing");
  TextTrack silent(TextTrackKind::kSubtitles, "ass", "en", 65536);
  EXPECT_TRUE(LoadTextTrackPayload(silent, karaoke, "windows-1252", true));
}

TEST(TextTrackRoutingTest, ReportsOutOfSubsetAssSampleFeatures) {
  constexpr std::string_view header =
      "[Script Info]\nPlayResX: 640\nPlayResY: 360\n[Events]\n"
      "Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, "
      "Effect, Text\n";
  TextTrack track(TextTrackKind::kSubtitles, "ass", "en", 65536);
  penumbra::StreamInfo stream;
  stream.track_id = 1;
  stream.codec_string = "ass";
  stream.codec_config = penumbra::SharedBytes::Copy(std::span<const uint8_t>(
      reinterpret_cast<const uint8_t*>(header.data()), header.size()));
  stream.time_base = penumbra::Rational::Of(1, 1000);
  stream.format = penumbra::TextInfo{};
  const std::string plain = "0,0,Default,,0,0,0,,Plain";
  TextTrackWarnings warnings;
  ASSERT_TRUE(LoadTextTrackSample(
      track, stream, TextSample({plain.begin(), plain.end()}), 0.0, &warnings));
  EXPECT_FALSE(warnings.out_of_subset);
  const std::string transform = "1,0,Default,,0,0,0,,{\\k20}Grow";
  ASSERT_TRUE(LoadTextTrackSample(
      track, stream, TextSample({transform.begin(), transform.end()}), 0.0,
      &warnings));
  EXPECT_TRUE(warnings.out_of_subset);
}

namespace {

TextCue PlacedCue(const text::CaptionSnapshot& snapshot) {
  TextTrack track(TextTrackKind::kCaptions, "", "", 65536);
  track.set_mode(TextTrackMode::kShowing);
  CaptionCueTimeline timeline;
  timeline.Apply(track, snapshot);
  track.Update(snapshot.time + 0.5);
  const std::vector<TextCue> active = track.active_cues();
  EXPECT_EQ(active.size(), 1U);
  return active.empty() ? TextCue{} : active.front();
}

text::CaptionSnapshot Snapshot(bool digital, uint8_t row, uint8_t column) {
  text::CaptionSnapshot snapshot;
  snapshot.digital = digital;
  snapshot.row = row;
  snapshot.column = column;
  snapshot.time = 1.0;
  snapshot.text = "A";
  return snapshot;
}

}

TEST(TextTrackRoutingTest, PlacesAnalogueCaptionsOnTheFifteenRowGrid) {
  const TextCue cue = PlacedCue(Snapshot(false, 3, 8));
  EXPECT_FALSE(cue.snap_to_lines);
  EXPECT_FALSE(cue.line_auto);
  EXPECT_DOUBLE_EQ(cue.line, 20.0);
  EXPECT_DOUBLE_EQ(cue.position, 25.0);
  EXPECT_EQ(cue.line_alignment, "start");
  EXPECT_EQ(cue.position_alignment, "line-left");
  EXPECT_EQ(cue.alignment, "start");
}

TEST(TextTrackRoutingTest, PlacesDigitalAnchorsInTheirScreenGrid) {
  text::CaptionSnapshot absolute = Snapshot(true, 30, 105);
  absolute.anchor_point = 8;
  const TextCue bottom_right = PlacedCue(absolute);
  EXPECT_FALSE(bottom_right.snap_to_lines);
  EXPECT_DOUBLE_EQ(bottom_right.line, 40.0);
  EXPECT_DOUBLE_EQ(bottom_right.position, 50.0);
  EXPECT_EQ(bottom_right.line_alignment, "end");
  EXPECT_EQ(bottom_right.position_alignment, "line-right");
  EXPECT_EQ(bottom_right.alignment, "end");

  text::CaptionSnapshot relative = Snapshot(true, 20, 10);
  relative.relative_positioning = true;
  relative.anchor_point = 4;
  const TextCue centre = PlacedCue(relative);
  EXPECT_DOUBLE_EQ(centre.line, 20.0);
  EXPECT_DOUBLE_EQ(centre.position, 10.0);
  EXPECT_EQ(centre.line_alignment, "center");
  EXPECT_EQ(centre.position_alignment, "center");
  EXPECT_EQ(centre.alignment, "center");
}

TEST(TextTrackRoutingTest, ClampsDigitalAnchorsToTheScreen) {
  text::CaptionSnapshot snapshot = Snapshot(true, 200, 255);
  snapshot.anchor_point = 15;
  const TextCue cue = PlacedCue(snapshot);
  EXPECT_DOUBLE_EQ(cue.line, 100.0);
  EXPECT_DOUBLE_EQ(cue.position, 100.0);
  EXPECT_EQ(cue.line_alignment, "end");
  EXPECT_EQ(cue.position_alignment, "line-right");
}

TEST(TextTrackRoutingTest, CaptionTimelineUpdatesStyledTextAndClosesOnHide) {
  TextTrack track(TextTrackKind::kCaptions, "", "", 65536);
  track.set_mode(TextTrackMode::kShowing);
  CaptionCueTimeline timeline;
  text::CeaDecoder decoder;
  const auto push = [&](std::vector<uint8_t> packet, double time) {
    if (packet.size() % 2 == 0) {
      packet.push_back(0);
    }
    std::vector<uint8_t> data = {
        0xFF, static_cast<uint8_t>((packet.size() + 1) / 2), packet.front()};
    for (size_t i = 1; i < packet.size(); i += 2) {
      data.insert(data.end(), {0xFE, packet[i], packet[i + 1]});
    }
    for (const auto& snapshot : decoder.Push(data, time)) {
      timeline.Apply(track, snapshot);
    }
  };
  push({0x21, 'A'}, 1.0);
  push({0x28, 0x90, 0x12, 0xC5, 0x91, 0x9C, 0x40, 0x03, 'B'}, 2.0);
  push({0x21, 'C'}, 3.0);
  push({0x22, 0x8A, 0x01}, 4.0);

  track.Update(1.5);
  ASSERT_EQ(track.active_cues().size(), 1U);
  EXPECT_EQ(track.active_cues()[0].runs[0].text, "A");
  track.Update(2.5);
  auto active = track.active_cues();
  ASSERT_EQ(active.size(), 1U);
  ASSERT_EQ(active[0].runs.size(), 2U);
  EXPECT_EQ(active[0].runs[0].text, "A");
  EXPECT_EQ(active[0].runs[1].text, "B");
  EXPECT_TRUE(active[0].runs[1].italic);
  EXPECT_TRUE(active[0].runs[1].underline);
  EXPECT_EQ(active[0].runs[1].foreground_argb, 0x8055FF00U);
  track.Update(3.5);
  active = track.active_cues();
  ASSERT_EQ(active.size(), 1U);
  EXPECT_EQ(active[0].runs[1].text, "BC");
  track.Update(4.0);
  EXPECT_TRUE(track.active_cues().empty());
}

TEST(TextTrackRoutingTest,
     CaptionTimelineKeepsWindowsSeparateAndResetsOwnedCues) {
  TextTrack track(TextTrackKind::kCaptions, "", "", 65536);
  track.set_mode(TextTrackMode::kShowing);
  TextCue unrelated = Cue(1.0, 10.0);
  unrelated.id = 0;
  ASSERT_TRUE(track.AddCue(std::move(unrelated)));
  CaptionCueTimeline timeline;
  text::CaptionSnapshot snapshot;
  snapshot.digital = true;
  snapshot.time = 2.0;
  snapshot.text = "A";
  timeline.Apply(track, snapshot);
  snapshot.window = 1;
  snapshot.text = "B";
  timeline.Apply(track, snapshot);
  snapshot.window = 0;
  snapshot.text = "AC";
  timeline.Apply(track, snapshot);
  track.Update(2.5);
  ASSERT_EQ(track.active_cues().size(), 3U);
  snapshot.time = 3.0;
  snapshot.text.clear();
  timeline.Apply(track, snapshot);
  track.Update(3.5);
  ASSERT_EQ(track.active_cues().size(), 2U);
  EXPECT_EQ(track.active_cues().back().runs[0].text, "B");
  timeline.Reset(track);
  ASSERT_EQ(track.cues().size(), 1U);
  EXPECT_EQ(track.cues()[0].id, 0U);
}

TEST(TextTrackRoutingTest, CaptionTimelineInsertsOutOfOrderWithoutOverlap) {
  TextTrack track(TextTrackKind::kCaptions, "", "", 65536);
  track.set_mode(TextTrackMode::kShowing);
  CaptionCueTimeline timeline;
  text::CaptionSnapshot snapshot;
  snapshot.digital = true;
  const auto apply = [&](double time, const std::string& value) {
    snapshot.time = time;
    snapshot.text = value;
    timeline.Apply(track, snapshot);
  };
  apply(2.0, "A");
  apply(4.0, "C");
  apply(5.0, "");
  apply(3.0, "B");
  apply(1.0, "X");
  const auto expect_text = [&](double time, const std::string& value) {
    track.Update(time);
    const auto active = track.active_cues();
    ASSERT_EQ(active.size(), 1U);
    EXPECT_EQ(active[0].runs[0].text, value);
  };
  expect_text(1.5, "X");
  expect_text(2.5, "A");
  expect_text(3.5, "B");
  expect_text(4.5, "C");
  track.Update(5.0);
  EXPECT_TRUE(track.active_cues().empty());
  apply(3.0, "B2");
  expect_text(3.5, "B2");
  track.Update(5.0);
  EXPECT_TRUE(track.active_cues().empty());
}

TEST(TextTrackRoutingTest, CaptionTimelineRetainsEarlierClearBeforeInsertion) {
  TextTrack track(TextTrackKind::kCaptions, "", "", 65536);
  track.set_mode(TextTrackMode::kShowing);
  CaptionCueTimeline timeline;
  text::CaptionSnapshot snapshot;
  snapshot.digital = true;
  snapshot.time = 3.0;
  snapshot.text = "A";
  timeline.Apply(track, snapshot);
  snapshot.time = 2.0;
  snapshot.text.clear();
  timeline.Apply(track, snapshot);
  snapshot.time = 1.0;
  snapshot.text = "B";
  timeline.Apply(track, snapshot);
  track.Update(1.5);
  ASSERT_EQ(track.active_cues().size(), 1U);
  EXPECT_EQ(track.active_cues()[0].runs[0].text, "B");
  track.Update(2.5);
  EXPECT_TRUE(track.active_cues().empty());
  track.Update(3.5);
  ASSERT_EQ(track.active_cues().size(), 1U);
  EXPECT_EQ(track.active_cues()[0].runs[0].text, "A");
}

TEST(TextTrackRoutingTest,
     CaptionTimelinePreservesClearBoundariesAfterPruning) {
  TextTrack track(TextTrackKind::kCaptions, "", "", 65536);
  track.set_mode(TextTrackMode::kShowing);
  CaptionCueTimeline timeline;
  text::CaptionSnapshot snapshot;
  snapshot.digital = true;
  snapshot.time = 1.0;
  snapshot.text = "A";
  timeline.Apply(track, snapshot);
  snapshot.text.clear();
  for (int i = 0; i < 255; ++i) {
    snapshot.time = 2.0 + i;
    timeline.Apply(track, snapshot);
  }
  snapshot.time = 1.5;
  snapshot.text = "B";
  timeline.Apply(track, snapshot);
  track.Update(1.75);
  ASSERT_EQ(track.active_cues().size(), 1U);
  EXPECT_EQ(track.active_cues()[0].runs[0].text, "B");
  track.Update(2.5);
  EXPECT_TRUE(track.active_cues().empty());
}

TEST(TextTrackRoutingTest, CaptionTimelineReportsUpdatesBeforeRetainedHistory) {
  const auto old_level = observability::GetLogLevel();
  const auto old_mask = observability::GetLogCategoryMask();
  auto sink = std::make_shared<CaptionLogSink>();
  observability::SetSink(sink);
  observability::SetLogLevel(observability::Level::kInfo);
  observability::SetLogCategoryMask(observability::kAllCategories);
  TextTrack track(TextTrackKind::kCaptions, "", "", 65536);
  track.set_mode(TextTrackMode::kShowing);
  CaptionCueTimeline timeline;
  text::CaptionSnapshot snapshot;
  snapshot.digital = true;
  for (int i = 1; i <= 4097; ++i) {
    snapshot.time = i;
    timeline.Apply(track, snapshot);
  }
  snapshot.time = 1.5;
  snapshot.text = "old";
  timeline.Apply(track, snapshot);
  snapshot.time = 2.0;
  snapshot.text = "retained";
  timeline.Apply(track, snapshot);
  observability::SetSink(nullptr);
  observability::SetLogLevel(old_level);
  observability::SetLogCategoryMask(old_mask);
  ASSERT_EQ(sink->records.size(), 1U);
  EXPECT_EQ(sink->records[0].message,
            "Caption update precedes retained history");
  track.Update(1.5);
  EXPECT_TRUE(track.active_cues().empty());
  track.Update(2.5);
  ASSERT_EQ(track.active_cues().size(), 1U);
  EXPECT_EQ(track.active_cues()[0].runs[0].text, "retained");
  track.Update(3.5);
  EXPECT_TRUE(track.active_cues().empty());
}

TEST(TextTrackRoutingTest, CaptionTimelineResetAllowsReentrantReset) {
  TextTrack track(TextTrackKind::kCaptions, "", "", 65536);
  track.set_mode(TextTrackMode::kShowing);
  track.Update(1.0);
  CaptionCueTimeline timeline;
  text::CaptionSnapshot snapshot;
  snapshot.digital = true;
  snapshot.time = 1.0;
  snapshot.text = "A";
  timeline.Apply(track, snapshot);
  snapshot.window = 1;
  timeline.Apply(track, snapshot);
  int callbacks = 0;
  auto subscription = track.AddCueChangeListener([&] {
    ++callbacks;
    timeline.Reset(track);
  });
  timeline.Reset(track);
  EXPECT_EQ(callbacks, 1);
  EXPECT_TRUE(track.cues().empty());
}

TEST(TextTrackRoutingTest, CaptionTimelineApplyAllowsReentrantDestruction) {
  for (int scenario = 0; scenario < 3; ++scenario) {
    TextTrack track(TextTrackKind::kCaptions, "", "", 65536);
    track.set_mode(TextTrackMode::kShowing);
    track.Update(1.0);
    auto timeline = std::make_unique<CaptionCueTimeline>();
    text::CaptionSnapshot snapshot;
    snapshot.digital = true;
    snapshot.time = 1.0;
    snapshot.text = "A";
    if (scenario != 0) {
      timeline->Apply(track, snapshot);
    }
    if (scenario == 2) {
      track.Update(2.0);
      snapshot.time = 2.0;
    }
    snapshot.text = "B";
    bool called = false;
    auto subscription = track.AddCueChangeListener([&] {
      if (!called) {
        called = true;
        timeline->Reset(track);
        timeline.reset();
      }
    });
    timeline->Apply(track, snapshot);
    EXPECT_TRUE(called) << scenario;
    EXPECT_EQ(timeline, nullptr) << scenario;
    EXPECT_TRUE(track.cues().empty()) << scenario;
  }
}

TEST(TextTrackRoutingTest, CaptionTimelineLogsCueInsertionFailure) {
  const auto old_level = observability::GetLogLevel();
  const auto old_mask = observability::GetLogCategoryMask();
  auto sink = std::make_shared<CaptionLogSink>();
  observability::SetSink(sink);
  observability::SetLogLevel(observability::Level::kInfo);
  observability::SetLogCategoryMask(observability::kAllCategories);
  TextTrack track(TextTrackKind::kCaptions, "", "", 1);
  CaptionCueTimeline timeline;
  text::CaptionSnapshot snapshot;
  snapshot.digital = true;
  snapshot.time = 1.0;
  snapshot.text = "A";
  timeline.Apply(track, snapshot);
  observability::SetSink(nullptr);
  observability::SetLogLevel(old_level);
  observability::SetLogCategoryMask(old_mask);
  ASSERT_EQ(sink->records.size(), 1U);
  EXPECT_EQ(sink->records[0].level, observability::Level::kWarning);
  EXPECT_EQ(sink->records[0].message,
            "Caption cue allocation or insertion failed");
}

TEST(TextTrackRoutingTest, ParsesTimestampMap) {
  const auto map = ParseWebVttTimestampMap(
      "WEBVTT\nX-TIMESTAMP-MAP=LOCAL:00:00:01.000,MPEGTS:90000\n\n");
  ASSERT_TRUE(map.has_value());
  EXPECT_DOUBLE_EQ(map->local_seconds, 1.0);
  EXPECT_EQ(map->mpegts, 90000U);
}

TEST(TextTrackRoutingTest, MapsWithoutHeaderRelativeToSegment) {
  std::vector<TextCue> cues = {Cue(1.0, 2.0)};
  ASSERT_TRUE(MapWebVttCues(cues, std::nullopt, 10.0));
  EXPECT_DOUBLE_EQ(cues.front().start_time, 11.0);
  EXPECT_DOUBLE_EQ(cues.front().end_time, 12.0);
}

TEST(TextTrackRoutingTest, MappingDropsCuesThatEndBeforeTheyStart) {
  std::vector<TextCue> cues = {Cue(1.0, 2.0), Cue(3.0, 2.5), Cue(4.0, 5.0)};
  ASSERT_TRUE(MapWebVttCues(cues, std::nullopt, 10.0));
  ASSERT_EQ(cues.size(), 2U);
  EXPECT_DOUBLE_EQ(cues[0].start_time, 11.0);
  EXPECT_DOUBLE_EQ(cues[1].start_time, 14.0);
}

TEST(TextTrackRoutingTest, MappingRejectsNonFiniteCueTimes) {
  std::vector<TextCue> cues = {Cue(1.0, std::numeric_limits<double>::max())};
  EXPECT_FALSE(
      MapWebVttCues(cues, std::nullopt, std::numeric_limits<double>::max()));
}

TEST(TextTrackRoutingTest, WebVttTrackKeepsValidCuesBesideMalformedTiming) {
  TextTrack track(TextTrackKind::kSubtitles, "English", "en", 4096);
  const std::string payload =
      "WEBVTT\n\n"
      "00:00:03.000 --> 00:00:02.000\nbackwards\n\n"
      "00:00:04.000 --> 00:00:05.000\nforwards\n\n"
      "00:00:06.000 --> broken\nignored\n\n"
      "00:00:07.000 --> 00:00:08.000\nlast\n";
  ASSERT_TRUE(LoadTextTrackPayload(track, payload, "windows-1252", true));
  const std::vector<TextCue> cues = track.cues();
  ASSERT_EQ(cues.size(), 2U);
  EXPECT_EQ(cues[0].runs.front().text, "forwards");
  EXPECT_EQ(cues[1].runs.front().text, "last");
}

TEST(TextTrackRoutingTest, SubRipPayloadUsesTheSuppliedCharsetConverter) {
  const std::string payload =
      "1\n00:00:01,000 --> 00:00:02,000\n\x82\xa0\x82\xa2\n";
  TextTrack converted(TextTrackKind::kSubtitles, "Japanese", "ja", 4096);
  ASSERT_TRUE(LoadTextTrackPayload(
      converted, payload, "windows-1252", true, 0.0, nullptr, {},
      std::make_shared<const test::HiraganaSubtitleCharsetConverter>()));
  EXPECT_EQ(converted.TextEncoding(), "shift_jis");
  ASSERT_EQ(converted.CueCount(), 1U);
  EXPECT_EQ(converted.CueAt(0)->runs.front().text, "あい");

  TextTrack unconverted(TextTrackKind::kSubtitles, "Japanese", "ja", 4096);
  ASSERT_TRUE(LoadTextTrackPayload(unconverted, payload, "windows-1252", true));
  EXPECT_EQ(unconverted.TextEncoding(), "windows-1252");
}

TEST(TextTrackRoutingTest, RoutesTtmlImageCuesIntoTheBitmapList) {
  TextTrack track(TextTrackKind::kSubtitles, "English", "en", 65536);
  const std::string payload =
      "<tt xmlns='http://www.w3.org/ns/ttml' "
      "xmlns:smpte='http://www.smpte-ra.org/schemas/2052-1/2010/smpte-tt'>"
      "<head><metadata><smpte:image xml:id='i' imageType='PNG' "
      "encoding='Base64'>"
      "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGP4z8DwHwAFAAH/"
      "iZk9HQAAAABJRU5ErkJggg=="
      "</smpte:image></metadata></head><body>"
      "<div begin='1s' end='3s' smpte:backgroundImage='#i'/>"
      "<div><p begin='0s' end='2s'>Caption</p></div></body></tt>";
  ASSERT_TRUE(LoadTextTrackPayload(track, payload, "windows-1252", true));
  ASSERT_EQ(track.cues().size(), 1U);
  const std::vector<BitmapCue> bitmaps = track.bitmap_cues();
  ASSERT_EQ(bitmaps.size(), 1U);
  EXPECT_EQ(bitmaps.front().width, 1U);
  EXPECT_EQ(bitmaps.front().height, 1U);
  EXPECT_DOUBLE_EQ(bitmaps.front().start_time, 1.0);
  EXPECT_TRUE(bitmaps.front().has_region);
}

TEST(TextTrackRoutingTest, MapsTimestampAcrossPtsRollover) {
  constexpr std::uint64_t kModulus = std::uint64_t{1} << 33;
  const double segment_start = static_cast<double>(kModulus - 45000) / 90000.0;
  std::vector<TextCue> cues = {Cue(0.0, 1.0)};
  ASSERT_TRUE(MapWebVttCues(
      cues, WebVttTimestampMap{.local_seconds = 0.0, .mpegts = 45000},
      segment_start));
  EXPECT_NEAR(cues.front().start_time,
              static_cast<double>(kModulus + 45000) / 90000.0, 0.00001);
}

TEST(TextTrackRoutingTest, RoutesPayloadBySignatureInsteadOfFileExtension) {
  TextTrack track(TextTrackKind::kSubtitles, "English", "en", 4096);
  const std::string payload = "1\n00:00:01,000 --> 00:00:02,000\nA subtitle\n";
  ASSERT_TRUE(LoadTextTrackPayload(track, payload, "windows-1252", true));
  ASSERT_EQ(track.cues().size(), 1U);
  EXPECT_EQ(track.cues().front().runs.front().text, "A subtitle");
}

TEST(TextTrackRoutingTest, RoutesWebVttAndAppliesItsTimestampMap) {
  TextTrack track(TextTrackKind::kSubtitles, "English", "en", 4096);
  const std::string payload =
      "WEBVTT\nX-TIMESTAMP-MAP=LOCAL:00:00:01.000,MPEGTS:90000\n\n"
      "00:00:02.000 --> 00:00:03.000\nA subtitle\n";
  ASSERT_TRUE(LoadTextTrackPayload(track, payload, "windows-1252", true));
  ASSERT_EQ(track.cues().size(), 1U);
  EXPECT_DOUBLE_EQ(track.cues().front().start_time, 2.0);
  EXPECT_DOUBLE_EQ(track.cues().front().end_time, 3.0);
}

TEST(TextTrackRoutingTest, RoutesTx3gSampleToTimedCue) {
  TextTrack track(TextTrackKind::kSubtitles, "tx3g", "en", 4096);
  penumbra::StreamInfo stream;
  stream.track_id = 1;
  stream.codec_string = "tx3g";
  stream.time_base = penumbra::Rational::Of(1, 1000);
  stream.format = penumbra::TextInfo{};
  ASSERT_TRUE(LoadTextTrackSample(track, stream,
                                  TextSample({0, 4, 't', 'e', 's', 't'})));
  ASSERT_EQ(track.cues().size(), 1U);
  EXPECT_DOUBLE_EQ(track.cues().front().start_time, 2.0);
  EXPECT_DOUBLE_EQ(track.cues().front().end_time, 3.0);
  EXPECT_EQ(track.cues().front().runs.front().text, "test");
}

TEST(TextTrackRoutingTest, KeepsSimultaneousWebVttCuesAndNoneTwice) {
  TextTrack track(TextTrackKind::kSubtitles, "webvtt", "en", 4096);
  penumbra::StreamInfo stream;
  stream.track_id = 1;
  stream.codec_string = "webvtt";
  stream.time_base = penumbra::Rational::Of(1, 1000);
  stream.format = penumbra::TextInfo{};
  const auto first =
      TextSample({'\n', '\n', '<', 'i', '>', 'a', '<', '/', 'i', '>'});
  const auto second = TextSample({'\n', '\n', 'b'});

  ASSERT_TRUE(LoadTextTrackSample(track, stream, first));
  ASSERT_TRUE(LoadTextTrackSample(track, stream, second));
  ASSERT_TRUE(LoadTextTrackSample(track, stream, first));

  ASSERT_EQ(track.cues().size(), 2U);
  EXPECT_EQ(track.cues().back().runs.front().text, "b");
  EXPECT_EQ(track.cues().front().runs.front().text, "a");
  EXPECT_TRUE(track.cues().front().runs.front().italic);
  EXPECT_DOUBLE_EQ(track.cues().front().start_time, 2.0);
  EXPECT_DOUBLE_EQ(track.cues().front().end_time, 3.0);
}

TEST(TextTrackRoutingTest, DescribesContainerTextTracks) {
  struct Case {
    const char* codec_string;
    const char* label;
    TextTrackKind kind;
  };
  for (const Case& item : {Case{.codec_string = "srt",
                                .label = "srt",
                                .kind = TextTrackKind::kSubtitles},
                           Case{.codec_string = "webvtt",
                                .label = "webvtt",
                                .kind = TextTrackKind::kSubtitles},
                           Case{.codec_string = "webvtt/captions",
                                .label = "webvtt",
                                .kind = TextTrackKind::kCaptions},
                           Case{.codec_string = "webvtt/descriptions",
                                .label = "webvtt",
                                .kind = TextTrackKind::kDescriptions},
                           Case{.codec_string = "webvtt/metadata",
                                .label = "webvtt",
                                .kind = TextTrackKind::kMetadata},
                           Case{.codec_string = "",
                                .label = "Subtitles",
                                .kind = TextTrackKind::kSubtitles}}) {
    SCOPED_TRACE(item.codec_string);
    penumbra::StreamInfo stream;
    stream.codec_string = item.codec_string;
    stream.language = "cat";

    const TextTrackMetadata metadata = MetadataForContainerTextTrack(stream);

    EXPECT_EQ(metadata.label, item.label);
    EXPECT_EQ(metadata.kind, item.kind);
    EXPECT_EQ(metadata.language, "cat");
  }
}

TEST(TextTrackRoutingTest, RoutesSubRipSamplesAndKeepsOneCueOnReplay) {
  TextTrack track(TextTrackKind::kSubtitles, "srt", "en", 4096);
  penumbra::StreamInfo stream;
  stream.track_id = 1;
  stream.codec_string = "srt";
  stream.time_base = penumbra::Rational::Of(1, 1000);
  stream.format = penumbra::TextInfo{};
  const auto first = TextSample({'o', 'n', 'e'});
  auto later = first;
  later.pts.value = 2500;
  const auto simultaneous = TextSample({'t', 'w', 'o'});

  ASSERT_TRUE(LoadTextTrackSample(track, stream, first));
  ASSERT_TRUE(LoadTextTrackSample(track, stream, later));
  ASSERT_TRUE(LoadTextTrackSample(track, stream, simultaneous));
  const auto before_replay = track.cues();
  ASSERT_EQ(before_replay.size(), 3U);
  track.Update(2.75);
  track.Update(2.0);
  ASSERT_TRUE(LoadTextTrackSample(track, stream, first));
  const auto after_replay = track.cues();
  ASSERT_EQ(after_replay.size(), before_replay.size());
  for (size_t index = 0; index < before_replay.size(); ++index) {
    EXPECT_EQ(after_replay[index].id, before_replay[index].id);
  }
}

TEST(TextTrackRoutingTest, SubRipReplayPreservesMatchingAppCue) {
  TextTrack track(TextTrackKind::kSubtitles, "srt", "en", 4096);
  penumbra::StreamInfo stream;
  stream.track_id = 1;
  stream.codec_string = "srt";
  stream.time_base = penumbra::Rational::Of(1, 1000);
  stream.format = penumbra::TextInfo{};
  const auto sample = TextSample({'o', 'n', 'e'});

  TextCue app_cue;
  app_cue.start_time = 2.0;
  app_cue.end_time = 3.0;
  StyledTextRun run;
  run.text = "one";
  run.bold = true;
  app_cue.runs.push_back(std::move(run));
  ASSERT_TRUE(track.AddCue(std::move(app_cue)));

  ASSERT_TRUE(LoadTextTrackSample(track, stream, sample));
  ASSERT_TRUE(LoadTextTrackSample(track, stream, sample));
  const auto cues = track.cues();
  ASSERT_EQ(cues.size(), 2U);
  ASSERT_EQ(cues.front().runs.size(), 1U);
  ASSERT_EQ(cues.back().runs.size(), 1U);
  EXPECT_TRUE(cues.front().runs.front().bold);
  EXPECT_FALSE(cues.back().runs.front().bold);

  track.RemoveCue(cues.back().id);
  ASSERT_TRUE(LoadTextTrackSample(track, stream, sample));
  EXPECT_EQ(track.cues().size(), 2U);
}

TEST(TextTrackRoutingTest, RoutesWvttSampleToTimedCue) {
  TextTrack track(TextTrackKind::kSubtitles, "wvtt", "en", 4096);
  penumbra::StreamInfo stream;
  stream.track_id = 1;
  stream.codec_string = "wvtt";
  stream.time_base = penumbra::Rational::Of(1, 1000);
  stream.format = penumbra::TextInfo{};
  const std::vector<uint8_t> payload =
      Box("vttc", Box("payl", {'w', 'v', 't', 't'}));
  ASSERT_TRUE(LoadTextTrackSample(track, stream, TextSample(payload)));
  ASSERT_EQ(track.cues().size(), 1U);
  EXPECT_DOUBLE_EQ(track.cues().front().start_time, 2.0);
  EXPECT_DOUBLE_EQ(track.cues().front().end_time, 3.0);
  EXPECT_EQ(track.cues().front().runs.front().text, "wvtt");
}

namespace {

std::vector<uint8_t> WvttCueSample(
    std::initializer_list<std::string_view> texts) {
  std::vector<uint8_t> bytes;
  for (const std::string_view text : texts) {
    const std::vector<uint8_t> box = Box(
        "vttc", Box("payl", std::vector<uint8_t>(text.begin(), text.end())));
    bytes.insert(bytes.end(), box.begin(), box.end());
  }
  return bytes;
}

std::vector<std::string> CueTexts(const TextTrack& track) {
  std::vector<std::string> texts;
  for (const TextCue& cue : track.cues()) {
    texts.push_back(cue.runs.front().text);
  }
  return texts;
}

}

TEST(TextTrackRoutingTest, KeepsEveryCueOfAWvttSampleInBoxOrder) {
  TextTrack track(TextTrackKind::kSubtitles, "wvtt", "en", 65536);
  penumbra::StreamInfo stream;
  stream.codec_string = "wvtt";
  const penumbra::EncodedSample sample = TextSample(
      WvttCueSample({"first", "second", "third", "fourth", "second"}));
  const std::vector<std::string> expected = {"first", "second", "third",
                                             "fourth", "second"};
  ASSERT_TRUE(LoadTextTrackSample(track, stream, sample));
  EXPECT_EQ(CueTexts(track), expected);
  ASSERT_TRUE(LoadTextTrackSample(track, stream, sample));
  EXPECT_EQ(CueTexts(track), expected);
}

TEST(TextTrackRoutingTest, KeepsEveryCueOfADashWvttSampleInBoxOrder) {
  TextTrack track(TextTrackKind::kSubtitles, "wvtt", "en", 65536);
  const std::vector<penumbra::EncodedSample> samples = {TextSample(
      WvttCueSample({"first", "second", "third", "fourth", "second"}))};
  const std::vector<std::string> expected = {"first", "second", "third",
                                             "fourth", "second"};
  DashTextTiming timing;
  timing.timeline.media_origin = penumbra::MediaTime::FromSeconds(0.0);
  timing.timeline.presentation_origin = penumbra::MediaTime::FromSeconds(0.0);
  LoadDashWvttSamples(track, samples, timing);
  EXPECT_EQ(CueTexts(track), expected);
  LoadDashWvttSamples(track, samples, timing);
  EXPECT_EQ(CueTexts(track), expected);
}

TEST(TextTrackRoutingTest, BoundsTtmlDocumentsOnEveryPath) {
  const std::string payload =
      "<tt xmlns='http://www.w3.org/ns/ttml'><body><div>"
      "<p begin='0.25s' end='0.75s'>caption</p></div></body></tt>";
  const TextParseOptions narrow{.webvtt_style_blocks = true,
                                .ttml_max_document_bytes = payload.size() - 1,
                                .live_limits = nullptr};
  const TextParseOptions exact{.webvtt_style_blocks = true,
                               .ttml_max_document_bytes = payload.size(),
                               .live_limits = nullptr};
  penumbra::StreamInfo stream;
  stream.track_id = 1;
  stream.codec_string = "stpp";
  const std::vector<uint8_t> bytes(payload.begin(), payload.end());
  const penumbra::EncodedSample sample = TextSample(bytes);
  DashTextTiming timing;
  timing.timeline.media_origin = penumbra::MediaTime::FromSeconds(0.0);
  timing.timeline.presentation_origin = penumbra::MediaTime::FromSeconds(0.0);
  TextTrack refused(TextTrackKind::kSubtitles, "ttml", "en", 65536);
  EXPECT_FALSE(LoadTextTrackPayload(refused, payload, "windows-1252", true, 0.0,
                                    nullptr, narrow));
  EXPECT_FALSE(LoadTextSegmentPayload(refused, payload, "windows-1252", true,
                                      {}, nullptr, narrow));
  EXPECT_FALSE(
      LoadTextTrackSample(refused, stream, sample, 0.0, nullptr, narrow));
  EXPECT_FALSE(LoadDashStppSample(refused, sample, sample.pts, timing, narrow));
  EXPECT_TRUE(refused.cues().empty());
  TextTrack whole(TextTrackKind::kSubtitles, "ttml", "en", 65536);
  EXPECT_TRUE(LoadTextTrackPayload(whole, payload, "windows-1252", true, 0.0,
                                   nullptr, exact));
  TextTrack segment(TextTrackKind::kSubtitles, "ttml", "en", 65536);
  EXPECT_TRUE(LoadTextSegmentPayload(segment, payload, "windows-1252", true, {},
                                     nullptr, exact));
  TextTrack inband(TextTrackKind::kSubtitles, "stpp", "en", 65536);
  EXPECT_TRUE(LoadTextTrackSample(inband, stream, sample, 0.0, nullptr, exact));
  TextTrack dash(TextTrackKind::kSubtitles, "stpp", "en", 65536);
  EXPECT_TRUE(LoadDashStppSample(dash, sample, sample.pts, timing, exact));
}

TEST(TextTrackRoutingTest, ReadsTheWebVttCueLimitAtEveryParse) {
  const auto limits = std::make_shared<TextLiveLimits>();
  const TextParseOptions parse{
      .webvtt_style_blocks = true,
      .ttml_max_document_bytes = kDefaultTtmlDocumentBytes,
      .live_limits = limits};
  const std::string oversize(2000, 'a');
  const std::string payload = "WEBVTT\n\n00:00:01.000 --> 00:00:02.000\n" +
                              oversize +
                              "\n\n00:00:03.000 --> 00:00:04.000\nshort\n";
  const std::string block = "\n\n" + oversize;
  penumbra::StreamInfo matroska;
  matroska.track_id = 1;
  matroska.codec_string = "webvtt";
  matroska.codec_config = penumbra::SharedBytes::Copy(
      std::vector<uint8_t>(1500, static_cast<uint8_t>('h')));
  penumbra::StreamInfo wvtt;
  wvtt.track_id = 1;
  wvtt.codec_string = "wvtt";
  const penumbra::EncodedSample block_sample =
      TextSample({block.begin(), block.end()});
  const penumbra::EncodedSample box_sample =
      TextSample(WvttCueSample({oversize}));
  const std::vector<penumbra::EncodedSample> box_samples = {box_sample};
  DashTextTiming timing;
  timing.timeline.media_origin = penumbra::MediaTime::FromSeconds(0.0);
  timing.timeline.presentation_origin = penumbra::MediaTime::FromSeconds(0.0);
  const auto load = [&](std::size_t limit) {
    limits->webvtt_max_cue_text_bytes.store(limit);
    std::vector<std::size_t> counts;
    TextTrack whole(TextTrackKind::kSubtitles, "vtt", "en", 65536);
    EXPECT_TRUE(LoadTextTrackPayload(whole, payload, "windows-1252", true, 0.0,
                                     nullptr, parse));
    counts.push_back(whole.cues().size());
    TextTrack segment(TextTrackKind::kSubtitles, "vtt", "en", 65536);
    EXPECT_TRUE(LoadTextSegmentPayload(segment, payload, "windows-1252", true,
                                       {}, nullptr, parse));
    counts.push_back(segment.cues().size());
    TextTrack inband(TextTrackKind::kSubtitles, "webvtt", "en", 65536);
    static_cast<void>(LoadTextTrackSample(inband, matroska, block_sample, 0.0,
                                          nullptr, parse));
    counts.push_back(inband.cues().size());
    TextTrack boxed(TextTrackKind::kSubtitles, "wvtt", "en", 65536);
    static_cast<void>(
        LoadTextTrackSample(boxed, wvtt, box_sample, 0.0, nullptr, parse));
    counts.push_back(boxed.cues().size());
    TextTrack dash(TextTrackKind::kSubtitles, "wvtt", "en", 65536);
    LoadDashWvttSamples(dash, box_samples, timing, parse);
    counts.push_back(dash.cues().size());
    return counts;
  };
  EXPECT_EQ(load(1024), (std::vector<std::size_t>{1, 1, 0, 0, 0}));
  EXPECT_EQ(load(4096), (std::vector<std::size_t>{2, 2, 1, 1, 1}));
}

TEST(TextTrackRoutingTest, LoweringABudgetDropsOnlyPlayedCues) {
  TextTrack track(TextTrackKind::kSubtitles, "vtt", "en", 65536);
  for (const uint64_t id : {1U, 2U, 3U}) {
    TextCue cue;
    cue.id = id;
    cue.start_time = static_cast<double>(id);
    cue.end_time = static_cast<double>(id) + 1.0;
    cue.runs.push_back({});
    cue.runs.back().text = std::string(1000, 'a');
    ASSERT_TRUE(track.AddCue(std::move(cue)));
  }
  track.Update(2.5);
  TextTrackBudget::Set(track, 1);
  ASSERT_EQ(track.cues().size(), 2U);
  EXPECT_EQ(track.cues().front().id, 2U);
  EXPECT_EQ(track.MemoryBudgetBytes(), 1U);
  TextCue refused;
  refused.id = 4;
  refused.start_time = 5.0;
  refused.end_time = 6.0;
  EXPECT_FALSE(track.AddCue(refused));
  EXPECT_EQ(track.cues().size(), 2U);
  track.Update(3.5);
  ASSERT_EQ(track.CueCount(), 1U);
  EXPECT_EQ(track.CueAt(0)->id, 3U);
  track.Update(4.0);
  EXPECT_EQ(track.CueCount(), 0U);
}

TEST(TextTrackRoutingTest, SharesActiveBitmapCuesWithoutCopyingPixels) {
  TextTrack track(TextTrackKind::kSubtitles, "bitmaps", "en", 4096);
  for (const uint64_t id : {1U, 2U}) {
    BitmapCue bitmap;
    bitmap.id = id;
    bitmap.start_time = id == 1 ? 0.0 : 5.0;
    bitmap.end_time = id == 1 ? 2.0 : 6.0;
    bitmap.width = 1;
    bitmap.height = 1;
    bitmap.rgba = {1, 2, 3, 255};
    ASSERT_TRUE(track.AddBitmapCue(std::move(bitmap)));
  }
  EXPECT_TRUE(track.ActiveBitmapCues(-0.5).empty());
  const auto first = track.ActiveBitmapCues(1.0);
  ASSERT_EQ(first.size(), 1U);
  EXPECT_EQ(first.front()->id, 1U);
  EXPECT_EQ(track.ActiveBitmapCues(1.0).front().get(), first.front().get());
  EXPECT_TRUE(track.ActiveBitmapCues(2.0).empty());
  ASSERT_EQ(track.ActiveBitmapCues(5.5).size(), 1U);
  track.RemoveCue(1);
  EXPECT_EQ(first.front()->rgba.size(), 4U);
  EXPECT_TRUE(track.ActiveBitmapCues(1.0).empty());
  EXPECT_EQ(track.bitmap_cues().size(), 1U);
}

TEST(TextTrackRoutingTest, RoutesStppDocumentsWithUniqueCueIds) {
  TextTrack track(TextTrackKind::kSubtitles, "stpp", "en", 4096);
  BitmapCue bitmap;
  bitmap.id = 1;
  bitmap.width = 1;
  bitmap.height = 1;
  bitmap.rgba = {0, 0, 0, 255};
  ASSERT_TRUE(track.AddBitmapCue(std::move(bitmap)));
  penumbra::StreamInfo stream;
  stream.track_id = 1;
  stream.codec_string = "stpp";
  stream.time_base = penumbra::Rational::Of(1, 1000);
  stream.format = penumbra::TextInfo{};
  const std::string payload =
      "<tt><body><div><p begin=\"0.25s\" end=\"0.75s\">caption</p>"
      "</div></body></tt>";
  const std::vector<uint8_t> bytes(payload.begin(), payload.end());
  auto first = TextSample(bytes);
  auto second = TextSample(bytes);
  first.duration = {};
  second.pts.value = 4000;
  ASSERT_TRUE(LoadTextTrackSample(track, stream, first, 10.0));
  ASSERT_TRUE(LoadTextTrackSample(track, stream, second, 12.0));
  ASSERT_EQ(track.cues().size(), 2U);
  EXPECT_NE(track.cues()[0].id, 1U);
  EXPECT_NE(track.cues()[1].id, 1U);
  EXPECT_NE(track.cues()[0].id, track.cues()[1].id);
  EXPECT_DOUBLE_EQ(track.cues()[0].start_time, 12.25);
  EXPECT_DOUBLE_EQ(track.cues()[0].end_time, 12.75);
  EXPECT_DOUBLE_EQ(track.cues()[1].start_time, 16.25);
  EXPECT_DOUBLE_EQ(track.cues()[1].end_time, 16.75);
  const uint64_t first_id = track.cues()[0].id;
  const uint64_t second_id = track.cues()[1].id;
  track.RemoveCue(first_id);
  track.RemoveCue(second_id);
  ASSERT_TRUE(LoadTextTrackSample(track, stream, first, 20.0));
  ASSERT_EQ(track.cues().size(), 1U);
  EXPECT_NE(track.cues()[0].id, first_id);
  EXPECT_NE(track.cues()[0].id, second_id);
  EXPECT_DOUBLE_EQ(track.cues()[0].start_time, 22.25);
  TextTrack inband(TextTrackKind::kSubtitles, "stpp", "en", 4096);
  ASSERT_TRUE(LoadTextTrackSample(inband, stream, first));
  ASSERT_EQ(inband.cues().size(), 1U);
  EXPECT_DOUBLE_EQ(inband.cues()[0].start_time, 2.25);
}

TEST(TextTrackRoutingTest, RejectsUnknownOrNegativeStppPresentationTime) {
  TextTrack track(TextTrackKind::kSubtitles, "stpp", "en", 4096);
  penumbra::StreamInfo stream;
  stream.codec_string = "stpp";
  const std::string payload =
      "<tt><body><p begin='2s' end='3s'>caption</p></body></tt>";
  auto sample =
      TextSample(std::vector<uint8_t>(payload.begin(), payload.end()));
  sample.pts = {};
  EXPECT_FALSE(LoadTextTrackSample(track, stream, sample));
  EXPECT_TRUE(track.cues().empty());
  sample.pts.value = -1000;
  sample.pts.time_base = penumbra::Rational::Of(1, 1000);
  EXPECT_FALSE(LoadTextTrackSample(track, stream, sample));
  EXPECT_TRUE(track.cues().empty());
}

TEST(TextTrackRoutingTest, RoutesStppEmbeddedImagesWithUniqueCueIds) {
  TextTrack track(TextTrackKind::kSubtitles, "stpp", "en", 65536);
  BitmapCue existing;
  existing.id = 1;
  existing.width = 1;
  existing.height = 1;
  existing.rgba = {0, 0, 0, 255};
  ASSERT_TRUE(track.AddBitmapCue(std::move(existing)));
  penumbra::StreamInfo stream;
  stream.track_id = 1;
  stream.codec_string = "stpp";
  stream.time_base = penumbra::Rational::Of(1, 1000);
  stream.format = penumbra::TextInfo{};
  const std::string payload =
      "<tt xmlns='http://www.w3.org/ns/ttml' "
      "xmlns:smpte='http://www.smpte-ra.org/schemas/2052-1/2010/smpte-tt'>"
      "<head><metadata><smpte:image xml:id='i' imageType='PNG' "
      "encoding='Base64'>"
      "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGP4z8DwHwAFAAH/"
      "iZk9HQAAAABJRU5ErkJggg=="
      "</smpte:image></metadata></head><body>"
      "<div begin='0.25s' end='0.75s' smpte:backgroundImage='#i'/>"
      "</body></tt>";
  const std::vector<uint8_t> bytes(payload.begin(), payload.end());
  auto first = TextSample(bytes);
  auto second = TextSample(bytes);
  first.duration = {};
  second.pts.value = 4000;
  ASSERT_TRUE(LoadTextTrackSample(track, stream, first, 10.0));
  ASSERT_TRUE(LoadTextTrackSample(track, stream, second, 12.0));
  ASSERT_EQ(track.bitmap_cues().size(), 3U);
  EXPECT_NE(track.bitmap_cues()[1].id, 1U);
  EXPECT_NE(track.bitmap_cues()[2].id, 1U);
  EXPECT_NE(track.bitmap_cues()[1].id, track.bitmap_cues()[2].id);
  EXPECT_DOUBLE_EQ(track.bitmap_cues()[1].start_time, 12.25);
  EXPECT_DOUBLE_EQ(track.bitmap_cues()[1].end_time, 12.75);
  EXPECT_DOUBLE_EQ(track.bitmap_cues()[2].start_time, 16.25);
  EXPECT_DOUBLE_EQ(track.bitmap_cues()[2].end_time, 16.75);
}

TEST(TextTrackRoutingTest, RoutesDashStppEmbeddedImagesWithCompositionTiming) {
  TextTrack track(TextTrackKind::kSubtitles, "stpp", "en", 65536);
  const std::string payload =
      "<tt xmlns='http://www.w3.org/ns/ttml' "
      "xmlns:smpte='http://www.smpte-ra.org/schemas/2052-1/2010/smpte-tt'>"
      "<head><metadata><smpte:image xml:id='i' imageType='PNG' "
      "encoding='Base64'>"
      "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGP4z8DwHwAFAAH/"
      "iZk9HQAAAABJRU5ErkJggg=="
      "</smpte:image></metadata></head><body>"
      "<div begin='1.5s' end='5s' smpte:backgroundImage='#i'/>"
      "</body></tt>";
  penumbra::EncodedSample sample =
      TextSample(std::vector<uint8_t>(payload.begin(), payload.end()));
  sample.pts = penumbra::Timestamp{.value = 12'000'000,
                                   .time_base = penumbra::kMicrosecondTimeBase};
  sample.duration = penumbra::Timestamp{
      .value = 2'000'000, .time_base = penumbra::kMicrosecondTimeBase};
  const penumbra::Timestamp composition_pts{
      .value = 2'000'000, .time_base = penumbra::kMicrosecondTimeBase};
  DashTextTiming timing;
  timing.timeline.media_origin = penumbra::MediaTime::FromSeconds(10.0);
  timing.timeline.presentation_origin = penumbra::MediaTime::FromSeconds(100.0);
  ASSERT_TRUE(LoadDashStppSample(track, sample, composition_pts, timing));
  ASSERT_EQ(track.bitmap_cues().size(), 1U);
  EXPECT_EQ(track.bitmap_cues().front().width, 1U);
  EXPECT_EQ(track.bitmap_cues().front().height, 1U);
  EXPECT_DOUBLE_EQ(track.bitmap_cues().front().start_time, 102.0);
  EXPECT_DOUBLE_EQ(track.bitmap_cues().front().end_time, 104.0);
}

namespace {

constexpr std::string_view kOnePixelPng =
    "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGP4z8DwHwAFAAH/"
    "iZk9HQAAAABJRU5ErkJggg==";
constexpr std::string_view kSixteenPixelPng =
    "iVBORw0KGgoAAAANSUhEUgAAABAAAAAEAQMAAAC9ei2vAAAABlBMVEUKFB7I0tyCjXXdAAAACk"
    "lEQVR42mMIDWVcxcC01fiXDwAAAApJREFUejVzgzYAE6EDXD/oTCgAAAAASUVORK5CYII=";

std::vector<uint8_t> ImageProfileSample() {
  const std::string document =
      "<tt xmlns='http://www.w3.org/ns/ttml' "
      "xmlns:smpte='http://www.smpte-ra.org/schemas/2052-1/2010/smpte-tt'>"
      "<body>"
      "<div begin='10s' end='11s' "
      "smpte:backgroundImage='urn:mpeg:14496-30:subs:2'/>"
      "<div begin='11s' end='12s' "
      "smpte:backgroundImage='urn:mpeg:14496-30:subs:1'/>"
      "<div begin='12s' end='13s' "
      "smpte:backgroundImage='urn:mpeg:14496-30:subs:3'/>"
      "<div><p begin='10s' end='11s'>caption</p></div></body></tt>";
  std::vector<uint8_t> bytes(document.begin(), document.end());
  for (const std::string_view encoded : {kOnePixelPng, kSixteenPixelPng}) {
    std::string image;
    EXPECT_TRUE(absl::Base64Unescape(encoded, &image));
    bytes.insert(bytes.end(), image.begin(), image.end());
  }
  return bytes;
}

void ExpectImageProfileCues(const TextTrack& track, double first_start) {
  ASSERT_EQ(track.cues().size(), 1U);
  EXPECT_EQ(track.cues().front().runs.front().text, "caption");
  const std::vector<BitmapCue> bitmaps = track.bitmap_cues();
  ASSERT_EQ(bitmaps.size(), 2U);
  EXPECT_EQ(bitmaps.front().width, 16U);
  EXPECT_DOUBLE_EQ(bitmaps.front().start_time, first_start);
  EXPECT_EQ(bitmaps.back().width, 1U);
  EXPECT_DOUBLE_EQ(bitmaps.back().start_time, first_start + 1.0);
}

}

TEST(TextTrackRoutingTest, DrawsTheImagesCarriedAsStppSubsamples) {
  TextTrack track(TextTrackKind::kSubtitles, "stpp", "en", 65536);
  penumbra::StreamInfo stream;
  stream.track_id = 1;
  stream.codec_string = "stpp";
  stream.format = penumbra::TextInfo{};
  penumbra::EncodedSample sample = TextSample(ImageProfileSample());
  sample.pts = penumbra::Timestamp{.value = 0,
                                   .time_base = penumbra::kMicrosecondTimeBase};
  ASSERT_TRUE(LoadTextTrackSample(track, stream, sample, 0.0, nullptr));
  ExpectImageProfileCues(track, 10.0);
}

TEST(TextTrackRoutingTest, DrawsTheImagesCarriedAsDashStppSubsamples) {
  TextTrack track(TextTrackKind::kSubtitles, "stpp", "en", 65536);
  penumbra::EncodedSample sample = TextSample(ImageProfileSample());
  sample.pts = penumbra::Timestamp{.value = 10'000'000,
                                   .time_base = penumbra::kMicrosecondTimeBase};
  sample.duration = penumbra::Timestamp{
      .value = 4'000'000, .time_base = penumbra::kMicrosecondTimeBase};
  DashTextTiming timing;
  timing.timeline.media_origin = penumbra::MediaTime::FromSeconds(10.0);
  timing.timeline.presentation_origin = penumbra::MediaTime::FromSeconds(100.0);
  ASSERT_TRUE(LoadDashStppSample(track, sample, sample.pts, timing));
  ExpectImageProfileCues(track, 100.0);
}

TEST(TextTrackRoutingTest, ARepeatedDashStppCueAppearsOnce) {
  TextTrack track(TextTrackKind::kSubtitles, "stpp", "en", 65536);
  const std::string payload =
      "<tt xmlns='http://www.w3.org/ns/ttml'><body><div>"
      "<p begin='10s' end='11s'>again</p></div></body></tt>";
  const std::string later =
      "<tt xmlns='http://www.w3.org/ns/ttml'><body><div>"
      "<p begin='10s' end='11s'>again</p><p begin='11s' end='12s'>after</p>"
      "</div></body></tt>";
  DashTextTiming timing;
  timing.timeline.media_origin = penumbra::MediaTime::FromSeconds(10.0);
  timing.timeline.presentation_origin = penumbra::MediaTime::FromSeconds(0.0);
  for (const std::string* document : {&payload, &later}) {
    penumbra::EncodedSample sample =
        TextSample(std::vector<uint8_t>(document->begin(), document->end()));
    sample.pts = penumbra::Timestamp{
        .value = 10'000'000, .time_base = penumbra::kMicrosecondTimeBase};
    sample.duration = penumbra::Timestamp{
        .value = 4'000'000, .time_base = penumbra::kMicrosecondTimeBase};
    ASSERT_TRUE(LoadDashStppSample(track, sample, sample.pts, timing));
  }
  ASSERT_EQ(track.cues().size(), 2U);
  EXPECT_DOUBLE_EQ(track.cues().front().start_time, 0.0);
  EXPECT_DOUBLE_EQ(track.cues().back().start_time, 1.0);
}

namespace {

std::vector<std::pair<double, std::string>> CueStarts(const TextTrack& track) {
  std::vector<std::pair<double, std::string>> cues;
  for (const TextCue& cue : track.cues()) {
    cues.emplace_back(cue.start_time, cue.runs.front().text);
  }
  return cues;
}

}

TEST(TextSegmentPayloadTest, AppliesTheContainerClockOffsetToMappedCues) {
  TextTrack track(TextTrackKind::kSubtitles, "English", "en", 4096);
  ASSERT_TRUE(LoadTextSegmentPayload(
      track,
      "WEBVTT\nX-TIMESTAMP-MAP=MPEGTS:8589034592,LOCAL:00:00:00.000\n\n"
      "00:00:24.000 --> 00:00:25.000\nwrapped\n",
      "", false, {.start_seconds = 4.0, .container_offset_seconds = -10.0}));
  ASSERT_EQ(track.cues().size(), 1U);
  EXPECT_NEAR(track.cues().front().start_time, 4.0, 0.001);
}

TEST(TextSegmentPayloadTest, KeepsOneCopyOfACueRepeatedAcrossSegments) {
  TextTrack track(TextTrackKind::kSubtitles, "English", "en", 4096);
  ASSERT_TRUE(
      LoadTextSegmentPayload(track,
                             "WEBVTT\n\n00:01.000 --> 00:02.000\nfirst\n"
                             "\n00:03.000 --> 00:05.000\nshared\n",
                             "", false, {}));
  ASSERT_TRUE(
      LoadTextSegmentPayload(track,
                             "WEBVTT\n\n00:03.000 --> 00:05.000\nshared\n\n"
                             "00:06.000 --> 00:07.000\nlast\n",
                             "", false, {}));
  EXPECT_EQ(CueStarts(track),
            (std::vector<std::pair<double, std::string>>{
                {1.0, "first"}, {3.0, "shared"}, {6.0, "last"}}));
}

TEST(TextSegmentPayloadTest, KeepsCuesWhoseSegmentLocalIdentifiersCollide) {
  TextTrack track(TextTrackKind::kSubtitles, "English", "en", 65536);
  constexpr std::string_view segment =
      "WEBVTT\n\n00:00.500 --> 00:01.500\nagain\n\n"
      "00:02.000 --> 00:03.000\nafter\n";
  ASSERT_TRUE(LoadTextSegmentPayload(track, segment, "", false, {}));
  ASSERT_TRUE(LoadTextSegmentPayload(track, segment, "", false,
                                     {.start_seconds = 4.0}));
  EXPECT_EQ(
      CueStarts(track),
      (std::vector<std::pair<double, std::string>>{
          {0.5, "again"}, {2.0, "after"}, {4.5, "again"}, {6.0, "after"}}));
  EXPECT_NE(track.cues()[0].id, track.cues()[2].id);
}

TEST(TextSegmentPayloadTest, ClipsCuesThatStartBeforeThePresentation) {
  TextTrack track(TextTrackKind::kSubtitles, "English", "en", 4096);
  ASSERT_TRUE(LoadTextSegmentPayload(
      track,
      "WEBVTT\nX-TIMESTAMP-MAP=MPEGTS:0,LOCAL:00:00:00.000\n\n"
      "00:01.000 --> 00:02.000\ngone\n\n00:09.000 --> 00:11.000\nclipped\n\n"
      "00:12.000 --> 00:13.000\nkept\n",
      "", false, {.container_offset_seconds = -10.0}));
  EXPECT_EQ(CueStarts(track), (std::vector<std::pair<double, std::string>>{
                                  {0.0, "clipped"}, {2.0, "kept"}}));
}

TEST(TextSegmentPayloadTest, KeepsTtmlCuesFromEverySegmentDocument) {
  TextTrack track(TextTrackKind::kSubtitles, "English", "en", 4096);
  ASSERT_TRUE(LoadTextSegmentPayload(
      track,
      "<tt><body><div><p begin=\"1s\" end=\"2s\">one</p></div></body></tt>", "",
      false, {}));
  ASSERT_TRUE(LoadTextSegmentPayload(
      track,
      "<tt><body><div><p begin=\"3s\" end=\"4s\">two</p></div></body></tt>", "",
      false, {}));
  EXPECT_EQ(track.cues().size(), 2U);
}

TEST(TextSegmentPayloadTest, RejectsBytesThatAreNotText) {
  TextTrack track(TextTrackKind::kSubtitles, "English", "en", 4096);
  EXPECT_FALSE(LoadTextSegmentPayload(track, "\x01\x02\x03", "", false, {}));
  EXPECT_TRUE(track.cues().empty());
}

}
