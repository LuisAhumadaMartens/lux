#include "umbra/pipeline/playback_state_machine.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "penumbra/interface/callback_dispatcher.h"
#include "penumbra/interface/decoder_types.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/evidence.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/interface/task_runner.h"
#include "umbra/base/error_catalogue.h"
#include "umbra/base/error_detail.h"
#include "umbra/base/status.h"
#include "umbra/demux/demuxer.h"
#include "umbra/observability/evidence_format.h"
#include "umbra/observability/metrics.h"
#include "umbra/pipeline/buffer_manager.h"
#include "umbra/pipeline/media_events.h"
#include "umbra/pipeline/memory_profile.h"
#include "umbra/pipeline/playback_state.h"
#include "umbra/pipeline/sample_rendition.h"
#include "umbra/pipeline/sample_source.h"
#include "umbra/pipeline/sample_store.h"
#include "umbra/pipeline/track_switch.h"
#include "umbra/player/media_error.h"
#include "umbra/player/media_state.h"
#include "umbra/player/statistics.h"
#include "umbra/player/tracks.h"

namespace umbra::pipeline {
namespace {

constexpr absl::Duration kStopRetryDelay = absl::Milliseconds(10);

base::ErrorDetail MakeDetail(base::ErrorCode code,
                             std::map<std::string, std::string> context = {}) {
  const base::ErrorCatalogueEntry* entry = base::FindError(code);
  assert(entry != nullptr);
  return {code,
          entry->category,
          entry->severity,
          entry->retryable,
          std::move(context),
          nullptr};
}

base::ErrorDetail DetailForStatus(const absl::Status& status,
                                  base::ErrorCode fallback) {
  auto payload = base::GetErrorDetail(status);
  if (payload.ok() && payload->has_value()) {
    return **payload;
  }
  return MakeDetail(
      fallback,
      {{"port_status", std::string(absl::StatusCodeToString(status.code()))}});
}

base::ErrorCode CodeForCategory(penumbra::PortErrorCategory category) {
  switch (category) {
    case penumbra::PortErrorCategory::kDecode:
      return base::ErrorCode::kMediaCorrupt;
    case penumbra::PortErrorCategory::kCapability:
      return base::ErrorCode::kCodecUnsupported;
    case penumbra::PortErrorCategory::kOutput:
    case penumbra::PortErrorCategory::kPlatform:
      return base::ErrorCode::kPlayerInternal;
  }
  return base::ErrorCode::kPlayerInternal;
}

base::ErrorDetail DetailForCreateFailure(const absl::Status& status) {
  const bool unsupported = status.code() == absl::StatusCode::kUnimplemented ||
                           status.code() == absl::StatusCode::kInvalidArgument;
  return DetailForStatus(
      status, unsupported ? base::ErrorCode::kCodecUnsupported
                          : base::ErrorCode::kDecoderInitializationFailed);
}

MediaErrorCode MediaErrorFor(const base::ErrorDetail& detail) {
  return static_cast<MediaErrorCode>(
      static_cast<int>(player::MediaErrorCodeFor(detail)));
}

bool SameRate(double a, double b) { return !(a < b) && !(a > b); }

bool SameSeekableRange(const std::optional<SeekableRange>& a,
                       const std::optional<SeekableRange>& b) {
  if (a.has_value() != b.has_value()) {
    return false;
  }
  return !a.has_value() || (a->start == b->start && a->end == b->end);
}

bool MovedBy(penumbra::MediaTime position, penumbra::MediaTime origin,
             int distance_ms) {
  const penumbra::TimeDelta distance =
      penumbra::TimeDelta::FromMilliseconds(distance_ms);
  return position >= origin + distance || origin >= position + distance;
}

struct StopHolder {
  std::unique_ptr<penumbra::Player> player;
  std::shared_ptr<penumbra::CallbackDispatcher> dispatcher;
};

void RetryStop(const std::shared_ptr<penumbra::ControlTaskRunner>& control,
               std::shared_ptr<StopHolder> holder) {
  if (holder->player->Stop().ok()) {
    holder->dispatcher->Stop();
    return;
  }
  control
      ->PostTask(
          [control, holder = std::move(holder)]() mutable {
            RetryStop(control, std::move(holder));
          },
          kStopRetryDelay)
      .IgnoreError();
}

}

class PlaybackStateMachine::PortReceiver final
    : public penumbra::PlayerCallbacks {
 public:
  PortReceiver(std::shared_ptr<Anchor> machine,
               std::shared_ptr<penumbra::ControlTaskRunner> control,
               uint64_t generation)
      : machine_(std::move(machine)),
        control_(std::move(control)),
        generation_(generation) {}

  absl::Status OnEvent(penumbra::PlayerEvent event) override {
    return control_->PostTask(
        [machine = machine_, generation = generation_,
         event = std::move(event)]() mutable {
          PlaybackStateMachine* target = machine->machine;
          if (target == nullptr || target->port_generation_ != generation) {
            return;
          }
          target->OnPortEvent(std::move(event));
        },
        absl::ZeroDuration());
  }

 private:
  std::shared_ptr<Anchor> machine_;
  std::shared_ptr<penumbra::ControlTaskRunner> control_;
  uint64_t generation_;
};

class PlaybackStateMachine::SourceReceiver final : public SampleSink {
 public:
  SourceReceiver(std::shared_ptr<Anchor> machine, uint64_t generation)
      : machine_(std::move(machine)), generation_(generation) {}

  [[nodiscard]] std::optional<penumbra::MediaTime> PlaybackPosition(
      penumbra::SeekTicket ticket) const override {
    PlaybackStateMachine* machine = Live();
    if (machine == nullptr || machine->shut_down_ || machine->seeking_ ||
        machine->playback_ended_ || machine->error_.has_value() ||
        machine->player_ == nullptr || machine->source_ticket_ != ticket) {
      return std::nullopt;
    }
    const auto snapshot = machine->player_->GetSnapshot();
    if (!snapshot.ok() || !snapshot->media_time.is_finite()) {
      return std::nullopt;
    }
    return std::max(snapshot->media_time, penumbra::MediaTime::Zero());
  }

  [[nodiscard]] std::optional<double> PlaybackRate(
      penumbra::SeekTicket ticket) const override {
    const PlaybackStateMachine* machine = Live();
    if (machine == nullptr || machine->shut_down_ ||
        machine->error_.has_value() || machine->source_ticket_ != ticket) {
      return std::nullopt;
    }
    return machine->paused_ ? 0.0 : machine->playback_rate_;
  }

  [[nodiscard]] bool TakeBufferStarvation(
      penumbra::SeekTicket ticket) override {
    PlaybackStateMachine* machine = Live();
    if (machine == nullptr || machine->shut_down_ ||
        machine->source_ticket_ != ticket) {
      return false;
    }
    return std::exchange(machine->buffer_starved_, false);
  }

  [[nodiscard]] std::optional<AdaptationLimits> AdaptationLimitsFor(
      penumbra::SeekTicket ticket) override {
    PlaybackStateMachine* machine = Live();
    if (machine == nullptr || machine->shut_down_ ||
        machine->source_ticket_ != ticket) {
      return std::nullopt;
    }
    return machine->CurrentAdaptationLimits();
  }

  [[nodiscard]] std::optional<AdaptationLimits> StartupAdaptationLimits()
      override {
    PlaybackStateMachine* machine = Live();
    if (machine == nullptr || machine->shut_down_) {
      return std::nullopt;
    }
    return machine->CurrentAdaptationLimits();
  }

  void OnOpened(SourceDescription description) override {
    if (PlaybackStateMachine* machine = Live()) {
      machine->OnSourceOpened(std::move(description));
    }
  }

  void OnOpenFailed(base::ErrorDetail detail) override {
    if (PlaybackStateMachine* machine = Live()) {
      machine->OnSourceFailed(std::move(detail));
    }
  }

  void OnTracksChanged(
      const std::vector<umbra::player::AudioTrack>& audio,
      const std::vector<umbra::player::VideoTrack>& video) override {
    if (PlaybackStateMachine* machine = Live()) {
      machine->OnSourceTracks(audio, video);
    }
  }

  void OnDurationChanged(penumbra::MediaTime duration) override {
    if (PlaybackStateMachine* machine = Live()) {
      machine->OnSourceDuration(duration);
    }
  }

  void OnSeekableRangeChanged(std::optional<SeekableRange> range) override {
    if (PlaybackStateMachine* machine = Live()) {
      machine->OnSourceSeekableRange(range);
    }
  }

  void OnSamples(penumbra::SeekTicket ticket, uint32_t track_id,
                 std::vector<penumbra::EncodedSample> samples) override {
    if (PlaybackStateMachine* machine = Live()) {
      machine->OnSourceSamples(ticket, track_id, std::move(samples));
    }
  }

  [[nodiscard]] bool WantsRenditionProvenance() const override {
    const PlaybackStateMachine* machine = Live();
    return machine != nullptr && machine->config_.evidence != nullptr;
  }

  void OnSamplesWithRenditions(penumbra::SeekTicket ticket, uint32_t track_id,
                               std::vector<penumbra::EncodedSample> samples,
                               SampleRenditions renditions) override {
    if (PlaybackStateMachine* machine = Live()) {
      machine->OnSourceSamples(ticket, track_id, std::move(samples),
                               renditions);
    }
  }

  void OnEndOfStream(penumbra::SeekTicket ticket, uint32_t track_id) override {
    if (PlaybackStateMachine* machine = Live()) {
      machine->OnSourceEndOfStream(ticket, track_id);
    }
  }

  void OnRenditionCap(penumbra::SeekTicket ticket,
                      const std::optional<RenditionCap>& cap) override {
    if (PlaybackStateMachine* machine = Live()) {
      machine->OnSourceRenditionCap(ticket, cap);
    }
  }

  void OnMediaDelivered(penumbra::SeekTicket ticket, uint32_t track_id,
                        const DeliveredMedia& media) override {
    if (PlaybackStateMachine* machine = Live()) {
      machine->OnSourceMediaDelivered(ticket, track_id, media);
    }
  }

