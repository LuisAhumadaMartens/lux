#ifndef UMBRA_PLAYER_TEXT_TRACK_H_
#define UMBRA_PLAYER_TEXT_TRACK_H_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "penumbra/interface/subtitle_charset.h"
#include "umbra/player/events.h"

namespace umbra::player {

namespace internal {
class CeaCaptionSelection;
class TextTrackBudget;
class TextTrackCueIdAllocator;
class TextTrackModeObserver;
}

enum class TextTrackKind : uint8_t {
  kSubtitles,
  kCaptions,
  kDescriptions,
  kChapters,
  kMetadata
};
enum class TextTrackMode : uint8_t { kDisabled, kHidden, kShowing };
enum class TextTrackListEventType : uint8_t {
  kAddTrack,
  kRemoveTrack,
  kChange
};

enum class AssCuePlacement : uint8_t { kNotAss, kAligned, kPositioned };

enum class CueRegionMode : uint8_t { kPlaced, kStacked, kScrollUp };

struct StyledTextRun {
  std::string text;
  std::string voice;
  std::string language;
  std::vector<std::string> classes;
  double timestamp = 0.0;
  bool has_timestamp = false;
  bool bold = false;
  bool italic = false;
  bool underline = false;
  std::string font_family;
  double font_size = 0.0;
  uint32_t foreground_argb = 0xFFFFFFFF;
  bool has_foreground_color = false;
  uint32_t background_argb = 0x00000000;
  bool has_background_color = false;
  std::string color;
};

struct TextCue {
  uint64_t id = 0;
  double start_time = 0.0;
  double end_time = 0.0;
  std::vector<StyledTextRun> runs;
  std::string region;
  double line = 0.0;
  double position = 50.0;
  double size = 100.0;
  std::string alignment = "center";
  std::string position_alignment = "auto";
  std::string line_alignment = "start";
  bool snap_to_lines = true;
  bool line_auto = true;
  double fade_in_seconds = 0.0;
  double fade_out_seconds = 0.0;
  bool vertical = false;
  bool size_is_region_extent = false;
  bool right_to_left = false;
  std::string ruby_annotation;
  AssCuePlacement ass_placement = AssCuePlacement::kNotAss;
  double ass_script_height = 0.0;
  double font_size_basis_height = 0.0;
  bool constrain_size_to_anchor = false;
  bool has_region_box = false;
  bool has_region_background = false;
  uint32_t region_background_argb = 0x00000000;
  double line_height = 0.0;
  double region_x_percent = 0.0;
  double region_y_percent = 0.0;
  double region_width_percent = 100.0;
  double region_height_percent = 100.0;
  bool vertical_growing_right = false;
  CueRegionMode region_mode = CueRegionMode::kPlaced;
};

struct BitmapCue {
  uint64_t id = 0;
  double start_time = 0.0;
  double end_time = 0.0;
  std::vector<uint8_t> rgba;
  uint32_t width = 0;
  uint32_t height = 0;
  bool has_region = false;
  double region_x_percent = 0.0;
  double region_y_percent = 0.0;
  double region_width_percent = 100.0;
  double region_height_percent = 100.0;
};

using SharedBitmapCue = std::shared_ptr<const BitmapCue>;

class TextTrack {
 public:
  TextTrack(TextTrackKind kind, std::string label, std::string language,
            size_t memory_budget_bytes);
  TextTrack(const TextTrack&) = delete;
  TextTrack& operator=(const TextTrack&) = delete;
  ~TextTrack();

  [[nodiscard]] TextTrackKind kind() const;
  [[nodiscard]] const std::string& label() const;
  [[nodiscard]] const std::string& language() const;
  [[nodiscard]] const std::string& id() const;
  [[nodiscard]] TextTrackMode mode() const;
  void set_mode(TextTrackMode mode);
  bool LoadSubRip(std::string bytes, std::string fallback_encoding,
                  bool auto_detect);
  bool LoadSubRipWithConverter(
      std::string bytes, std::string fallback_encoding, bool auto_detect,
      std::shared_ptr<const penumbra::SubtitleCharsetConverter>
          charset_converter);
  bool SetEncodingOverride(std::string encoding);
  [[nodiscard]] const std::string& TextEncoding() const;
  [[nodiscard]] double TextEncodingConfidence() const;
  bool AddCue(TextCue cue);
  bool AddBitmapCue(BitmapCue cue);
  void RemoveCue(uint64_t id);
  void Update(double media_time);
  [[nodiscard]] std::vector<TextCue> cues() const;
  [[nodiscard]] size_t CueCount() const;
  [[nodiscard]] const TextCue* CueAt(size_t index) const;
  [[nodiscard]] std::vector<TextCue> active_cues() const;
  [[nodiscard]] size_t ActiveCueCount() const;
  [[nodiscard]] const TextCue* ActiveCueAt(size_t index) const;
  [[nodiscard]] std::vector<BitmapCue> bitmap_cues() const;
  [[nodiscard]] std::vector<SharedBitmapCue> ActiveBitmapCues(
      double media_time) const;
  [[nodiscard]] size_t memory_usage_bytes() const;
  [[nodiscard]] size_t MemoryBudgetBytes() const;
  Subscription AddCueChangeListener(std::function<void()> listener);

 private:
  friend class internal::CeaCaptionSelection;
  friend class internal::TextTrackBudget;
  friend class internal::TextTrackCueIdAllocator;
  friend class internal::TextTrackModeObserver;
  [[nodiscard]] uint64_t ModeRevision() const;
  class Impl;
  std::unique_ptr<Impl> impl_;
};

class TextTrackList {
 public:
  TextTrackList();
  TextTrackList(const TextTrackList&) = delete;
  TextTrackList& operator=(const TextTrackList&) = delete;
  ~TextTrackList();
  [[nodiscard]] size_t length() const;
  [[nodiscard]] std::shared_ptr<TextTrack> item(size_t index) const;
  void Add(std::shared_ptr<TextTrack> track);
  bool Remove(const std::string& id);
  Subscription AddChangeListener(std::function<void()> listener);
  Subscription AddEventListener(
      std::function<void(TextTrackListEventType)> listener);

 private:
  void NotifyChange();
  class Impl;
  std::unique_ptr<Impl> impl_;
};

}

#endif
