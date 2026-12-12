#ifndef UMBRA_PIPELINE_PLAYBACK_STATE_MACHINE_H_
#define UMBRA_PIPELINE_PLAYBACK_STATE_MACHINE_H_

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/time/time.h"
#include "penumbra/interface/callback_dispatcher.h"
#include "penumbra/interface/decoder_types.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/interface/task_runner.h"
#include "umbra/base/error_detail.h"
#include "umbra/base/sequence_checker.h"
#include "umbra/observability/metrics.h"
#include "umbra/pipeline/buffer_manager.h"
#include "umbra/pipeline/delivery_accounting.h"
#include "umbra/pipeline/event_queue.h"
#include "umbra/pipeline/media_events.h"
#include "umbra/pipeline/memory_profile.h"
#include "umbra/pipeline/output_conditions_tracker.h"
#include "umbra/pipeline/playback_state.h"
#include "umbra/pipeline/sample_rendition.h"
#include "umbra/pipeline/sample_source.h"
#include "umbra/pipeline/sample_store.h"
#include "umbra/pipeline/track_switch.h"
#include "umbra/player/media_state.h"

namespace penumbra {
class Port;
}

namespace umbra::pipeline {

class PlaybackStateMachine {
 public:
  static constexpr int kMinPrerollMs = 0;
  static constexpr int kMaxPrerollMs = 10000;
  static constexpr int kDefaultPrerollMs = 500;
  static constexpr int kMinTimeUpdateIntervalMs = 15;
  static constexpr int kMaxTimeUpdateIntervalMs = 250;
  static constexpr int kProgressIntervalMs = 350;
  static constexpr int kStalledAfterMs = 3000;
  static constexpr size_t kDefaultFetchBatchSamples = 32;
  static constexpr size_t kMaxFetchBatchSamples = 1024;
  static constexpr int kMaxTrackSwitchVideoLeadMs = 60000;

  struct Config {
    int preroll_ms = kDefaultPrerollMs;
    int max_recreate_attempts = 2;
    int recreate_progress_ms = 1000;
    int track_switch_video_lead_ms = 1000;
    size_t fetch_batch_samples = kDefaultFetchBatchSamples;
    int timeupdate_interval_ms = kMaxTimeUpdateIntervalMs;
    FastSeekSnap fast_seek_snap = FastSeekSnap::kPrevious;
    BufferManager::Config buffer;
    MemoryProfileMode memory_profile_mode = MemoryProfileMode::kAuto;
    MemoryProfileSignals memory_profile_signals;
    int low_memory_max_video_height = 1080;
    double minimum_audible_rate = 0.25;
    double maximum_audible_rate = 4.0;
    std::function<bool()> allow_playback;
    StateTracker::Observer on_transition;
    std::function<void(uint64_t)> on_frames_dropped;
    std::function<void(const observability::MetricsEvent&)> on_metric;
    std::function<AdaptationLimits()> adaptation_limits;
    std::shared_ptr<penumbra::EvidenceRecorder> evidence;
  };

  struct BufferedRange {
    penumbra::MediaTime start;
    penumbra::MediaTime end;
  };

  struct MediaError {
    MediaErrorCode code = MediaErrorCode::kNone;
    base::ErrorDetail detail;
  };

  static absl::Status ValidateConfig(const Config& config);

  PlaybackStateMachine(penumbra::PlayerFactory& factory,
                       std::shared_ptr<penumbra::ControlTaskRunner> control,
                       Config config);
  PlaybackStateMachine(const PlaybackStateMachine&) = delete;
  PlaybackStateMachine& operator=(const PlaybackStateMachine&) = delete;
  ~PlaybackStateMachine();

  using SourceFactory = std::function<std::unique_ptr<SampleSource>()>;