  void OnSourceError(base::ErrorDetail detail) override {
    if (PlaybackStateMachine* machine = Live()) {
      machine->OnSourceError(std::move(detail));
    }
  }

 private:
  [[nodiscard]] PlaybackStateMachine* Live() const {
    if (machine_->machine == nullptr ||
        machine_->machine->source_generation_ != generation_) {
      return nullptr;
    }
    return machine_->machine;
  }

  std::shared_ptr<Anchor> machine_;
  uint64_t generation_;
};

class PlaybackStateMachine::PressureReceiver final
    : public penumbra::MemoryPressureObserver {
 public:
  PressureReceiver(std::shared_ptr<Anchor> machine,
                   std::shared_ptr<penumbra::ControlTaskRunner> control)
      : machine_(std::move(machine)), control_(std::move(control)) {}

  absl::Status OnMemoryPressure(penumbra::MemoryPressure pressure) override {
    return control_->PostTask(
        [machine = machine_, pressure] {
          if (machine->machine != nullptr) {
            machine->machine->OnMemoryPressure(pressure);
          }
        },
        absl::ZeroDuration());
  }

 private:
  std::shared_ptr<Anchor> machine_;
  std::shared_ptr<penumbra::ControlTaskRunner> control_;
};

absl::Status PlaybackStateMachine::ValidateConfig(const Config& config) {
  if (config.preroll_ms < kMinPrerollMs || config.preroll_ms > kMaxPrerollMs) {
    return absl::InvalidArgumentError("playback.preroll_ms must be 0 to 10000");
  }
  if (config.timeupdate_interval_ms < kMinTimeUpdateIntervalMs ||
      config.timeupdate_interval_ms > kMaxTimeUpdateIntervalMs) {
    return absl::InvalidArgumentError(
        "player.events.timeupdate_interval_ms must be 15 to 250");
  }
  if (config.max_recreate_attempts < 0) {
    return absl::InvalidArgumentError(
        "max_recreate_attempts must not be negative");
  }
  if (config.recreate_progress_ms <= 0) {
    return absl::InvalidArgumentError("recreate_progress_ms must be positive");
  }
  if (config.track_switch_video_lead_ms < 0 ||
      config.track_switch_video_lead_ms > kMaxTrackSwitchVideoLeadMs) {
    return absl::InvalidArgumentError(
        "track_switch_video_lead_ms must be 0 to 60000");
  }
  if (config.fetch_batch_samples == 0 ||
      config.fetch_batch_samples > kMaxFetchBatchSamples) {
    return absl::InvalidArgumentError("fetch_batch_samples must be 1 to 1024");
  }
  if (!std::isfinite(config.minimum_audible_rate) ||
      !std::isfinite(config.maximum_audible_rate) ||
      config.minimum_audible_rate < 0.25 || config.minimum_audible_rate > 4.0 ||
      config.maximum_audible_rate < config.minimum_audible_rate ||
      config.maximum_audible_rate > 4.0) {
    return absl::InvalidArgumentError("playback rate bounds are invalid");
  }
  if (!BufferManager::ValidateConfig(config.buffer)) {
    return absl::InvalidArgumentError("buffer configuration is invalid");
  }
  if (!MemoryProfilePolicy::ValidateMaxVideoHeight(
          config.low_memory_max_video_height)) {
    return absl::InvalidArgumentError(
        "perf.low_memory.max_video_height must be 240 to 2160");
  }
  return absl::OkStatus();
}

PlaybackStateMachine::PlaybackStateMachine(
    penumbra::PlayerFactory& factory,
    std::shared_ptr<penumbra::ControlTaskRunner> control, Config config)
    : factory_(factory),
      control_(std::move(control)),
      config_(std::move(config)),
      buffer_manager_(config_.buffer),
      memory_profile_(config_.memory_profile_mode,
                      config_.memory_profile_signals,
                      config_.low_memory_max_video_height),
      tracker_(config_.on_transition) {
  assert(control_ != nullptr);
  assert(ValidateConfig(config_).ok());
  if (memory_profile_.IsLowMemory()) {
    const BufferManager::Config& limits = memory_profile_.BufferConfig();
    config_.buffer.forward_goal_ms =
        std::min(config_.buffer.forward_goal_ms, limits.forward_goal_ms);
    config_.buffer.back_goal_ms =
        std::min(config_.buffer.back_goal_ms, limits.back_goal_ms);
    config_.buffer.video_max_bytes =
        std::min(config_.buffer.video_max_bytes, limits.video_max_bytes);
    config_.buffer.audio_max_bytes =
        std::min(config_.buffer.audio_max_bytes, limits.audio_max_bytes);
  }
  static_cast<void>(buffer_manager_.SetConfig(config_.buffer));
  port_ = dynamic_cast<penumbra::Port*>(&factory_);
  if (port_ != nullptr) {
    buffer_manager_.SetPortBudgets(port_->GetBufferBudgets());
    pressure_receiver_ = std::make_shared<PressureReceiver>(anchor_, control_);
    if (!port_->SetMemoryPressureObserver(pressure_receiver_).ok()) {
      pressure_receiver_.reset();
    }
  }
}

PlaybackStateMachine::~PlaybackStateMachine() { Shutdown(); }

void PlaybackStateMachine::Shutdown() {
  assert(sequence_.CalledOnValidSequence());
  if (shut_down_) {
    return;
  }
  shut_down_ = true;
  if (port_ != nullptr && pressure_receiver_ != nullptr) {
    static_cast<void>(port_->SetMemoryPressureObserver(nullptr));
    pressure_receiver_.reset();
  }
  events_.SetNotifyHook(nullptr);
  TearDownPipeline();
  anchor_->machine = nullptr;
  pending_plays_.clear();
  static_cast<void>(events_.Drain());
}

MediaElementState PlaybackStateMachine::Snapshot() const {
  return {.network = network_,
          .ready = ready_,
          .paused = paused_,
          .seeking = seeking_,
          .ended = IsEnded(),
          .current_time = position_,
          .duration = duration_,
          .error = error_.has_value() ? error_->code : MediaErrorCode::kNone};
}

penumbra::MediaTime PlaybackStateMachine::CurrentTime() {
  assert(sequence_.CalledOnValidSequence());
  if (ready_ == ReadyState::kHaveNothing &&
      default_start_position_.has_value()) {
    return *default_start_position_;
  }
  RefreshPosition();
  return position_;
}

std::optional<PlaybackStateMachine::BufferedRange>
PlaybackStateMachine::GetBufferedRange() const {
  if (!opened_ || tracks_.empty()) {
    return std::nullopt;
  }
  const std::optional<SampleStore::Range> range = store_.BufferedRange();
  if (!range.has_value() || !range->start.is_finite() ||
      !range->end.is_finite() || range->end <= range->start) {
    return std::nullopt;
  }
  return BufferedRange{.start = range->start, .end = range->end};
}

void PlaybackStateMachine::Fire(MediaEventType type,
                                std::optional<base::ErrorDetail> detail) {
  events_.Push(MediaEvent{.type = type,
                          .state = Snapshot(),
                          .detail = std::move(detail),
                          .track_id = {}});
}

void PlaybackStateMachine::SetPreload(player::Preload preload) {
  assert(sequence_.CalledOnValidSequence());
  preload_ = preload;
  if (preload != player::Preload::kNone) {
    ResumeDeferredOpen();
    UpdateState();
  }
}

absl::Status PlaybackStateMachine::SetBufferConfig(
    BufferManager::Config config) {
  assert(sequence_.CalledOnValidSequence());
  if (memory_profile_.IsLowMemory()) {
    const BufferManager::Config& limits = memory_profile_.BufferConfig();
    config.forward_goal_ms =
        std::min(config.forward_goal_ms, limits.forward_goal_ms);
    config.back_goal_ms = std::min(config.back_goal_ms, limits.back_goal_ms);
    config.video_max_bytes =
        std::min(config.video_max_bytes, limits.video_max_bytes);
    config.audio_max_bytes =
        std::min(config.audio_max_bytes, limits.audio_max_bytes);
  }
  if (!buffer_manager_.SetConfig(config)) {
    return absl::InvalidArgumentError("buffer configuration is invalid");
  }
  config_.buffer = config;
  return absl::OkStatus();
}

BufferManager::Config PlaybackStateMachine::GetBufferConfig() const {
  return config_.buffer;
}

absl::Status PlaybackStateMachine::SetTimeUpdateInterval(int interval_ms) {
  if (interval_ms < kMinTimeUpdateIntervalMs ||
      interval_ms > kMaxTimeUpdateIntervalMs) {
    return absl::InvalidArgumentError(
        "player.events.timeupdate_interval_ms must be 15 to 250");
  }
  config_.timeupdate_interval_ms = interval_ms;
  return absl::OkStatus();
}

void PlaybackStateMachine::SetFastSeekSnap(FastSeekSnap snap) {
  config_.fast_seek_snap = snap;
}

bool PlaybackStateMachine::Fetching() const {
  if (network_ != NetworkState::kLoading || fetch_complete_ || deferred_open_ ||
      error_.has_value()) {
    return false;
  }
  if (!opened_) {
    return true;
  }
  return std::ranges::any_of(tracks_, [](const TrackState& track) {
    return track.requested > 0 && !track.eos_written;
  });
}

void PlaybackStateMachine::ArmTimer(TimerKind kind, absl::Duration delay) {
  control_
      ->PostTask(
          [anchor = anchor_, kind, epoch = timer_epoch_] {
            if (anchor->machine != nullptr) {
              anchor->machine->OnTimer(kind, epoch);
            }
          },
          delay)
      .IgnoreError();
}

void PlaybackStateMachine::ResetTimers() {
  ++timer_epoch_;
  timeupdate_armed_ = false;
  progress_armed_ = false;
  stall_armed_ = false;
  data_since_progress_ = false;
  data_since_stall_check_ = false;
  stalled_fired_ = false;
}

void PlaybackStateMachine::UpdateTimers() {
  if (shut_down_) {
    return;
  }
  if (!timeupdate_armed_ && PotentiallyPlaying()) {
    timeupdate_armed_ = true;
    ArmTimer(TimerKind::kTimeUpdate,
             absl::Milliseconds(config_.timeupdate_interval_ms));
  }
  const bool loading = network_ == NetworkState::kLoading && !fetch_complete_ &&
                       !deferred_open_ && !error_.has_value();
  if (!progress_armed_ && loading && data_since_progress_) {
    progress_armed_ = true;
    ArmTimer(TimerKind::kProgress, absl::Milliseconds(kProgressIntervalMs));
  }
  if (!stall_armed_ && Fetching()) {
    stall_armed_ = true;
    ArmTimer(TimerKind::kStalled, absl::Milliseconds(kStalledAfterMs));
  }
}

void PlaybackStateMachine::OnTimer(TimerKind kind, uint64_t epoch) {
  assert(sequence_.CalledOnValidSequence());
  if (shut_down_ || epoch != timer_epoch_) {
    return;
  }
  switch (kind) {
    case TimerKind::kTimeUpdate:
      timeupdate_armed_ = false;
      if (PotentiallyPlaying() && !seeking_) {
        RefreshPosition();
        RestartForOverload();
        if (!events_.HasPending(MediaEventType::kTimeUpdate)) {
          Fire(MediaEventType::kTimeUpdate);
        }
        FillTracks();
      }
      break;
    case TimerKind::kProgress:
      progress_armed_ = false;
      if (data_since_progress_ && network_ == NetworkState::kLoading &&
          !fetch_complete_) {
        Fire(MediaEventType::kProgress);
      }
      data_since_progress_ = false;
      break;
    case TimerKind::kStalled:
      stall_armed_ = false;
      if (Fetching()) {
        if (!data_since_stall_check_) {
          if (!stalled_fired_) {
            stalled_fired_ = true;
            Fire(MediaEventType::kStalled);
          }
        }
      }
      data_since_stall_check_ = false;
      break;
  }
  UpdateTimers();
}

void PlaybackStateMachine::ResumeDeferredOpen() {
  if (!deferred_open_ || source_ == nullptr) {
    return;
  }
  deferred_open_ = false;
  network_ = NetworkState::kLoading;
  source_->Open(std::make_shared<SourceReceiver>(anchor_, source_generation_));
}

void PlaybackStateMachine::PushCompletion(
    PlayCallback callback, PlayResultCode code,
    std::optional<base::ErrorDetail> detail) {
  events_.Push(
      PlayCompletion{.callback = std::move(callback),
                     .result = {.code = code, .detail = std::move(detail)}});
}

void PlaybackStateMachine::NotifyAboutPlaying() {
  std::vector<PlayCallback> promises = std::move(pending_plays_);
  pending_plays_.clear();
  Fire(MediaEventType::kPlaying);
  for (auto& promise : promises) {
    PushCompletion(std::move(promise), PlayResultCode::kOk);
  }
}

void PlaybackStateMachine::CompletePendingPlays(
    PlayResultCode code, const std::optional<base::ErrorDetail>& detail) {
  std::vector<PlayCallback> promises = std::move(pending_plays_);
  pending_plays_.clear();
  for (auto& promise : promises) {
    PushCompletion(std::move(promise), code, detail);
  }
}

bool PlaybackStateMachine::PlaybackAllowed() const {
  return !config_.allow_playback || config_.allow_playback();
}

void PlaybackStateMachine::SetDecoderBlocklistOverrides(
    std::vector<std::string> extra_decoders,
    std::vector<std::string> ignored_entries) {
  assert(sequence_.CalledOnValidSequence());
  decoder_settings_.blocklist_extra_decoders = std::move(extra_decoders);
  decoder_settings_.blocklist_ignored_entries = std::move(ignored_entries);
}

void PlaybackStateMachine::SetDecoderPreference(
    penumbra::HardwarePreference preference, bool fallback_enabled) {
  assert(sequence_.CalledOnValidSequence());
  decoder_settings_.prefer_hardware = preference;
  decoder_settings_.fallback_enabled = fallback_enabled;
}

void PlaybackStateMachine::SetSyncSettings(const penumbra::SyncSettings& sync) {
  assert(sequence_.CalledOnValidSequence());
  sync_settings_ = sync;
}

void PlaybackStateMachine::Load(SourceFactory resolve_source) {
  assert(sequence_.CalledOnValidSequence());
  if (shut_down_) {
    return;
  }
  AbortAndReset();
  can_autoplay_ = true;
  recreate_attempts_ = 0;
  recreated_at_.reset();
  ++no_source_generation_;
  if (!resolve_source) {
    SetNoSourceForCurrentTask();
    return;
  }
  network_ = NetworkState::kNoSource;
  UpdateState();
  events_.SetDeliveryPaused(true);
  const absl::Status status = control_->PostTask(
      [anchor = anchor_, generation = source_generation_,
       resolve = std::move(resolve_source)] {
        auto* machine = anchor->machine;
        if (machine != nullptr && machine->source_generation_ == generation) {
          machine->SelectResource(resolve);
        }
      },
      absl::ZeroDuration());
  if (!status.ok()) {
    FailFatal(DetailForStatus(status, base::ErrorCode::kPlayerInternal));
  }
}

void PlaybackStateMachine::SetNoSourceForCurrentTask() {
  if (network_ != NetworkState::kEmpty || source_ != nullptr ||
      error_.has_value()) {
    return;
  }
  network_ = NetworkState::kNoSource;
  UpdateState();
  const uint64_t generation = ++no_source_generation_;
  const absl::Status status = control_->PostTask(
      [anchor = anchor_, generation] {
        PlaybackStateMachine* machine = anchor->machine;
        if (machine == nullptr ||
            machine->no_source_generation_ != generation ||
            machine->network_ != NetworkState::kNoSource ||
            machine->source_ != nullptr || machine->error_.has_value()) {
          return;
        }
        machine->network_ = NetworkState::kEmpty;
        machine->UpdateState();
      },
      absl::ZeroDuration());
  if (!status.ok()) {
    FailFatal(DetailForStatus(status, base::ErrorCode::kPlayerInternal));
  }
}

bool PlaybackStateMachine::SelectAudioTrack(std::string_view id) {
  assert(sequence_.CalledOnValidSequence());
  if (source_ == nullptr) {
    return false;
  }
  const bool changes = source_->SelectedAudioTrackId() != id;
  if (!source_->SelectAudioTrack(id)) {
    return false;
  }
  if (changes) {
    RestartForSelection(penumbra::StreamType::kAudio);
  }
  return true;
}

bool PlaybackStateMachine::SelectVideoTrack(std::string_view id) {
  assert(sequence_.CalledOnValidSequence());
  if (source_ == nullptr) {
    return false;
  }
  const bool changes = source_->SelectedVideoTrackId() != id;
  if (!source_->SelectVideoTrack(id)) {
    return false;
  }
  if (changes) {
    RestartForSelection(penumbra::StreamType::kVideo);
  }
  return true;
}

bool PlaybackStateMachine::ClearVideoTrackSelection() {
  assert(sequence_.CalledOnValidSequence());
  return source_ != nullptr && source_->ClearVideoTrackSelection();
}

std::string PlaybackStateMachine::SelectedAudioTrackId() const {
  assert(sequence_.CalledOnValidSequence());
  return source_ == nullptr ? std::string{} : source_->SelectedAudioTrackId();
}

std::string PlaybackStateMachine::SelectedVideoTrackId() const {
  assert(sequence_.CalledOnValidSequence());
  return source_ == nullptr ? std::string{} : source_->SelectedVideoTrackId();
}

std::optional<absl::Time> PlaybackStateMachine::DateAt(
    penumbra::MediaTime position) const {
  assert(sequence_.CalledOnValidSequence());
  return source_ == nullptr || !opened_ ? std::nullopt
                                        : source_->DateAt(position);
}

std::optional<absl::Time> PlaybackStateMachine::TimelineStartDate() const {
  assert(sequence_.CalledOnValidSequence());
  return source_ == nullptr || !opened_ ? std::nullopt
                                        : source_->TimelineStartDate();
}

void PlaybackStateMachine::AbortAndReset() {
  events_.DropEvents();
  ResetTimers();
  deferred_open_ = false;
  RefreshPosition();
  const NetworkState previous = network_;
  const penumbra::MediaTime previous_position = position_;
  TearDownPipeline();
  output_conditions_.Reset();
  ReportOutputConditions();
  ReportRenditionCap(std::nullopt);
  error_.reset();
  ready_ = ReadyState::kHaveNothing;
  opened_ = false;
  prerolled_ = false;
  rebuffering_ = false;
  loaded_data_fired_ = false;
  fetch_complete_ = false;
  seeking_ = false;
  playback_ended_ = false;
  port_state_ = PortState::kNone;
  applied_rate_ = 0.0;
  position_ = penumbra::MediaTime::Zero();
  duration_ = penumbra::MediaTime::Unknown();
  description_ = {};
  default_start_position_.reset();
  default_start_position_seconds_.reset();
  default_start_mode_ = SeekMode::kAccurate;
  if (!paused_) {
    paused_ = true;
    CompletePendingPlays(PlayResultCode::kAbort, std::nullopt);
  }
  const bool rate_changed = !SameRate(playback_rate_, default_rate_);
  playback_rate_ = default_rate_;
  network_ = NetworkState::kEmpty;
  UpdateState();
  if (previous == NetworkState::kLoading || previous == NetworkState::kIdle) {
    Fire(MediaEventType::kAbort);
  }
  if (previous != NetworkState::kEmpty) {
    Fire(MediaEventType::kEmptied);
    if (previous_position != penumbra::MediaTime::Zero()) {
      Fire(MediaEventType::kTimeUpdate);
    }
  }
  if (rate_changed) {
    Fire(MediaEventType::kRateChange);
  }
}

void PlaybackStateMachine::SelectResource(const SourceFactory& resolve_source) {
  events_.SetDeliveryPaused(false);
  network_ = NetworkState::kLoading;
  Fire(MediaEventType::kLoadStart);
  source_ = resolve_source();
  if (source_ == nullptr) {
    FailFatal(MakeDetail(base::ErrorCode::kCodecUnsupported,
                         {{"reason", "no source handles this resource"}}));
    return;
  }
  if (preload_ == player::Preload::kNone && !autoplay_ && paused_) {
    deferred_open_ = true;
    network_ = NetworkState::kIdle;
    Fire(MediaEventType::kSuspend);
    UpdateState();
    return;
  }
  UpdateState();
  source_->Open(std::make_shared<SourceReceiver>(anchor_, source_generation_));
}

void PlaybackStateMachine::Play(PlayCallback done) {
  assert(sequence_.CalledOnValidSequence());
  if (shut_down_) {
    return;
  }
  SetNoSourceForCurrentTask();
  if (!PlaybackAllowed()) {
    PushCompletion(std::move(done), PlayResultCode::kNotAllowed);
    return;
  }
  if (error_.has_value() && error_->code == MediaErrorCode::kSrcNotSupported) {
    PushCompletion(std::move(done), PlayResultCode::kNotSupported,
                   error_->detail);
    return;
  }
  pending_plays_.push_back(std::move(done));
  InternalPlay();
}

void PlaybackStateMachine::InternalPlay() {
  RefreshPosition();
  if (playback_ended_) {
    RunSeek(penumbra::MediaTime::Zero());
  }
  if (paused_) {
    paused_ = false;
    Fire(MediaEventType::kPlay);
    if (ready_ <= ReadyState::kHaveCurrentData) {
      Fire(MediaEventType::kWaiting);
    } else {
      NotifyAboutPlaying();
    }
  } else if (ready_ >= ReadyState::kHaveFutureData) {
    CompletePendingPlays(PlayResultCode::kOk, std::nullopt);
  }
  can_autoplay_ = false;
  SyncPortRateOrFail();
  ResumeDeferredOpen();
  UpdateState();
}

void PlaybackStateMachine::Pause() {
  assert(sequence_.CalledOnValidSequence());
  if (shut_down_) {
    return;
  }
  SetNoSourceForCurrentTask();
  InternalPause();
}

void PlaybackStateMachine::InternalPause() {
  RefreshPosition();
  can_autoplay_ = false;
  if (!paused_) {
    paused_ = true;
    Fire(MediaEventType::kTimeUpdate);
    Fire(MediaEventType::kPause);
    CompletePendingPlays(PlayResultCode::kAbort, std::nullopt);
  }
  SyncPortRateOrFail();
  UpdateState();
}

absl::Status PlaybackStateMachine::Seek(penumbra::MediaTime position) {
  return SeekInternal(position, std::nullopt, SeekMode::kAccurate);
}

absl::Status PlaybackStateMachine::Seek(penumbra::MediaTime position,
                                        double requested_seconds) {
  return SeekInternal(position, requested_seconds, SeekMode::kAccurate);
}

absl::Status PlaybackStateMachine::FastSeek(penumbra::MediaTime position) {
  return SeekInternal(position, std::nullopt, SeekMode::kFast);
}

absl::Status PlaybackStateMachine::FastSeek(penumbra::MediaTime position,
                                            double requested_seconds) {
  return SeekInternal(position, requested_seconds, SeekMode::kFast);
}

absl::Status PlaybackStateMachine::SeekInternal(
    penumbra::MediaTime position, std::optional<double> requested_seconds,
    SeekMode mode) {
  assert(sequence_.CalledOnValidSequence());
  if (shut_down_) {
    return absl::FailedPreconditionError("player is shut down");
  }
  if (!position.is_finite()) {
    return absl::InvalidArgumentError("seek position must be finite");
  }
  if (error_.has_value()) {
    return absl::FailedPreconditionError("playback has failed");
  }
  if (ready_ == ReadyState::kHaveNothing) {
    default_start_position_ = position;
    default_start_position_seconds_ = requested_seconds.value_or(
        static_cast<double>(position.InMicroseconds()) / 1'000'000.0);
    default_start_mode_ = mode;
    return absl::OkStatus();
  }
  RunSeek(position, mode);
  return absl::OkStatus();
}

void PlaybackStateMachine::RunSeek(penumbra::MediaTime target, SeekMode mode) {
  target = std::max(target, penumbra::MediaTime::Zero());
  if (description_.seekable_range.has_value()) {
    target = std::clamp(target, description_.seekable_range->start,
                        description_.seekable_range->end);
  } else if (duration_.is_finite()) {
    target = std::min(target, duration_);
  }
  const bool was_seeking = seeking_;
  seeking_ = true;
  playback_ended_ = false;
  position_ = target;
  if (player_ == nullptr) {
    fetch_complete_ = false;
    if (network_ == NetworkState::kIdle) {
      network_ = NetworkState::kLoading;
    }
  }
  if (!was_seeking) {
    Fire(MediaEventType::kSeeking);
  }
  std::optional<SeekPoint> resolved;
  if (player_ != nullptr && !BeginSeekResolution(target, mode, resolved)) {
    const absl::Status status = IssueSeek(target, mode, resolved);
    if (!status.ok()) {
      HandlePortFailure({.status = status,
                         .category = penumbra::PortErrorCategory::kPlatform,
                         .recovery = penumbra::RecoveryHint::kRecreate});
      return;
    }
  }
  Reevaluate();
}

void PlaybackStateMachine::CompleteSeek() {
  seeking_ = false;
  Fire(MediaEventType::kTimeUpdate);
  Fire(MediaEventType::kSeeked);
}

void PlaybackStateMachine::HandleEndOfPlayback() {
  if (seeking_ || playback_ended_) {
    return;
  }
  RefreshPosition();
  if (duration_.is_finite()) {
    position_ = duration_;
  }
  if (loop_) {
    RunSeek(penumbra::MediaTime::Zero());
    return;
  }
  playback_ended_ = true;
  Fire(MediaEventType::kTimeUpdate);
  if (!paused_) {
    paused_ = true;
    Fire(MediaEventType::kPause);
    CompletePendingPlays(PlayResultCode::kAbort, std::nullopt);
  }
  Fire(MediaEventType::kEnded);
  SyncPortRateOrFail();
  UpdateState();
}

absl::Status PlaybackStateMachine::SetPlaybackRate(double rate) {
  assert(sequence_.CalledOnValidSequence());
  if (shut_down_) {
    return absl::FailedPreconditionError("player is shut down");
  }
  if (!std::isfinite(rate) || rate < 0.0) {
    return absl::InvalidArgumentError("playback rate must be finite and >= 0");
  }
  if (SameRate(rate, playback_rate_)) {
    return absl::OkStatus();
  }
  const double previous = playback_rate_;
  playback_rate_ = rate;
  absl::Status status = SyncPortRate();
  if (!status.ok()) {
    playback_rate_ = previous;
    return status;
  }
  Fire(MediaEventType::kRateChange);
  return absl::OkStatus();
}

absl::Status PlaybackStateMachine::SetDefaultPlaybackRate(double rate) {
  assert(sequence_.CalledOnValidSequence());
  if (shut_down_) {
    return absl::FailedPreconditionError("player is shut down");
  }
  if (!std::isfinite(rate) || rate < 0.0) {
    return absl::InvalidArgumentError("playback rate must be finite and >= 0");
  }
  if (!SameRate(rate, default_rate_)) {
    default_rate_ = rate;
    Fire(MediaEventType::kRateChange);
  }
  return absl::OkStatus();
}

absl::Status PlaybackStateMachine::SetPreservesPitch(bool preserves_pitch) {
  assert(sequence_.CalledOnValidSequence());
  if (shut_down_) {
    return absl::FailedPreconditionError("player is shut down");
  }
  if (preserves_pitch_ == preserves_pitch) {
    return absl::OkStatus();
  }
  if (player_ != nullptr) {
    const absl::Status status = player_->SetPreservesPitch(preserves_pitch);
    if (!status.ok()) {
      HandlePortFailure({.status = status,
                         .category = penumbra::PortErrorCategory::kPlatform,
                         .recovery = penumbra::RecoveryHint::kFatal});
      return status;
    }
  }
  preserves_pitch_ = preserves_pitch;
  return absl::OkStatus();
}

double PlaybackStateMachine::EffectiveVolume() const {
  return muted_ ? 0.0 : volume_;
}

absl::Status PlaybackStateMachine::SetVolume(double volume) {
  assert(sequence_.CalledOnValidSequence());
  if (shut_down_) {
    return absl::FailedPreconditionError("player is shut down");
  }
  if (!std::isfinite(volume) || volume < 0.0 || volume > 1.0) {
    return absl::InvalidArgumentError("volume must be in [0, 1]");
  }
  if (SameRate(volume, volume_)) {
    return absl::OkStatus();
  }
  const double previous = volume_;
  volume_ = volume;
  if (player_ != nullptr) {
    const absl::Status status = player_->SetVolume(EffectiveVolume());
    if (!status.ok()) {
      volume_ = previous;
      return status;
    }
  }
  Fire(MediaEventType::kVolumeChange);
  return absl::OkStatus();
}

absl::Status PlaybackStateMachine::SetMuted(bool muted) {
  assert(sequence_.CalledOnValidSequence());
  if (shut_down_) {
    return absl::FailedPreconditionError("player is shut down");
  }
  if (muted == muted_) {
    return absl::OkStatus();
  }
  const bool previous = muted_;
  muted_ = muted;
  if (player_ != nullptr) {
    const absl::Status status = player_->SetVolume(EffectiveVolume());
    if (!status.ok()) {
      muted_ = previous;
      return status;
    }
  }
  Fire(MediaEventType::kVolumeChange);
  return absl::OkStatus();
}

bool PlaybackStateMachine::PotentiallyPlaying() const {
  return !paused_ && ready_ >= ReadyState::kHaveFutureData &&
         !playback_ended_ && !error_.has_value();
}

void PlaybackStateMachine::SetReadyState(ReadyState next) {
  const ReadyState previous = ready_;
  if (next == previous) {
    return;
  }
  const bool was_potentially_playing = PotentiallyPlaying();
  ready_ = next;
  if (next >= ReadyState::kHaveFutureData) {
    prerolled_ = true;
  }
  if (previous == ReadyState::kHaveNothing &&
      next >= ReadyState::kHaveMetadata) {
    Fire(MediaEventType::kLoadedMetadata);
  }
  if (previous <= ReadyState::kHaveMetadata &&
      next >= ReadyState::kHaveCurrentData && !loaded_data_fired_) {
    loaded_data_fired_ = true;
    Fire(MediaEventType::kLoadedData);
  }
  if (previous >= ReadyState::kHaveFutureData &&
      next <= ReadyState::kHaveCurrentData && was_potentially_playing) {
    buffer_starved_ = buffer_starved_ || !seeking_;
    Fire(MediaEventType::kTimeUpdate);
    Fire(MediaEventType::kWaiting);
  }
  if (previous <= ReadyState::kHaveCurrentData &&
      next >= ReadyState::kHaveFutureData) {
    Fire(MediaEventType::kCanPlay);
    if (!paused_) {
      NotifyAboutPlaying();
    }
  }
  if (next == ReadyState::kHaveEnoughData) {
    Fire(MediaEventType::kCanPlayThrough);
    if (paused_ && can_autoplay_ && autoplay_ && PlaybackAllowed()) {
      paused_ = false;
      Fire(MediaEventType::kPlay);
      NotifyAboutPlaying();
    }
  }
}

ReadyState PlaybackStateMachine::ComputeReadyState() const {
  if (!opened_) {
    return ReadyState::kHaveNothing;
  }
  if (resolving_seek_ || port_state_ == PortState::kNone) {
    return ReadyState::kHaveMetadata;
  }
  if (port_state_ == PortState::kStarved) {
    return ReadyState::kHaveCurrentData;
  }
  const penumbra::TimeDelta ahead = store_.Ahead(position_);
  if (ahead >= penumbra::TimeDelta::FromMilliseconds(EnoughThresholdMs())) {
    return ReadyState::kHaveEnoughData;
  }
  if (ready_ >= ReadyState::kHaveFutureData ||
      ahead >= penumbra::TimeDelta::FromMilliseconds(FutureThresholdMs())) {
    return ReadyState::kHaveFutureData;
  }
  return ReadyState::kHaveCurrentData;
}

std::int64_t PlaybackStateMachine::FutureThresholdMs() const {
  const std::int64_t threshold = rebuffering_
                                     ? config_.buffer.rebuffer_threshold_ms
                                     : config_.buffer.start_threshold_ms;
  return std::min(std::max<std::int64_t>(config_.preroll_ms, threshold),
                  buffer_manager_.EffectiveForwardGoalMs());
}

std::int64_t PlaybackStateMachine::EnoughThresholdMs() const {
  return std::min(std::max<std::int64_t>(int64_t{config_.preroll_ms} * 2,
                                         FutureThresholdMs()),
                  buffer_manager_.EffectiveForwardGoalMs());
}

void PlaybackStateMachine::Reevaluate() {
  if (shut_down_ || !opened_ || error_.has_value()) {
    return;
  }
  RefreshPosition();
  const ReadyState target = ComputeReadyState();
  const bool starved_before = buffer_starved_;
  const bool completes_seek =
      seeking_ && target >= ReadyState::kHaveCurrentData;
  if (completes_seek) {
    SetReadyState(std::max(ready_, ReadyState::kHaveCurrentData));
    CompleteSeek();
  }
  SetReadyState(target);
  if (completes_seek) {
    buffer_starved_ = starved_before;
  }
  SyncPortRateOrFail();
  UpdateState();
  FillTracks();
}

void PlaybackStateMachine::RefreshPosition() {
  if (player_ == nullptr) {
    return;
  }
  const auto snapshot = player_->GetSnapshot();
  if (!snapshot.ok()) {
    return;
  }
  AccountDroppedFrames(*snapshot);
  ObserveOutputConditions(snapshot->output);
  if (playback_ended_ || seeking_ || error_.has_value()) {
    return;
  }
  if (snapshot->media_time.is_finite()) {
    position_ = std::max(snapshot->media_time, penumbra::MediaTime::Zero());
    if (duration_.is_finite() && position_ > duration_) {
      position_ = duration_;
    }
  }
}

void PlaybackStateMachine::AccountDroppedFrames(
    const penumbra::PlaybackSnapshot& snapshot) {
  const uint64_t dropped = snapshot.frames.dropped;
  const uint64_t previous = std::exchange(port_dropped_frames_, dropped);
  if (dropped > previous && config_.on_frames_dropped) {
    config_.on_frames_dropped(dropped - previous);
  }
}

AdaptationLimits PlaybackStateMachine::CurrentAdaptationLimits() {
  if (player_ != nullptr) {
    const auto snapshot = player_->GetSnapshot();
    if (snapshot.ok()) {
      ObserveOutputConditions(snapshot->output);
    }
  }
  AdaptationLimits limits = config_.adaptation_limits
                                ? config_.adaptation_limits()
                                : AdaptationLimits{};
  limits.output = output_conditions_.Current();
  return limits;
}

void PlaybackStateMachine::FlushDroppedFrames() {
  if (player_ == nullptr) {
    return;
  }
  const auto snapshot = player_->GetSnapshot();
  if (snapshot.ok()) {
    AccountDroppedFrames(*snapshot);
  }
}

PlaybackState PlaybackStateMachine::DeriveState() const {
  if (error_.has_value()) {
    return PlaybackState::kError;
  }
  if (network_ == NetworkState::kEmpty) {
    return PlaybackState::kIdle;
  }
  if (ready_ == ReadyState::kHaveNothing) {
    return PlaybackState::kLoading;
  }
  if (seeking_) {
    return PlaybackState::kSeeking;
  }
  if (!prerolled_) {
    return PlaybackState::kPrerolling;
  }
  if (playback_ended_) {
    return PlaybackState::kEnded;
  }
  if (ready_ < ReadyState::kHaveFutureData) {
    return PlaybackState::kBuffering;
  }
  if (!paused_) {
    return PlaybackState::kPlaying;
  }
  const PlaybackState current = tracker_.GetState();
  return current == PlaybackState::kPrerolling ||
                 current == PlaybackState::kReady
             ? PlaybackState::kReady
             : PlaybackState::kPaused;
}

void PlaybackStateMachine::UpdateState() {
  const PlaybackState next = DeriveState();
  if (next != tracker_.GetState()) {
    tracker_.Transition(next);
  }
  UpdateTimers();
}

double PlaybackStateMachine::DesiredPortRate() const {
  if (paused_ || seeking_ || playback_ended_ || error_.has_value() ||
      ready_ < ReadyState::kHaveFutureData) {
    return 0.0;
  }
  return playback_rate_;
}

absl::Status PlaybackStateMachine::SyncPortRate() {
  if (player_ == nullptr) {
    return absl::OkStatus();
  }
  const double desired = DesiredPortRate();
  if (SameRate(desired, applied_rate_)) {
    return absl::OkStatus();
  }
  absl::Status status = player_->SetPlaybackRate(desired);
  if (!status.ok()) {
    return status;
  }
  applied_rate_ = desired;
  return absl::OkStatus();
}

void PlaybackStateMachine::SyncPortRateOrFail() {
  const absl::Status status = SyncPortRate();
  if (!status.ok()) {
    HandlePortFailure({.status = status,
                       .category = penumbra::PortErrorCategory::kPlatform,
                       .recovery = penumbra::RecoveryHint::kFatal});
  }
}

absl::Status PlaybackStateMachine::CreatePort() {
  penumbra::PlayerConfig config;
  config.streams = description_.streams;
  config.initial_ticket = ticket_ + 1;
  config.allow_preroll = true;
  config.preserves_pitch = preserves_pitch_;
  config.playback_rate = playback_rate_;
  config.minimum_audible_rate = config_.minimum_audible_rate;
  config.maximum_audible_rate = config_.maximum_audible_rate;
  config.decoder = decoder_settings_;
  config.sync = sync_settings_;
  config.timeline = CurrentTimeline();
  config.evidence = config_.evidence;
  ++port_generation_;
  auto receiver =
      std::make_shared<PortReceiver>(anchor_, control_, port_generation_);
  auto dispatcher = std::make_shared<penumbra::CallbackDispatcher>(
      config.initial_ticket, control_, std::move(receiver));
  const penumbra::SeekTicket initial = config.initial_ticket;
  auto created = factory_.CreatePlayer(std::move(config), dispatcher);
  if (!created.ok()) {
    dispatcher->Stop();
    return created.status();
  }
  player_ = *std::move(created);
  dispatcher_ = std::move(dispatcher);
  ticket_ = initial;
  store_.ResetDeliveredConfigurations();
  port_dropped_frames_ = 0;
  applied_rate_ = 0.0;
  port_state_ = PortState::kNone;
  absl::Status status = player_->SetPlaybackRate(0.0);
  if (status.ok()) {
    status = player_->SetVolume(EffectiveVolume());
  }
  if (!status.ok()) {
    StopPort();
  }
  return status;
}

bool PlaybackStateMachine::BeginSeekResolution(
    penumbra::MediaTime target, SeekMode mode,
    std::optional<SeekPoint>& resolved) {
  if (mode != SeekMode::kFast || source_ == nullptr ||
      !source_->ScansForAccessPoints()) {
    return false;
  }
  const bool nearest = config_.fast_seek_snap == FastSeekSnap::kNearest;
  if (const auto buffered = store_.VideoAccessPointsAround(target);
      buffered.has_value() && buffered->before.has_value() &&
      (!nearest || buffered->before == target || buffered->after.has_value())) {
    const auto chosen = demux::ChooseAccessPoint(
        target, buffered->before, buffered->after, nearest,
        duration_ - penumbra::MediaTime::Zero());
    if (chosen.has_value()) {
      resolved =
          SeekPoint{.presentation_time = *chosen, .decode_time = *chosen};
      return false;
    }
  }
  const bool previous_scan = std::exchange(resolving_seek_, true);
  const uint64_t token = ++seek_resolution_;
  const bool started = source_->ResolveSeekByScanning(
      target, config_.fast_seek_snap,
      [anchor = anchor_, token, target](SeekPoint point) {
        PlaybackStateMachine* machine = anchor->machine;
        if (machine != nullptr && machine->resolving_seek_ &&
            machine->seek_resolution_ == token) {
          machine->CompleteSeekResolution(target, point);
        }
      });
  if (!started) {
    resolving_seek_ = previous_scan;
  }
  return started;
}

void PlaybackStateMachine::CompleteSeekResolution(penumbra::MediaTime target,
                                                  SeekPoint point) {
  if (shut_down_ || player_ == nullptr || error_.has_value()) {
    return;
  }
  const absl::Status status = IssueSeek(target, SeekMode::kFast, point);
  if (!status.ok()) {
    HandlePortFailure({.status = status,
                       .category = penumbra::PortErrorCategory::kPlatform,
                       .recovery = penumbra::RecoveryHint::kRecreate});
    return;
  }
  Reevaluate();
}

absl::Status PlaybackStateMachine::IssueSeek(
    penumbra::MediaTime position, SeekMode mode,
    std::optional<SeekPoint> resolved) {
  if (std::exchange(resolving_seek_, false)) {
    store_.Clear();
  }
  const penumbra::SeekTicket next = ticket_ + 1;
  absl::Status status = dispatcher_->AdvanceTicket(next);
  if (!status.ok()) {
    return status;
  }
  ticket_ = next;
  SeekPoint point{.presentation_time = position, .decode_time = position};
  if (resolved.has_value()) {
    point = *resolved;
  } else if (source_ != nullptr) {
    point = source_->ResolveSeek(position, mode, config_.fast_seek_snap);
  }
  if (!point.presentation_time.is_finite() || !point.decode_time.is_finite() ||
      point.decode_time > point.presentation_time) {
    return absl::InternalError("source returned an invalid seek point");
  }
  position_ = point.presentation_time;
  const bool from_store = source_ != nullptr &&
                          store_.Covers(point.presentation_time) &&
                          store_.Rewind(point.decode_time);
  port_state_ = PortState::kNone;
  rebuffering_ = false;
  FlushDroppedFrames();
  port_dropped_frames_ = 0;
  if (from_store) {
    RestartTracks();
  } else {
    store_.Clear();
    ResetTracks();
    source_ticket_ = next;
    fetch_complete_ = false;
    if (network_ == NetworkState::kIdle) {
      network_ = NetworkState::kLoading;
    }
  }
  if (config_.evidence != nullptr) {
    config_.evidence->Record(observability::SeekEvidence(
        next,
        mode == SeekMode::kFast ? penumbra::EvidenceSeekMode::kFast
                                : penumbra::EvidenceSeekMode::kAccurate,
        position.InMicroseconds(), point.presentation_time.InMicroseconds()));
  }
  status = player_->Seek(next, point.presentation_time);
  if (!status.ok()) {
    return status;
  }
  if (!from_store && source_ != nullptr) {
    source_->Seek(next, point.decode_time);
  }
  return absl::OkStatus();
}

void PlaybackStateMachine::ResetTracks() {
  for (TrackState& track : tracks_) {
    track.grant = 0;
    track.requested = 0;
    track.eos_written = false;
  }
}

void PlaybackStateMachine::RestartTracks() {
  for (TrackState& track : tracks_) {
    track.grant = 0;
    track.eos_written = false;
  }
}

SwitchPolicy PlaybackStateMachine::CurrentSwitchPolicy() const {
  SwitchPolicy policy;
  policy.video_lead =
      penumbra::TimeDelta::FromMilliseconds(config_.track_switch_video_lead_ms);
  const auto limits = factory_.GetLimits();
  if (limits.ok()) {
    policy.truncation_guard = limits->truncation_guard;
  }
  return policy;
}

bool PlaybackStateMachine::AcceptsSamples(const TrackState& track) const {
  if (!track.eos_written) {
    return true;
  }
  if (!store_.Replacing(track.track_id)) {
    return false;
  }
  const SwitchPolicy policy = CurrentSwitchPolicy();
  return ValidSwitchPolicy(policy) && policy.truncation_guard.has_value();
}

void PlaybackStateMachine::RestartForSelection(penumbra::StreamType type) {
  static_cast<void>(RestartTrack(type, 0));
}

bool PlaybackStateMachine::FinishQueuedVideoGroup(TrackState& track) {
  std::size_t remaining = source_->QueuedVideoContinuation();
  const auto generation = source_generation_;
  const auto ticket = ticket_;
  while (remaining != 0) {
    if (track.requested != 0 || !AcceptsSamples(track) ||
        !buffer_manager_.WithinBudget(track.type, store_.Bytes(track.type))) {
      return false;
    }
    const std::size_t count = std::min(remaining, config_.fetch_batch_samples);
    track.requested = count;
    source_->RequestSamples(source_ticket_, track.track_id, count);
    if (generation != source_generation_ || ticket != ticket_ || shut_down_ ||
        error_.has_value() || source_ == nullptr) {
      return false;
    }
    if (track.requested != 0) {
      return false;
    }
    const std::size_t queued = source_->QueuedVideoContinuation();
    if (queued >= remaining) {
      return false;
    }
    remaining = queued;
  }
  return true;
}

PlaybackStateMachine::RestartOutcome PlaybackStateMachine::RestartTrack(
    penumbra::StreamType type, int32_t replaced_height) {
  if (shut_down_ || error_.has_value() || playback_ended_) {
    return RestartOutcome::kUnnecessary;
  }
  if (!opened_ || player_ == nullptr || source_ == nullptr) {
    return RestartOutcome::kRefused;
  }
  const auto found = std::ranges::find(tracks_, type, &TrackState::type);
  if (found == tracks_.end()) {
    return RestartOutcome::kUnnecessary;
  }
  TrackState& track = *found;
  const auto plan_restart = [&]() -> std::optional<TrackRestart> {
    const auto level = store_.Level(track.track_id);
    if (!level.has_value()) {
      return std::nullopt;
    }
    RefreshPosition();
    const SwitchTrackState state{.type = type,
                                 .position = position_,
                                 .read_end = level->read_end,
                                 .buffered_end = level->buffered_end,
                                 .rate = DesiredPortRate(),
                                 .end_written = track.eos_written};
    return PlanTrackRestart(state, CurrentSwitchPolicy());
  };
  auto plan = plan_restart();
  if (!plan.has_value()) {
    return RestartOutcome::kUnnecessary;
  }
  if (replaced_height > 0 &&
      !store_.HasVideoHeightAtLeast(track.track_id, replaced_height,
                                    plan->earliest)) {
    return RestartOutcome::kUnnecessary;
  }
  if (type == penumbra::StreamType::kVideo &&
      source_->QueuedVideoContinuation() != 0) {
    if (!FinishQueuedVideoGroup(track)) {
      return RestartOutcome::kRefused;
    }
    plan = plan_restart();
    if (playback_ended_ || !plan.has_value()) {
      return RestartOutcome::kUnnecessary;
    }
  }
  const uint64_t generation = source_generation_;
  if (!source_->RestartTrack(source_ticket_, track.track_id, *plan)) {
    return RestartOutcome::kRefused;
  }
  if (source_generation_ != generation) {
    return RestartOutcome::kUnnecessary;
  }
  static_cast<void>(store_.BeginReplacement(track.track_id));
  track.requested = 0;
  if (fetch_complete_) {
    fetch_complete_ = false;
    if (network_ == NetworkState::kIdle) {
      network_ = NetworkState::kLoading;
    }
  }
  FillTracks();
  return RestartOutcome::kRestarted;
}

void PlaybackStateMachine::RestartForOverload() {
  if (!output_conditions_.OverloadLowered()) {
    return;
  }
  const int32_t overload_height = output_conditions_.Current().overload_height;
  const VideoReplacement replacement =
      source_ == nullptr ? VideoReplacement::kUnavailable
                         : source_->VideoReplacementBelow(overload_height);
  if (replacement == VideoReplacement::kUndecided) {
    return;
  }
  if (replacement == VideoReplacement::kUnavailable ||
      RestartTrack(penumbra::StreamType::kVideo, overload_height) !=
          RestartOutcome::kRefused) {
    output_conditions_.AcknowledgeOverload();
  }
}

void PlaybackStateMachine::RefetchAtPosition() {
  RefreshPosition();
  const absl::Status status = IssueSeek(position_);
  if (!status.ok()) {
    HandlePortFailure({.status = status,
                       .category = penumbra::PortErrorCategory::kPlatform,
                       .recovery = penumbra::RecoveryHint::kRecreate});
    return;
  }
  Reevaluate();
}

void PlaybackStateMachine::RebuildPort() {
  RefreshPosition();
  StopPort();
  ++port_generation_;
  absl::Status status = CreatePort();
  if (!status.ok()) {
    FailFatal(DetailForCreateFailure(status));
    return;
  }
  status = IssueSeek(position_);
  if (!status.ok()) {
    HandlePortFailure({.status = status,
                       .category = penumbra::PortErrorCategory::kPlatform,
                       .recovery = penumbra::RecoveryHint::kRecreate});
    return;
  }
  Reevaluate();
}

void PlaybackStateMachine::StopPort() {
  if (player_ == nullptr) {
    return;
  }
  FlushDroppedFrames();
  port_dropped_frames_ = 0;
  auto player = std::move(player_);
  auto dispatcher = std::move(dispatcher_);
  if (player->Stop().ok()) {
    dispatcher->Stop();
    return;
  }
  auto holder = std::make_shared<StopHolder>(StopHolder{
      .player = std::move(player), .dispatcher = std::move(dispatcher)});
  control_
      ->PostTask(
          [control = control_, holder = std::move(holder)]() mutable {
            RetryStop(control, std::move(holder));
          },
          kStopRetryDelay)
      .IgnoreError();
}

void PlaybackStateMachine::TearDownPipeline() {
  resolving_seek_ = false;
  buffer_starved_ = false;
  ++source_generation_;
  ++port_generation_;
  events_.SetDeliveryPaused(false);
  if (source_ != nullptr) {
    source_->Close();
    control_
        ->PostTask(
            [released = std::move(source_)]() mutable { released.reset(); },
            absl::ZeroDuration())
        .IgnoreError();
  }
  StopPort();
  tracks_.clear();
  store_.SetTracks({});
  port_state_ = PortState::kNone;
  rebuffering_ = false;
}

PlaybackStateMachine::TrackState* PlaybackStateMachine::FindTrack(
    uint32_t track_id) {
  auto it = std::ranges::find_if(tracks_, [track_id](const TrackState& track) {
    return track.track_id == track_id;
  });
  return it == tracks_.end() ? nullptr : &*it;
}

void PlaybackStateMachine::OnSourceTracks(
    const std::vector<umbra::player::AudioTrack>& audio,
    const std::vector<umbra::player::VideoTrack>& video) {
  assert(sequence_.CalledOnValidSequence());
  if (!opened_ || shut_down_ || error_.has_value()) {
    return;
  }
  description_.audio_tracks = audio;
  description_.video_tracks = video;
  events_.Wake();
}

void PlaybackStateMachine::OnSourceOpened(SourceDescription description) {
  assert(sequence_.CalledOnValidSequence());
  if (opened_ || error_.has_value() || network_ != NetworkState::kLoading) {
    return;
  }
  std::vector<penumbra::StreamConfig> usable;
  for (auto& stream : description.streams) {
    if (stream.info.type() != penumbra::StreamType::kText) {
      usable.push_back(std::move(stream));
    }
  }
  if (usable.empty()) {
    FailFatal(MakeDetail(base::ErrorCode::kCodecUnsupported,
                         {{"reason", "no playable stream"}}));
    return;
  }
  description_.streams = std::move(usable);
  delivery_accounting_.Reset(std::ranges::any_of(
      description_.streams, [](const penumbra::StreamConfig& stream) {
        return stream.info.type() == penumbra::StreamType::kVideo;
      }));
  description_.audio_tracks = std::move(description.audio_tracks);
  description_.video_tracks = std::move(description.video_tracks);
  description_.duration = description.duration;
  description_.seekable_range = description.seekable_range;
  duration_ = description.duration;
  const absl::Status status = CreatePort();
  if (!status.ok()) {
    FailFatal(DetailForCreateFailure(status));
    return;
  }
  source_ticket_ = ticket_;
  store_.SetTracks(description_.streams);
  for (const auto& stream : description_.streams) {
    tracks_.push_back({.track_id = stream.info.track_id,
                       .type = stream.info.type(),
                       .grant = 0,
                       .requested = 0,
                       .eos_written = false});
  }
  opened_ = true;
  if (duration_ != penumbra::MediaTime::Unknown()) {
    Fire(MediaEventType::kDurationChange);
  }
  if (std::ranges::any_of(
          description_.streams, [](const penumbra::StreamConfig& stream) {
            return stream.info.type() == penumbra::StreamType::kVideo;
          })) {
    Fire(MediaEventType::kResize);
  }
  SetReadyState(ReadyState::kHaveMetadata);
  UpdateState();
  if (default_start_position_.has_value()) {
    const penumbra::MediaTime start = *default_start_position_;
    const SeekMode mode = default_start_mode_;
    default_start_position_.reset();
    default_start_position_seconds_.reset();
    default_start_mode_ = SeekMode::kAccurate;
    RunSeek(start, mode);
    return;
  }
  Reevaluate();
}

void PlaybackStateMachine::OnSourceFailed(base::ErrorDetail detail) {
  assert(sequence_.CalledOnValidSequence());
  if (opened_ || network_ != NetworkState::kLoading) {
    return;
  }
  FailFatal(std::move(detail));
}

void PlaybackStateMachine::OnSourceDuration(penumbra::MediaTime duration) {
  assert(sequence_.CalledOnValidSequence());
  if (!opened_ || duration == duration_) {
    return;
  }
  duration_ = duration;
  PushTimeline();
  Fire(MediaEventType::kDurationChange);
  if (duration_.is_finite() && position_ > duration_) {
    RunSeek(duration_);
  }
}

void PlaybackStateMachine::OnSourceSeekableRange(
    std::optional<SeekableRange> range) {
  assert(sequence_.CalledOnValidSequence());
  if (!opened_) {
    return;
  }
  const bool changed = !SameSeekableRange(description_.seekable_range, range);
  description_.seekable_range = range;
  if (changed) {
    PushTimeline();
  }
}

penumbra::Timeline PlaybackStateMachine::CurrentTimeline() const {
  penumbra::Timeline timeline;
  timeline.duration = duration_;
  if (description_.seekable_range.has_value()) {
    timeline.seekable =
        penumbra::TimeRange{.start = description_.seekable_range->start,
                            .end = description_.seekable_range->end};
  }
  return timeline;
}

void PlaybackStateMachine::PushTimeline() {
  if (player_ == nullptr) {
    return;
  }
  const absl::Status status = player_->SetTimeline(CurrentTimeline());
  if (!status.ok()) {
    HandlePortFailure({.status = status,
                       .category = penumbra::PortErrorCategory::kPlatform,
                       .recovery = penumbra::RecoveryHint::kTransient});
  }
}

void PlaybackStateMachine::OnSourceSamples(
    penumbra::SeekTicket ticket, uint32_t track_id,
    std::vector<penumbra::EncodedSample> samples, SampleRenditions renditions) {
  assert(sequence_.CalledOnValidSequence());
  if (resolving_seek_ || ticket != source_ticket_ || player_ == nullptr ||
      samples.empty()) {
    return;
  }
  TrackState* track = FindTrack(track_id);
  if (track == nullptr || track->requested == 0 || !AcceptsSamples(*track) ||
      SourceEnded(track_id)) {
    return;
  }
  if (samples.size() > track->requested) {
    FailFatal(MakeDetail(base::ErrorCode::kPlayerInternal,
                         {{"source_error", "sample batch exceeds request"}}));
    return;
  }
  track->requested -= samples.size();
  if (store_.Replacing(track_id)) {
    if (!AppendReplacement(*track, std::move(samples), renditions)) {
      return;
    }
  } else {
    const absl::Status appended =
        store_.Append(track_id, std::move(samples), renditions);
    if (!appended.ok()) {
      FailFatal(MakeDetail(base::ErrorCode::kPlayerInternal,
                           {{"source_error", std::string(appended.message())},
                            {"track", std::to_string(track_id)}}));
      return;
    }
  }
  data_since_progress_ = true;
  data_since_stall_check_ = true;
  stalled_fired_ = false;
  if (!ServeGrant(*track)) {
    return;
  }
  Reevaluate();
}

void PlaybackStateMachine::OnSourceRenditionCap(
    penumbra::SeekTicket ticket, const std::optional<RenditionCap>& cap) {
  assert(sequence_.CalledOnValidSequence());
  if (ticket != source_ticket_ || !opened_ || shut_down_) {
    return;
  }
  ReportRenditionCap(cap);
}

void PlaybackStateMachine::ObserveOutputConditions(
    const penumbra::OutputConditions& reported) {
  if (output_conditions_.Observe(reported)) {
    ReportOutputConditions();
  }
}

void PlaybackStateMachine::ReportOutputConditions() {
  const penumbra::OutputConditions& current = output_conditions_.Current();
  if (current == reported_output_conditions_) {
    return;
  }
  reported_output_conditions_ = current;
  if (config_.on_metric) {
    config_.on_metric(observability::OutputConditionsUpdate{
        .display_width = current.display_width,
        .display_height = current.display_height,
        .overload_height = current.overload_height});
  }
}

void PlaybackStateMachine::ReportRenditionCap(
    const std::optional<RenditionCap>& cap) {
  if (cap == reported_rendition_cap_) {
    return;
  }
  reported_rendition_cap_ = cap;
  if (config_.on_metric) {
    config_.on_metric(observability::RenditionCapUpdate{
        .cap_height = cap.has_value() ? cap->height : 0,
        .reason = cap.has_value() ? cap->reason
                                  : player::RenditionCapReason::kDisplay});
  }
}

void PlaybackStateMachine::OnSourceMediaDelivered(penumbra::SeekTicket ticket,
                                                  uint32_t track_id,
                                                  const DeliveredMedia& media) {
  assert(sequence_.CalledOnValidSequence());
  if (ticket != source_ticket_ || !opened_ || !config_.on_metric ||
      shut_down_) {
    return;
  }
  for (const observability::MetricsEvent& event :
       delivery_accounting_.Account(track_id, media)) {
    config_.on_metric(event);
  }
}

bool PlaybackStateMachine::AppendReplacement(
    TrackState& track, std::vector<penumbra::EncodedSample> samples,
    SampleRenditions renditions) {
  RefreshPosition();
  const SwitchPolicy policy = CurrentSwitchPolicy();
  const absl::StatusOr<SampleStore::Splice> splice =
      store_.AppendReplacement(track.track_id, std::move(samples),
                               RecallFloor(position_, policy), renditions);
  if (!splice.ok()) {
    FailFatal(
        MakeDetail(base::ErrorCode::kPlayerInternal,
                   {{"source_error", std::string(splice.status().message())},
                    {"track_id", std::to_string(track.track_id)}}));
    return false;
  }
  if (!splice->joined) {
    return true;
  }
  if (splice->recalled || track.eos_written) {
    const absl::Status status =
        player_->TruncateTrack(ticket_, track.track_id, splice->at);
    track.grant = 0;
    track.eos_written = false;
    if (!status.ok()) {
      HandlePortFailure({.status = status,
                         .category = penumbra::PortErrorCategory::kPlatform,
                         .recovery = penumbra::RecoveryHint::kRecreate});
      return false;
    }
  }
  return true;
}

bool PlaybackStateMachine::ServeGrant(TrackState& track) {
  if (track.grant == 0 || track.eos_written || player_ == nullptr) {
    return true;
  }
  if (store_.HasUnread(track.track_id)) {
    std::vector<SampleRenditionChange> changes;
    const std::vector<penumbra::EncodedSample> samples =
        store_.Read(track.track_id, track.grant,
                    config_.evidence != nullptr ? &changes : nullptr);
    for (const auto& change : changes) {
      config_.evidence->Record(observability::RenditionEvidence(
          ticket_, track.track_id,
          change.time.is_finite() ? change.time.InMicroseconds()
                                  : penumbra::kEvidenceUnknown,
          change.index, change.bitrate));
    }
    track.grant = 0;
    const absl::Status status = player_->WriteSamples(
        ticket_, track.track_id,
        std::span<const penumbra::EncodedSample>(samples));
    if (!status.ok()) {
      HandlePortFailure(
          {.status = status,
           .category = penumbra::PortErrorCategory::kPlatform,
           .recovery = status.code() == absl::StatusCode::kUnimplemented
                           ? penumbra::RecoveryHint::kRecreate
                           : penumbra::RecoveryHint::kFatal});
      return false;
    }
    return true;
  }
  if (store_.AtEnd(track.track_id)) {
    const absl::Status status = player_->EndOfStream(ticket_, track.track_id);
    if (!status.ok()) {
      HandlePortFailure({.status = status,
                         .category = penumbra::PortErrorCategory::kPlatform,
                         .recovery = penumbra::RecoveryHint::kFatal});
      return false;
    }
    track.grant = 0;
    track.eos_written = true;
  }
  return true;
}

bool PlaybackStateMachine::SourceEnded(uint32_t track_id) const {
  const std::optional<SampleStore::TrackLevel> level = store_.Level(track_id);
  return level.has_value() && level->ended && !level->replacing;
}

bool PlaybackStateMachine::AllSourceTracksEnded() const {
  return std::ranges::all_of(tracks_, [this](const TrackState& track) {
    return SourceEnded(track.track_id);
  });
}

void PlaybackStateMachine::OnSourceEndOfStream(penumbra::SeekTicket ticket,
                                               uint32_t track_id) {
  assert(sequence_.CalledOnValidSequence());
  if (resolving_seek_ || ticket != source_ticket_ || player_ == nullptr) {
    return;
  }
  TrackState* track = FindTrack(track_id);
  if (track == nullptr ||
      (SourceEnded(track_id) && !store_.Replacing(track_id))) {
    return;
  }
  const absl::Status ended = store_.MarkEnded(track_id);
  track->requested = 0;
  if (ended.code() == absl::StatusCode::kAborted) {
    RefetchAtPosition();
    return;
  }
  data_since_progress_ = true;
  data_since_stall_check_ = true;
  stalled_fired_ = false;
  if (AllSourceTracksEnded() && !fetch_complete_) {
    fetch_complete_ = true;
    Fire(MediaEventType::kProgress);
    network_ = NetworkState::kIdle;
    Fire(MediaEventType::kSuspend);
  }
  if (!ServeGrant(*track)) {
    return;
  }
  Reevaluate();
}

void PlaybackStateMachine::OnSourceError(base::ErrorDetail detail) {
  assert(sequence_.CalledOnValidSequence());
  if (detail.severity == base::ErrorSeverity::kFatal) {
    FailFatal(std::move(detail));
  } else if (detail.severity == base::ErrorSeverity::kDegraded) {
    Fire(MediaEventType::kWarning, std::move(detail));
  }
}

void PlaybackStateMachine::OnPortEvent(penumbra::PlayerEvent event) {
  assert(sequence_.CalledOnValidSequence());
  if (shut_down_ || player_ == nullptr || event.ticket != ticket_) {
    return;
  }
  if (const auto* request = std::get_if<penumbra::NeedsData>(&event.detail)) {
    OnNeedsData(*request);
  } else if (const auto* change =
                 std::get_if<penumbra::StateChanged>(&event.detail)) {
    OnPortState(*change);
  } else if (const auto* failure =
                 std::get_if<penumbra::PortError>(&event.detail)) {
    HandlePortFailure(*failure);
  }
}

void PlaybackStateMachine::OnNeedsData(const penumbra::NeedsData& request) {
  TrackState* track = FindTrack(request.track_id);
  if (resolving_seek_ || track == nullptr || track->eos_written ||
      source_ == nullptr) {
    return;
  }
  track->grant = request.max_samples;
  if (ServeGrant(*track)) {
    FillTracks();
  }
}

std::int64_t PlaybackStateMachine::FillGoalLimitMs() const {
  if (preload_ == player::Preload::kAuto || autoplay_ || !paused_ ||
      !can_autoplay_) {
    return std::numeric_limits<std::int64_t>::max();
  }
  return EnoughThresholdMs();
}

void PlaybackStateMachine::EvictBehindPlayhead() {
  static_cast<void>(store_.EvictBefore(buffer_manager_.BackCutoff(position_)));
}

bool PlaybackStateMachine::WantsSamples(const TrackState& track,
                                        const SampleStore::TrackLevel& level,
                                        std::int64_t goal_limit) {
  std::uint64_t bytes = store_.Bytes(track.type);
  if (!buffer_manager_.WithinBudget(track.type, bytes)) {
    static_cast<void>(store_.EvictBefore(position_));
    bytes = store_.Bytes(track.type);
  }
  if (level.replacing) {
    return buffer_manager_.WithinBudget(track.type, bytes);
  }
  return buffer_manager_.CanFetch(track.type, position_, level.buffered_end,
                                  bytes, goal_limit);
}

void PlaybackStateMachine::FillTracks() {
  if (filling_) {
    fill_again_ = true;
    return;
  }
  filling_ = true;
  do {
    fill_again_ = false;
    if (shut_down_ || !opened_ || deferred_open_ || error_.has_value() ||
        source_ == nullptr || player_ == nullptr || resolving_seek_) {
      break;
    }
    RefreshPosition();
    EvictBehindPlayhead();
    const std::int64_t goal_limit = FillGoalLimitMs();
    for (TrackState& track : tracks_) {
      if (track.requested != 0 || !AcceptsSamples(track)) {
        continue;
      }
      const std::optional<SampleStore::TrackLevel> level =
          store_.Level(track.track_id);
      if (!level.has_value() || (level->ended && !level->replacing)) {
        continue;
      }
      if (!WantsSamples(track, *level, goal_limit)) {
        continue;
      }
      track.requested = config_.fetch_batch_samples;
      source_->RequestSamples(source_ticket_, track.track_id,
                              config_.fetch_batch_samples);
      if (shut_down_ || error_.has_value() || source_ == nullptr) {
        break;
      }
    }
  } while (fill_again_);
  filling_ = false;
  UpdateTimers();
}

void PlaybackStateMachine::OnMemoryPressure(penumbra::MemoryPressure pressure) {
  assert(sequence_.CalledOnValidSequence());
  if (shut_down_) {
    return;
  }
  RefreshPosition();
  buffer_manager_.SetMemoryPressure(pressure);
  memory_profile_.SetMemoryPressure(pressure);
  EvictBehindPlayhead();
  FillTracks();
}

void PlaybackStateMachine::OnPortState(const penumbra::StateChanged& change) {
  if (resolving_seek_ || change.track_id.has_value()) {
    return;
  }
  switch (change.state) {
    case penumbra::PlayerState::kReady:
      if (port_state_ != PortState::kEnded) {
        port_state_ = PortState::kReady;
      }
      break;
    case penumbra::PlayerState::kStarved:
      if (port_state_ == PortState::kPresenting) {
        port_state_ = PortState::kStarved;
        rebuffering_ = true;
      }
      break;
    case penumbra::PlayerState::kPresenting:
      port_state_ = PortState::kPresenting;
      rebuffering_ = false;
      break;
    case penumbra::PlayerState::kEndOfStream:
      port_state_ = PortState::kEnded;
      if (seeking_) {
        Reevaluate();
      }
      HandleEndOfPlayback();
      return;
  }
  Reevaluate();
}

void PlaybackStateMachine::HandlePortFailure(const penumbra::PortError& error) {
  switch (error.recovery) {
    case penumbra::RecoveryHint::kTransient:
      return;
    case penumbra::RecoveryHint::kRecreate:
      if (player_ == nullptr || shut_down_ || error_.has_value()) {
        return;
      }
      RefreshPosition();
      if (recreated_at_.has_value() &&
          MovedBy(position_, *recreated_at_, config_.recreate_progress_ms)) {
        recreate_attempts_ = 0;
      }
      recreated_at_ = position_;
      if (++recreate_attempts_ > config_.max_recreate_attempts) {
        const auto fallback =
            error.category == penumbra::PortErrorCategory::kCapability
                ? base::ErrorCode::kCapabilityChanged
                : CodeForCategory(error.category);
        FailFatal(DetailForStatus(error.status, fallback));
        return;
      }
      RebuildPort();
      return;
    case penumbra::RecoveryHint::kFatal:
      FailFatal(DetailForStatus(error.status, CodeForCategory(error.category)));
      return;
  }
}

void PlaybackStateMachine::FailFatal(base::ErrorDetail detail) {
  if (shut_down_ || error_.has_value()) {
    return;
  }
  const bool before_metadata = ready_ == ReadyState::kHaveNothing;
  const MediaErrorCode code = before_metadata ? MediaErrorCode::kSrcNotSupported
                                              : MediaErrorFor(detail);
  TearDownPipeline();
  error_ = MediaError{.code = code, .detail = detail};
  network_ = before_metadata ? NetworkState::kNoSource : NetworkState::kIdle;
  Fire(MediaEventType::kError, detail);
  if (before_metadata) {
    CompletePendingPlays(PlayResultCode::kNotSupported, detail);
  }
  UpdateState();
}

}
