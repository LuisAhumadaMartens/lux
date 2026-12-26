#ifndef UMBRA_PLAYER_PLAYER_H_
#define UMBRA_PLAYER_PLAYER_H_

#include <any>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "umbra/player/ad_breaks.h"
#include "umbra/player/events.h"
#include "umbra/player/media_error.h"
#include "umbra/player/media_state.h"
#include "umbra/player/observability.h"
#include "umbra/player/play_result.h"
#include "umbra/player/settings.h"
#include "umbra/player/statistics.h"
#include "umbra/player/text_track.h"
#include "umbra/player/time_ranges.h"
#include "umbra/player/timed_metadata.h"
#include "umbra/player/tracks.h"

namespace umbra::player {

namespace internal {
class PlayerAccess;
}

enum class FastSeekSnap { kPrevious, kNearest };

enum class VideoOutputResult { kAccepted, kUnsupported, kRejected };

struct PlayerOptions {
  std::function<void(std::function<void()> task,
                     std::chrono::microseconds delay)>
      post_task;
  std::function<bool()> runs_on_sequence;
  std::function<void()> on_events_available;
  std::function<bool()> allow_playback;
  std::function<bool()> qoe_enabled;
  LogSink log_sink;
  TraceSink trace_sink;
  std::function<void(std::string_view line)> evidence_sink;
  bool headless = false;
  int headless_display_width = 0;
  int headless_display_height = 0;
  int preroll_ms = 500;
  FastSeekSnap fast_seek_snap = FastSeekSnap::kPrevious;
  int text_cue_memory_budget_kb = 1024;
  double minimum_audible_rate = 0.25;
  double maximum_audible_rate = 4.0;
  std::optional<std::string> ca_bundle_path;
};

class Player {
 public:
  static std::unique_ptr<Player> Create(PlayerOptions options);

  Player(const Player&) = delete;
  Player& operator=(const Player&) = delete;
  ~Player();

  [[nodiscard]] const std::string& src() const;
  void set_src(std::string src);
  void Load();
  [[nodiscard]] CanPlayTypeResult CanPlayType(std::string_view type) const;
  [[nodiscard]] NetworkState network_state() const;

  void Play(PlayCallback done);
  void Pause();
  [[nodiscard]] bool paused() const;
  [[nodiscard]] bool ended() const;
  [[nodiscard]] bool autoplay() const;
  void set_autoplay(bool autoplay);
  [[nodiscard]] bool loop() const;
  void set_loop(bool loop);

  [[nodiscard]] double current_time() const;
  bool set_current_time(double seconds);
  bool FastSeek(double seconds);
  [[nodiscard]] bool seeking() const;
  [[nodiscard]] double duration() const;
  [[nodiscard]] TimeRanges buffered() const;
  [[nodiscard]] TimeRanges seekable() const;
  [[nodiscard]] std::optional<std::chrono::system_clock::time_point>
  GetStartDate() const;
  [[nodiscard]] std::optional<std::chrono::system_clock::time_point> DateAt(
      double seconds) const;
  bool SeekToLive();
  [[nodiscard]] double content_time() const;
  bool SeekToContentTime(double seconds);
  bool SetStitchedAdBreaks(const std::vector<StitchedAdBreak>& breaks);
  bool SetServerGuidedAdBreaks(const std::vector<ServerGuidedAdBreak>& breaks);
  bool SetClientSideAdBreaks(const std::vector<ClientSideAdBreak>& breaks);
  bool ReportClientSideAdBreak(std::string_view id, double time);
  void EndClientSideAdBreak();
  [[nodiscard]] std::vector<AdBreakInfo> ad_breaks() const;
  [[nodiscard]] std::optional<AdBreakInfo> current_ad_break() const;
  [[nodiscard]] double current_ad_break_time() const;
  [[nodiscard]] bool CanSkipAdBreak() const;
  bool SkipAdBreak();
  void SetAdTimeMapping(std::shared_ptr<const AdTimeMapping> mapping);
  [[nodiscard]] Subscription AddAdRestrictionListener(
      std::function<void(const AdRestriction&)> listener);
  [[nodiscard]] bool is_at_live_edge() const;
  [[nodiscard]] std::optional<double> live_latency() const;
  [[nodiscard]] std::optional<double> target_latency() const;

  [[nodiscard]] ReadyState ready_state() const;
  [[nodiscard]] Preload preload() const;
  void set_preload(Preload preload);

  [[nodiscard]] double playback_rate() const;
  bool set_playback_rate(double rate);
  [[nodiscard]] double default_playback_rate() const;
  bool set_default_playback_rate(double rate);
  [[nodiscard]] bool preserves_pitch() const;
  void set_preserves_pitch(bool preserves_pitch);
  [[nodiscard]] double volume() const;
  bool set_volume(double volume);
  [[nodiscard]] bool muted() const;
  void set_muted(bool muted);
  VideoOutputResult SetVideoOutput(void* native_window);

  [[nodiscard]] std::optional<MediaError> error() const;
  [[nodiscard]] std::vector<AudioTrack> audio_tracks() const;
  [[nodiscard]] std::vector<VideoTrack> video_tracks() const;
  [[nodiscard]] bool SelectAudioTrack(std::string_view id);
  [[nodiscard]] bool SelectVideoTrack(std::string_view id);
  [[nodiscard]] bool ClearVideoTrackSelection();
  [[nodiscard]] TextTrackList& text_tracks();
  std::shared_ptr<TextTrack> AddTextTrack(TextTrackKind kind, std::string label,
                                          std::string language);
  std::shared_ptr<TextTrack> AddTextTrackFromUrl(
      std::string url, std::string label, std::string language,
      TextTrackKind kind = TextTrackKind::kSubtitles);
  [[nodiscard]] Subscription AddTimedMetadataListener(
      std::function<void(const TimedMetadata&)> listener);

  [[nodiscard]] StatisticsSnapshot Statistics(
      bool include_unstable_debug = false) const;
  [[nodiscard]] Settings& settings();
  [[nodiscard]] const Settings& settings() const;

  void DispatchEvents();

  template <typename Event>
  [[nodiscard]] Subscription AddEventListener(
      std::function<void(const Event&)> listener) {
    return AddListener(Event::kType,
                       [listener = std::move(listener)](const std::any& event) {
                         listener(std::any_cast<const Event&>(event));
                       });
  }

 private:
  class Impl;
  friend class internal::PlayerAccess;

  explicit Player(std::unique_ptr<Impl> impl);

  Subscription AddListener(EventType type,
                           std::function<void(const std::any&)> listener);

  std::unique_ptr<Impl> impl_;
};

}

#endif