  void Load(SourceFactory resolve_source);
  [[nodiscard]] bool SelectAudioTrack(std::string_view id);
  [[nodiscard]] bool SelectVideoTrack(std::string_view id);
  [[nodiscard]] bool ClearVideoTrackSelection();
  [[nodiscard]] std::string SelectedAudioTrackId() const;
  [[nodiscard]] std::string SelectedVideoTrackId() const;
  [[nodiscard]] std::optional<absl::Time> DateAt(
      penumbra::MediaTime position) const;
  [[nodiscard]] std::optional<absl::Time> TimelineStartDate() const;
  void Play(PlayCallback done);
  void Pause();
  absl::Status Seek(penumbra::MediaTime position);
  absl::Status Seek(penumbra::MediaTime position, double requested_seconds);
  absl::Status FastSeek(penumbra::MediaTime position);
  absl::Status FastSeek(penumbra::MediaTime position, double requested_seconds);
  absl::Status SetPlaybackRate(double rate);
  absl::Status SetPreservesPitch(bool preserves_pitch);
  absl::Status SetDefaultPlaybackRate(double rate);
  absl::Status SetVolume(double volume);
  absl::Status SetMuted(bool muted);
  void SetLoop(bool loop) { loop_ = loop; }
  void SetAutoplay(bool autoplay) { autoplay_ = autoplay; }
  void SetPreload(player::Preload preload);
  void SetDecoderBlocklistOverrides(std::vector<std::string> extra_decoders,
                                    std::vector<std::string> ignored_entries);
  void SetDecoderPreference(penumbra::HardwarePreference preference,
                            bool fallback_enabled);
  void SetSyncSettings(const penumbra::SyncSettings& sync);
  [[nodiscard]] absl::Status SetBufferConfig(BufferManager::Config config);
  [[nodiscard]] BufferManager::Config GetBufferConfig() const;
  [[nodiscard]] absl::Status SetTimeUpdateInterval(int interval_ms);
  void SetFastSeekSnap(FastSeekSnap snap);
  [[nodiscard]] int MaxVideoHeight() const {
    return memory_profile_.MaxVideoHeight();
  }
  void Shutdown();

  [[nodiscard]] PlaybackState GetState() const { return tracker_.GetState(); }
  [[nodiscard]] NetworkState GetNetworkState() const { return network_; }
  [[nodiscard]] ReadyState GetReadyState() const { return ready_; }
  [[nodiscard]] bool IsPaused() const { return paused_; }
  [[nodiscard]] bool IsSeeking() const { return seeking_; }
  [[nodiscard]] bool IsEnded() const { return playback_ended_ && !loop_; }
  [[nodiscard]] bool GetLoop() const { return loop_; }
  [[nodiscard]] bool GetAutoplay() const { return autoplay_; }
  [[nodiscard]] player::Preload GetPreload() const { return preload_; }
  [[nodiscard]] double GetPlaybackRate() const { return playback_rate_; }
  [[nodiscard]] bool PreservesPitch() const { return preserves_pitch_; }
  [[nodiscard]] double GetDefaultPlaybackRate() const { return default_rate_; }
  [[nodiscard]] double GetVolume() const { return volume_; }
  [[nodiscard]] bool IsMuted() const { return muted_; }
  [[nodiscard]] penumbra::MediaTime GetDuration() const { return duration_; }
  [[nodiscard]] std::optional<SeekableRange> GetSeekableRange() const {
    return description_.seekable_range;
  }
  [[nodiscard]] const std::optional<MediaError>& GetError() const {
    return error_;
  }
  [[nodiscard]] penumbra::MediaTime CurrentTime();
  [[nodiscard]] std::optional<double> DefaultStartPositionSeconds() const {
    return default_start_position_seconds_;
  }
  [[nodiscard]] std::optional<BufferedRange> GetBufferedRange() const;
  [[nodiscard]] const SourceDescription& GetSourceDescription() const {
    return description_;
  }
  [[nodiscard]] MediaElementState Snapshot() const;
  EventQueue& Events() { return events_; }

 private:
  enum class PortState : uint8_t {
    kNone,
    kReady,
    kPresenting,
    kEnded,
    kStarved
  };

  struct TrackState {
    uint32_t track_id = 0;
    penumbra::StreamType type = penumbra::StreamType::kVideo;
    size_t grant = 0;
    size_t requested = 0;
    bool eos_written = false;
  };

  struct Anchor {
    PlaybackStateMachine* machine = nullptr;
  };

  class PortReceiver;
  class SourceReceiver;
  class PressureReceiver;
  friend class PortReceiver;
  friend class SourceReceiver;

  enum class TimerKind : uint8_t { kTimeUpdate, kProgress, kStalled };
  enum class RestartOutcome : uint8_t { kRestarted, kUnnecessary, kRefused };

