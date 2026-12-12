#ifndef UMBRA_PLAYER_INTERNAL_TEXT_TRACK_ROUTING_H_
#define UMBRA_PLAYER_INTERNAL_TEXT_TRACK_ROUTING_H_

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/stream_info.h"
#include "umbra/manifest/presentation.h"
#include "umbra/player/text_track.h"

namespace umbra::text {
struct CaptionSnapshot;
}

namespace umbra::player::internal {

class TextTrackCueIdAllocator {
 public:
  [[nodiscard]] static bool Add(TextTrack& track, TextCue cue,
                                uint64_t* assigned_id = nullptr);
  static void End(TextTrack& track, uint64_t id, double time);
  static void BeginBatch(TextTrack& track);
  static void EndBatch(TextTrack& track);
  [[nodiscard]] static bool MatchesCaption(const TextTrack& track, uint64_t id,
                                           const TextCue& cue);
};

class CeaCaptionSelection {
 public:
  explicit CeaCaptionSelection(TextTrackList& tracks);
  void SetPreferences(uint8_t channel, bool prefer_digital, bool enabled);
  void Clear();
  void AddCandidate(bool digital, uint8_t service,
                    const std::shared_ptr<TextTrack>& track);

 private:
  void Select();
  [[nodiscard]] bool ContainsTrack(const TextTrack* candidate) const;
  [[nodiscard]] bool OtherTrackShowing(const TextTrack* current) const;
  [[nodiscard]] std::shared_ptr<TextTrack> FindCandidate(bool digital) const;

  TextTrackList* tracks_;
  static constexpr size_t kAnalogChannels = 4;
  static constexpr size_t kPairedDigitalServices = 2;
  std::array<std::shared_ptr<TextTrack>,
             kAnalogChannels + kPairedDigitalServices>
      candidates_;
  std::shared_ptr<TextTrack> automatic_;
  uint64_t automatic_mode_revision_ = 0;
  uint64_t selection_revision_ = 0;
  uint8_t channel_ = 1;
  bool prefer_digital_ = true;
  bool enabled_ = false;
  bool viewer_changed_mode_ = false;
};

class CaptionCueTimeline {
 public:
  void Apply(TextTrack& track, const text::CaptionSnapshot& snapshot);
  void Reset(TextTrack& track);

 private:
  void Prune(TextTrack& track);

  std::map<uint8_t, std::map<double, std::optional<uint64_t>>> edits_;
  std::map<uint8_t, double> history_floor_;
  std::vector<uint64_t> owned_;
  unsigned int changes_ = 0;
};

enum class TextFormat { kWebVtt, kSubRip, kAss, kTtml };

struct WebVttTimestampMap {
  double local_seconds = 0.0;
  std::uint64_t mpegts = 0;
};

struct TextTrackMetadata {
  TextTrackKind kind = TextTrackKind::kSubtitles;
  std::string label;
  std::string language;
};

struct DashTextTiming {
  manifest::TimelineMapping timeline;
  penumbra::MediaTime period_end = penumbra::MediaTime::Infinite();
};

[[nodiscard]] std::optional<TextFormat> SniffTextFormat(std::string_view bytes);
[[nodiscard]] std::optional<WebVttTimestampMap> ParseWebVttTimestampMap(
    std::string_view bytes);
[[nodiscard]] bool MapWebVttCues(std::vector<TextCue>& cues,
                                 std::optional<WebVttTimestampMap> map,
                                 double segment_start_seconds);
[[nodiscard]] bool LoadTextTrackPayload(TextTrack& track,
                                        std::string_view bytes,
                                        std::string fallback_encoding,
                                        bool auto_detect,
                                        double segment_start_seconds = 0.0);
[[nodiscard]] bool LoadTextTrackSample(TextTrack& track,
                                       const penumbra::StreamInfo& stream,
                                       const penumbra::EncodedSample& sample,
                                       double segment_start_seconds = 0.0);
[[nodiscard]] bool LoadDashStppSample(TextTrack& track,
                                      const penumbra::EncodedSample& sample,
                                      penumbra::Timestamp composition_pts,
                                      DashTextTiming timing);
[[nodiscard]] TextTrackMetadata MetadataForManifestTextTrack(
    const manifest::SwitchingSet& switching_set);
[[nodiscard]] TextTrackMetadata MetadataForHlsTextRendition(
    const manifest::HlsRendition& rendition);

}

#endif
