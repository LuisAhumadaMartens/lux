#include "umbra/player/text_track_routing.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "gtest/gtest.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/stream_info.h"
#include "umbra/observability/category.h"
#include "umbra/observability/log.h"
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
  EXPECT_EQ(changes, 1);
  EXPECT_EQ(fallback->mode(), TextTrackMode::kShowing);
  selection.SetPreferences(1, false, false);
  EXPECT_EQ(changes, 2);
  EXPECT_EQ(fallback->mode(), TextTrackMode::kDisabled);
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

}