  void Fire(MediaEventType type,
            std::optional<base::ErrorDetail> detail = std::nullopt);
  void ArmTimer(TimerKind kind, absl::Duration delay);
  void OnTimer(TimerKind kind, uint64_t epoch);
  void UpdateTimers();
  void ResetTimers();
  void ResumeDeferredOpen();
  [[nodiscard]] bool Fetching() const;
  void PushCompletion(PlayCallback callback, PlayResultCode code,
                      std::optional<base::ErrorDetail> detail = std::nullopt);
  void NotifyAboutPlaying();
  void CompletePendingPlays(PlayResultCode code,
                            const std::optional<base::ErrorDetail>& detail);

  void AbortAndReset();
  void SelectResource(const SourceFactory& resolve_source);
  void SetNoSourceForCurrentTask();
  void InternalPlay();
  void InternalPause();
  absl::Status SeekInternal(penumbra::MediaTime position,
                            std::optional<double> requested_seconds,
                            SeekMode mode);
  void RunSeek(penumbra::MediaTime target, SeekMode mode = SeekMode::kAccurate);
  void CompleteSeek();
  void HandleEndOfPlayback();

  void SetReadyState(ReadyState next);
  [[nodiscard]] ReadyState ComputeReadyState() const;
  [[nodiscard]] bool PotentiallyPlaying() const;
  void Reevaluate();
  void RefreshPosition();
  void AccountDroppedFrames(const penumbra::PlaybackSnapshot& snapshot);
  void FlushDroppedFrames();
  [[nodiscard]] AdaptationLimits CurrentAdaptationLimits();
  void UpdateState();
  [[nodiscard]] PlaybackState DeriveState() const;
  absl::Status SyncPortRate();
  void SyncPortRateOrFail();
  [[nodiscard]] double DesiredPortRate() const;
  [[nodiscard]] double EffectiveVolume() const;
  [[nodiscard]] bool PlaybackAllowed() const;

  absl::Status CreatePort();
  absl::Status IssueSeek(penumbra::MediaTime position,
                         SeekMode mode = SeekMode::kAccurate,
                         std::optional<SeekPoint> resolved = std::nullopt);
  bool BeginSeekResolution(penumbra::MediaTime target, SeekMode mode,
                           std::optional<SeekPoint>& resolved);
  void CompleteSeekResolution(penumbra::MediaTime target, SeekPoint point);
  void RebuildPort();
  void StopPort();
  void TearDownPipeline();
  void ResetTracks();
  void RestartTracks();
  void RestartForSelection(penumbra::StreamType type);
  void RestartForOverload();
  [[nodiscard]] bool FinishQueuedVideoGroup(TrackState& track);
  [[nodiscard]] RestartOutcome RestartTrack(penumbra::StreamType type,
                                            int32_t replaced_height);
  [[nodiscard]] SwitchPolicy CurrentSwitchPolicy() const;
  [[nodiscard]] bool AcceptsSamples(const TrackState& track) const;
  [[nodiscard]] bool AppendReplacement(
      TrackState& track, std::vector<penumbra::EncodedSample> samples,
      SampleRenditions renditions);
  void RefetchAtPosition();
  [[nodiscard]] bool WantsSamples(const TrackState& track,
                                  const SampleStore::TrackLevel& level,
                                  std::int64_t goal_limit);

  void OnSourceOpened(SourceDescription description);
  void OnSourceTracks(const std::vector<umbra::player::AudioTrack>& audio,
                      const std::vector<umbra::player::VideoTrack>& video);
  void OnSourceFailed(base::ErrorDetail detail);
  void OnSourceDuration(penumbra::MediaTime duration);
  void OnSourceSeekableRange(std::optional<SeekableRange> range);
  [[nodiscard]] penumbra::Timeline CurrentTimeline() const;
  void PushTimeline();
  void OnSourceSamples(penumbra::SeekTicket ticket, uint32_t track_id,
                       std::vector<penumbra::EncodedSample> samples,
                       SampleRenditions renditions = {});
  void OnSourceRenditionCap(penumbra::SeekTicket ticket,
                            const std::optional<RenditionCap>& cap);
  void ObserveOutputConditions(const penumbra::OutputConditions& reported);
  void ReportOutputConditions();
  void ReportRenditionCap(const std::optional<RenditionCap>& cap);
  void OnSourceMediaDelivered(penumbra::SeekTicket ticket, uint32_t track_id,
                              const DeliveredMedia& media);
  bool ServeGrant(TrackState& track);
  void FillTracks();
  [[nodiscard]] std::int64_t FillGoalLimitMs() const;
  [[nodiscard]] std::int64_t FutureThresholdMs() const;
  [[nodiscard]] std::int64_t EnoughThresholdMs() const;
  [[nodiscard]] bool SourceEnded(uint32_t track_id) const;
  [[nodiscard]] bool AllSourceTracksEnded() const;
  void EvictBehindPlayhead();
  void OnSourceEndOfStream(penumbra::SeekTicket ticket, uint32_t track_id);
  void OnSourceError(base::ErrorDetail detail);

