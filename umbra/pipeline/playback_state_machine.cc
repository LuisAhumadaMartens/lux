#include "umbra/pipeline/playback_state_machine.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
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
#include "absl/time/time.h"
#include "penumbra/interface/callback_dispatcher.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/interface/task_runner.h"
#include "umbra/base/error_catalogue.h"
#include "umbra/base/error_detail.h"
#include "umbra/base/status.h"
#include "umbra/pipeline/buffer_manager.h"
#include "umbra/pipeline/media_events.h"
#include "umbra/pipeline/memory_profile.h"
#include "umbra/pipeline/playback_state.h"
#include "umbra/pipeline/sample_source.h"
#include "umbra/player/media_error.h"
#include "umbra/player/media_state.h"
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
        machine->player_ == nullptr || machine->ticket_ != ticket) {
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
        machine->error_.has_value() || machine->ticket_ != ticket) {
      return std::nullopt;
    }
    return machine->paused_ ? 0.0 : machine->playback_rate_;
  }

  [[nodiscard]] bool TakeBufferStarvation(
      penumbra::SeekTicket ticket) override {
    PlaybackStateMachine* machine = Live();
    if (machine == nullptr || machine->shut_down_ ||
        machine->ticket_ != ticket) {
      return false;
    }
    return std::exchange(machine->buffer_starved_, false);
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

  void OnEndOfStream(penumbra::SeekTicket ticket, uint32_t track_id) override {
    if (PlaybackStateMachine* machine = Live()) {
      machine->OnSourceEndOfStream(ticket, track_id);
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
  BufferManager::Config profile_buffer = memory_profile_.BufferConfig();
  if (memory_profile_.IsLowMemory()) {
    profile_buffer.forward_goal_ms = std::min(profile_buffer.forward_goal_ms,
                                              config_.buffer.forward_goal_ms);
    profile_buffer.back_goal_ms =
        std::min(profile_buffer.back_goal_ms, config_.buffer.back_goal_ms);
    profile_buffer.video_max_bytes = std::min(profile_buffer.video_max_bytes,
                                              config_.buffer.video_max_bytes);
    profile_buffer.audio_max_bytes = std::min(profile_buffer.audio_max_bytes,
                                              config_.buffer.audio_max_bytes);
  }
  profile_buffer.start_threshold_ms = config_.buffer.start_threshold_ms;
  profile_buffer.rebuffer_threshold_ms = config_.buffer.rebuffer_threshold_ms;
  config_.buffer = profile_buffer;
  static_cast<void>(buffer_manager_.SetConfig(profile_buffer));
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
  penumbra::MediaTime end = penumbra::MediaTime::Infinite();
  for (const TrackState& track : tracks_) {
    penumbra::MediaTime track_end = track.buffered_end;
    if (track.eos_written) {
      track_end = duration_.is_finite() ? duration_ : track_end;
    }
    if (!track_end.is_finite()) {
      return std::nullopt;
    }
    end = std::min(end, track_end);
  }
  if (!end.is_finite() || end <= buffered_start_) {
    return std::nullopt;
  }
  return BufferedRange{.start = buffered_start_, .end = end};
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

bool PlaybackStateMachine::Fetching() const {
  if (network_ != NetworkState::kLoading || fetch_complete_ || deferred_open_ ||
      error_.has_value()) {
    return false;
  }
  if (!opened_) {
    return true;
  }
  return std::ranges::any_of(tracks_, [](const TrackState& track) {
    return (track.grant > 0 || track.source_grant > 0) && !track.eos_written;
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
  refill_armed_ = false;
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
  if (!refill_armed_ && !paused_ && !playback_ended_ && !error_.has_value() &&
      HasDeferredGrant()) {
    refill_armed_ = true;
    ArmTimer(TimerKind::kRefill, absl::Milliseconds(kRefillIntervalMs));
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
        if (!events_.HasPending(MediaEventType::kTimeUpdate)) {
          Fire(MediaEventType::kTimeUpdate);
        }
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
    case TimerKind::kRefill:
      refill_armed_ = false;
      ServiceDeferredGrants();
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
  return source_ != nullptr && source_->SelectAudioTrack(id);
}

bool PlaybackStateMachine::SelectVideoTrack(std::string_view id) {
  assert(sequence_.CalledOnValidSequence());
  return source_ != nullptr && source_->SelectVideoTrack(id);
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
  buffer_manager_.Clear();
  error_.reset();
  ready_ = ReadyState::kHaveNothing;
  opened_ = false;
  prerolled_ = false;
  loaded_data_fired_ = false;
  fetch_complete_ = false;
  seeking_ = false;
  playback_ended_ = false;
  underflowed_ = false;
  port_state_ = PortState::kNone;
  applied_rate_ = 0.0;
  position_ = penumbra::MediaTime::Zero();
  buffered_start_ = penumbra::MediaTime::Zero();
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
  fetch_complete_ = false;
  if (network_ == NetworkState::kIdle) {
    network_ = NetworkState::kLoading;
  }
  if (!was_seeking) {
    Fire(MediaEventType::kSeeking);
  }
  if (player_ != nullptr) {
    const absl::Status status = IssueSeek(target, mode);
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
  if (port_state_ == PortState::kNone) {
    return ReadyState::kHaveMetadata;
  }
  if (underflowed_ || port_state_ == PortState::kStarved) {
    return ReadyState::kHaveCurrentData;
  }
  penumbra::TimeDelta ahead = penumbra::TimeDelta::Infinite();
  for (const TrackState& track : tracks_) {
    if (track.eos_written) {
      continue;
    }
    const penumbra::TimeDelta buffered = track.buffered_end.is_finite()
                                             ? track.buffered_end - position_
                                             : penumbra::TimeDelta::Zero();
    ahead = std::min(ahead, buffered);
  }
  ahead = std::max(ahead, penumbra::TimeDelta::Zero());
  const std::int64_t future_ms = std::max<std::int64_t>(
      config_.preroll_ms, prerolled_ ? config_.buffer.rebuffer_threshold_ms
                                     : config_.buffer.start_threshold_ms);
  const auto future = penumbra::TimeDelta::FromMilliseconds(future_ms);
  const auto enough = penumbra::TimeDelta::FromMilliseconds(
      std::max<std::int64_t>(int64_t{config_.preroll_ms} * 2, future_ms));
  if (ahead >= enough) {
    return ReadyState::kHaveEnoughData;
  }
  if (ahead >= future) {
    return ReadyState::kHaveFutureData;
  }
  return ReadyState::kHaveCurrentData;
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
}

void PlaybackStateMachine::RefreshPosition() {
  if (player_ == nullptr || playback_ended_ || seeking_ || error_.has_value()) {
    return;
  }
  const auto snapshot = player_->GetSnapshot();
  if (snapshot.ok() && snapshot->media_time.is_finite()) {
    position_ = std::max(snapshot->media_time, penumbra::MediaTime::Zero());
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
  if ((desired > 0.0) != (applied_rate_ > 0.0)) {
    ++outstanding_state_events_;
  }
  applied_rate_ = desired;
  rate_changed_since_presenting_ = true;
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
  applied_rate_ = 0.0;
  outstanding_state_events_ = 0;
  rate_changed_since_presenting_ = true;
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

absl::Status PlaybackStateMachine::IssueSeek(penumbra::MediaTime position,
                                             SeekMode mode) {
  const penumbra::SeekTicket next = ticket_ + 1;
  absl::Status status = dispatcher_->AdvanceTicket(next);
  if (!status.ok()) {
    return status;
  }
  ticket_ = next;
  outstanding_state_events_ = 0;
  SeekPoint point{.presentation_time = position, .decode_time = position};
  if (source_ != nullptr) {
    point = source_->ResolveSeek(position, mode, config_.fast_seek_snap);
  }
  if (!point.presentation_time.is_finite() || !point.decode_time.is_finite() ||
      point.decode_time > point.presentation_time) {
    return absl::InternalError("source returned an invalid seek point");
  }
  position_ = point.presentation_time;
  status = player_->Seek(next, point.presentation_time);
  if (!status.ok()) {
    return status;
  }
  if (source_ != nullptr) {
    source_->Seek(next, point.decode_time);
  }
  ResetTracks(point.presentation_time);
  buffer_manager_.SetStreams(description_.streams);
  port_state_ = PortState::kNone;
  underflowed_ = false;
  return absl::OkStatus();
}

void PlaybackStateMachine::ResetTracks(penumbra::MediaTime position) {
  buffered_start_ = position;
  for (TrackState& track : tracks_) {
    track.buffered_end = position;
    track.eos_written = false;
    track.source_ended = false;
    track.grant = 0;
    track.source_grant = 0;
    track.deferred_grant = 0;
    track.pending_samples.clear();
  }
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
  port_state_ = PortState::kNone;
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
  description_.audio_tracks = std::move(description.audio_tracks);
  description_.video_tracks = std::move(description.video_tracks);
  buffer_manager_.SetStreams(description_.streams);
  description_.duration = description.duration;
  description_.seekable_range = description.seekable_range;
  const absl::Status status = CreatePort();
  if (!status.ok()) {
    FailFatal(DetailForCreateFailure(status));
    return;
  }
  duration_ = description.duration;
  buffered_start_ = position_;
  for (const auto& stream : description_.streams) {
    tracks_.push_back({.track_id = stream.info.track_id,
                       .buffered_end = position_,
                       .eos_written = false,
                       .source_ended = false,
                       .grant = 0,
                       .source_grant = 0,
                       .deferred_grant = 0,
                       .pending_samples = {}});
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
  description_.seekable_range = range;
}

void PlaybackStateMachine::OnSourceSamples(
    penumbra::SeekTicket ticket, uint32_t track_id,
    std::vector<penumbra::EncodedSample> samples) {
  assert(sequence_.CalledOnValidSequence());
  if (ticket != ticket_ || player_ == nullptr || samples.empty()) {
    return;
  }
  TrackState* track = FindTrack(track_id);
  if (track == nullptr || track->source_grant == 0 || track->eos_written ||
      track->source_ended) {
    return;
  }
  if (samples.size() > track->source_grant) {
    FailFatal(MakeDetail(base::ErrorCode::kPlayerInternal,
                         {{"source_error", "sample batch exceeds grant"}}));
    return;
  }
  track->source_grant -= samples.size();
  track->pending_samples.insert(track->pending_samples.end(),
                                std::make_move_iterator(samples.begin()),
                                std::make_move_iterator(samples.end()));
  if (track->grant != 0) {
    static_cast<void>(WritePendingSamples(*track));
  }
}

bool PlaybackStateMachine::WritePendingSamples(TrackState& track) {
  const size_t count = std::min(track.grant, track.pending_samples.size());
  const auto end =
      track.pending_samples.begin() + static_cast<std::ptrdiff_t>(count);
  std::vector<penumbra::EncodedSample> samples(
      std::make_move_iterator(track.pending_samples.begin()),
      std::make_move_iterator(end));
  track.pending_samples.erase(track.pending_samples.begin(), end);
  const absl::Status status =
      player_->WriteSamples(ticket_, track.track_id,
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
  track.grant = 0;
  buffer_manager_.RecordSamples(samples);
  data_since_progress_ = true;
  data_since_stall_check_ = true;
  stalled_fired_ = false;
  underflowed_ = false;
  for (const auto& sample : samples) {
    const auto start =
        penumbra::ToMediaTime(sample.pts, penumbra::Rounding::kNearest);
    if (!start.has_value() || !start->is_finite()) {
      continue;
    }
    penumbra::MediaTime end = *start;
    const auto length =
        penumbra::ToTimeDelta(sample.duration, penumbra::Rounding::kNearest);
    if (length.has_value() && length->is_finite()) {
      end = end + *length;
    }
    if (!track.buffered_end.is_finite() || end > track.buffered_end) {
      track.buffered_end = end;
    }
  }
  Reevaluate();
  return true;
}

void PlaybackStateMachine::OnSourceEndOfStream(penumbra::SeekTicket ticket,
                                               uint32_t track_id) {
  assert(sequence_.CalledOnValidSequence());
  if (ticket != ticket_ || player_ == nullptr) {
    return;
  }
  TrackState* track = FindTrack(track_id);
  if (track == nullptr || track->eos_written) {
    return;
  }
  track->source_ended = true;
  track->source_grant = 0;
  if (track->grant != 0 && !track->pending_samples.empty()) {
    static_cast<void>(WritePendingSamples(*track));
    return;
  }
  if (track->grant == 0 || !track->pending_samples.empty()) {
    return;
  }
  const absl::Status status = player_->EndOfStream(ticket_, track_id);
  if (!status.ok()) {
    HandlePortFailure({.status = status,
                       .category = penumbra::PortErrorCategory::kPlatform,
                       .recovery = penumbra::RecoveryHint::kFatal});
    return;
  }
  track->grant = 0;
  data_since_progress_ = true;
  data_since_stall_check_ = true;
  stalled_fired_ = false;
  track->eos_written = true;
  const bool all_written = std::ranges::all_of(
      tracks_,
      [](const TrackState& candidate) { return candidate.eos_written; });
  if (all_written && !fetch_complete_) {
    fetch_complete_ = true;
    Fire(MediaEventType::kProgress);
    network_ = NetworkState::kIdle;
    Fire(MediaEventType::kSuspend);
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
  if (track == nullptr || track->eos_written || source_ == nullptr) {
    return;
  }
  if (track->source_ended || !track->pending_samples.empty() ||
      track->source_grant != 0) {
    track->grant = request.max_samples;
    if (!track->pending_samples.empty()) {
      static_cast<void>(WritePendingSamples(*track));
    } else if (track->source_ended) {
      OnSourceEndOfStream(ticket_, request.track_id);
    }
    return;
  }
  if (!GrantFetch(*track, request.max_samples)) {
    track->deferred_grant = request.max_samples;
    UpdateTimers();
  }
}

bool PlaybackStateMachine::GrantFetch(TrackState& track, size_t max_samples) {
  RefreshPosition();
  static_cast<void>(buffer_manager_.EvictBehind(position_));
  if (!buffer_manager_.CanFetch(track.track_id, position_, track.buffered_end,
                                1000)) {
    return false;
  }
  track.deferred_grant = 0;
  track.grant = max_samples;
  track.source_grant = max_samples;
  UpdateTimers();
  source_->RequestSamples(ticket_, track.track_id, max_samples);
  return true;
}

bool PlaybackStateMachine::HasDeferredGrant() const {
  return std::ranges::any_of(tracks_, [](const TrackState& track) {
    return track.deferred_grant != 0 && !track.eos_written;
  });
}

void PlaybackStateMachine::ServiceDeferredGrants() {
  if (paused_) {
    return;
  }
  std::vector<uint32_t> waiting;
  for (const TrackState& track : tracks_) {
    if (track.deferred_grant != 0 && !track.eos_written) {
      waiting.push_back(track.track_id);
    }
  }
  for (const uint32_t track_id : waiting) {
    if (source_ == nullptr || player_ == nullptr || error_.has_value()) {
      return;
    }
    TrackState* track = FindTrack(track_id);
    if (track != nullptr && track->deferred_grant != 0 && !track->eos_written) {
      static_cast<void>(GrantFetch(*track, track->deferred_grant));
    }
  }
}

void PlaybackStateMachine::OnMemoryPressure(penumbra::MemoryPressure pressure) {
  assert(sequence_.CalledOnValidSequence());
  if (shut_down_) {
    return;
  }
  RefreshPosition();
  buffer_manager_.SetMemoryPressure(pressure);
  memory_profile_.SetMemoryPressure(pressure);
  static_cast<void>(buffer_manager_.EvictBehind(position_));
}

void PlaybackStateMachine::OnPortState(const penumbra::StateChanged& change) {
  if (change.track_id.has_value()) {
    return;
  }
  switch (change.state) {
    case penumbra::PlayerState::kReady:
      if (outstanding_state_events_ > 0) {
        --outstanding_state_events_;
      } else if (port_state_ == PortState::kPresenting && applied_rate_ > 0.0 &&
                 !rate_changed_since_presenting_ && !paused_) {
        underflowed_ = true;
      }
      if (port_state_ != PortState::kEnded) {
        port_state_ = PortState::kReady;
      }
      break;
    case penumbra::PlayerState::kStarved:
      if (port_state_ == PortState::kPresenting) {
        port_state_ = PortState::kStarved;
      }
      break;
    case penumbra::PlayerState::kPresenting:
      outstanding_state_events_ = std::max(outstanding_state_events_ - 1, 0);
      port_state_ = PortState::kPresenting;
      rate_changed_since_presenting_ = false;
      recreate_attempts_ = 0;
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