  void OnPortEvent(penumbra::PlayerEvent event);
  void OnNeedsData(const penumbra::NeedsData& request);
  void OnMemoryPressure(penumbra::MemoryPressure pressure);
  void OnPortState(const penumbra::StateChanged& change);
  void HandlePortFailure(const penumbra::PortError& error);
  void FailFatal(base::ErrorDetail detail);
  TrackState* FindTrack(uint32_t track_id);

  penumbra::PlayerFactory& factory_;
  std::shared_ptr<penumbra::ControlTaskRunner> control_;
  Config config_;
  penumbra::DecoderSettings decoder_settings_;
  penumbra::SyncSettings sync_settings_;
  BufferManager buffer_manager_;
  MemoryProfilePolicy memory_profile_;
  penumbra::Port* port_ = nullptr;
  std::shared_ptr<PressureReceiver> pressure_receiver_;
  base::SequenceChecker sequence_;
  EventQueue events_;
  StateTracker tracker_;

  std::unique_ptr<SampleSource> source_;
  uint64_t source_generation_ = 0;
  uint64_t no_source_generation_ = 0;
  std::unique_ptr<penumbra::Player> player_;
  std::shared_ptr<penumbra::CallbackDispatcher> dispatcher_;
  uint64_t port_generation_ = 0;
  uint64_t port_dropped_frames_ = 0;
  OutputConditionsTracker output_conditions_;
  penumbra::OutputConditions reported_output_conditions_;
  std::optional<RenditionCap> reported_rendition_cap_;
  penumbra::SeekTicket ticket_ = 0;
  penumbra::SeekTicket source_ticket_ = 0;
  SourceDescription description_;
  DeliveryAccounting delivery_accounting_{false};
  std::vector<TrackState> tracks_;
  SampleStore store_;
  bool filling_ = false;
  bool fill_again_ = false;

  NetworkState network_ = NetworkState::kEmpty;
  ReadyState ready_ = ReadyState::kHaveNothing;
  PortState port_state_ = PortState::kNone;
  bool paused_ = true;
  bool seeking_ = false;
  bool resolving_seek_ = false;
  uint64_t seek_resolution_ = 0;
  bool playback_ended_ = false;
  bool opened_ = false;
  bool prerolled_ = false;
  bool rebuffering_ = false;
  bool loaded_data_fired_ = false;
  bool fetch_complete_ = false;
  bool can_autoplay_ = true;
  bool autoplay_ = false;
  bool loop_ = false;
  bool buffer_starved_ = false;
  bool shut_down_ = false;
  player::Preload preload_ = player::Preload::kMetadata;
  bool deferred_open_ = false;
  uint64_t timer_epoch_ = 0;
  bool timeupdate_armed_ = false;
  bool progress_armed_ = false;
  bool stall_armed_ = false;
  bool data_since_progress_ = false;
  bool data_since_stall_check_ = false;
  bool stalled_fired_ = false;
  double playback_rate_ = 1.0;
  bool preserves_pitch_ = true;
  double default_rate_ = 1.0;
  double applied_rate_ = 0.0;
  double volume_ = 1.0;
  bool muted_ = false;
  int recreate_attempts_ = 0;
  std::optional<penumbra::MediaTime> recreated_at_;
  penumbra::MediaTime position_ = penumbra::MediaTime::Zero();
  penumbra::MediaTime duration_ = penumbra::MediaTime::Unknown();
  std::optional<penumbra::MediaTime> default_start_position_;
  std::optional<double> default_start_position_seconds_;
  SeekMode default_start_mode_ = SeekMode::kAccurate;
  std::optional<MediaError> error_;
  std::vector<PlayCallback> pending_plays_;

  std::shared_ptr<Anchor> anchor_ = std::make_shared<Anchor>(Anchor{this});
};

}

#endif
