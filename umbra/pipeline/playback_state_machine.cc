#include "umbra/pipeline/playback_state_machine.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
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
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "penumbra/interface/callback_dispatcher.h"
#include "penumbra/interface/decoder_types.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/evidence.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/interface/stream_provider.h"
#include "penumbra/interface/task_runner.h"
#include "penumbra/interface/url_player.h"
#include "penumbra/interface/url_player_types.h"
#include "umbra/base/error_catalogue.h"
#include "umbra/base/error_detail.h"
#include "umbra/base/status.h"
#include "umbra/base/time_ticks.h"
#include "umbra/base/url_redactor.h"
#include "umbra/demux/demuxer.h"
#include "umbra/observability/category.h"
#include "umbra/observability/evidence_format.h"
#include "umbra/observability/metrics.h"
#include "umbra/observability/trace.h"
#include "umbra/pipeline/buffer_manager.h"
#include "umbra/pipeline/live_latency_controller.h"
#include "umbra/pipeline/live_timeline.h"
#include "umbra/pipeline/media_events.h"
#include "umbra/pipeline/memory_profile.h"
#include "umbra/pipeline/playback_state.h"
#include "umbra/pipeline/producer_clock.h"
#include "umbra/pipeline/sample_rendition.h"
#include "umbra/pipeline/sample_source.h"
#include "umbra/pipeline/sample_store.h"
#include "umbra/pipeline/stream_configuration.h"
#include "umbra/pipeline/track_switch.h"
#include "umbra/pipeline/url_player_emulation.h"
#include "umbra/pipeline/url_player_emulation_table.h"
#include "umbra/player/media_error.h"
#include "umbra/player/media_state.h"
#include "umbra/player/statistics.h"
#include "umbra/player/tracks.h"

namespace umbra::pipeline {
namespace {

constexpr absl::Duration kStopRetryDelay = absl::Milliseconds(10);
constexpr int kMaxLiveRebuffers = 1024;

std::int64_t SampleFlowId(std::uint32_t track_id,
                          const penumbra::EncodedSample& sample) {
  const std::optional<penumbra::MediaTime> time =
      penumbra::ToMediaTime(sample.pts, penumbra::Rounding::kNearest);
  const std::int64_t micros =
      time.has_value() && time->is_finite() ? time->InMicroseconds() : 0;
  return (static_cast<std::int64_t>(track_id) << 40) ^ micros;
}

void TraceSampleFlows(std::uint32_t track_id,
                      std::span<const penumbra::EncodedSample> samples,
                      bool begin) {
  if (!observability::TraceEnabled(observability::Category::kDemux)) {
    return;
  }
  for (const penumbra::EncodedSample& sample : samples) {
    if (begin) {
      LUX_TRACE_FLOW_BEGIN(kDemux, "sample", SampleFlowId(track_id, sample));
    } else {
      LUX_TRACE_FLOW_STEP(kDemux, "sample", SampleFlowId(track_id, sample));
    }
  }
}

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

std::string Milliseconds(penumbra::MediaTime time) {
  return absl::StrCat(time.InMicroseconds() / 1000);
}

std::string_view BehindWindowPolicyName(LiveBehindWindowRecovery recovery) {
  switch (recovery) {
    case LiveBehindWindowRecovery::kSeekToWindowStart:
      return "seek_to_window_start";
    case LiveBehindWindowRecovery::kSeekToLive:
      return "seek_to_live";
    case LiveBehindWindowRecovery::kError:
      return "error";
  }
  return "error";
}

base::ErrorDetail DetailForStatus(const absl::Status& status,
                                  base::ErrorCode fallback) {
  auto payload = base::GetErrorDetail(status);
  if (payload.ok() && payload->has_value()) {
    return **payload;
  }
  return MakeDetail(
      fallback,
      {{"port_status", std::string(absl::StatusCodeToString(status.code()))},
       {"port_message", base::UrlRedactor{}.RedactText(status.message())}});
}

bool RefusesStart(const penumbra::PortError& error) {
  return error.category == penumbra::PortErrorCategory::kPlatform &&
         error.status.code() == absl::StatusCode::kPermissionDenied;
}

base::ErrorCode CodeForCategory(penumbra::PortErrorCategory category,
                                absl::StatusCode status) {
  switch (category) {
    case penumbra::PortErrorCategory::kDecode:
      return base::ErrorCode::kMediaCorrupt;
    case penumbra::PortErrorCategory::kCapability:
      return base::ErrorCode::kCodecUnsupported;
    case penumbra::PortErrorCategory::kOutput:
    case penumbra::PortErrorCategory::kPlatform:
      return base::ErrorCode::kPlayerInternal;
    case penumbra::PortErrorCategory::kNetwork:
      switch (status) {
        case absl::StatusCode::kDeadlineExceeded:
          return base::ErrorCode::kNetworkTimeout;
        case absl::StatusCode::kPermissionDenied:
        case absl::StatusCode::kUnauthenticated:
          return base::ErrorCode::kNetworkAccessDenied;
        case absl::StatusCode::kNotFound:
          return base::ErrorCode::kSourceNotFound;
        default:
          return base::ErrorCode::kNetworkRequestFailed;
      }
    case penumbra::PortErrorCategory::kSource:
      switch (status) {
        case absl::StatusCode::kUnimplemented:
          return base::ErrorCode::kSourceTypeUnsupported;
        case absl::StatusCode::kDataLoss:
          return base::ErrorCode::kMediaCorrupt;
        default:
          return base::ErrorCode::kManifestInvalid;
      }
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

penumbra::PlaybackRateSupport UsablePlaybackRates(
    const penumbra::PlaybackRateSupport& declared) {
  const bool usable = declared.minimum >= 0.0 && declared.minimum <= 1.0 &&
                      declared.maximum >= 1.0 &&
                      std::isfinite(declared.maximum) && declared.step >= 0.0 &&
                      std::isfinite(declared.step);
  if (usable) {
    return declared;
  }
  return {.minimum = 1.0, .maximum = 1.0, .step = 0.0};
}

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
  std::unique_ptr<penumbra::PlaybackControl> player;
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

  void OnLiveTimelineChanged(std::optional<LiveTimeline> timeline) override {
    if (PlaybackStateMachine* machine = Live()) {
      machine->OnSourceLiveTimeline(timeline);
    }
  }

  void OnProducerReference(const ProducerReference& reference) override {
    if (PlaybackStateMachine* machine = Live()) {
      machine->OnSourceProducerReference(reference);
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
    return machine != nullptr;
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
  url_provider_ = dynamic_cast<penumbra::UrlPlayerProvider*>(&factory_);
  if (port_ != nullptr) {
    buffer_manager_.SetPortBudgets(port_->GetBufferBudgets());
  }
  if (port_ != nullptr && config_.observe_memory_pressure) {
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
  EndQoeSession();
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

penumbra::MediaTime PlaybackStateMachine::PresentationTime() const {
  assert(sequence_.CalledOnValidSequence());
  if (Control() != nullptr && !seeking_ && !playback_ended_ && !error_) {
    const auto snapshot = Control()->GetSnapshot();
    if (snapshot.ok() && snapshot->media_time.is_finite()) {
      return snapshot->media_time;
    }
  }
  return position_;
}

std::optional<PlaybackStateMachine::BufferedRange>
PlaybackStateMachine::GetBufferedRange() const {
  if (opened_ && url_source_.has_value()) {
    if (!url_description_.has_value()) {
      return std::nullopt;
    }
    for (const penumbra::TimeRange& range : url_description_->buffered) {
      if (range.start.is_finite() && range.end.is_finite() &&
          range.end > range.start && position_ >= range.start &&
          position_ <= range.end) {
        return BufferedRange{.start = range.start, .end = range.end};
      }
    }
    return std::nullopt;
  }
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
                          .track_id = {},
                          .drm_session = std::nullopt});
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
  if (url_source_.has_value()) {
    return port_state_ == PortState::kStarved;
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
  if (shut_down_ || output_released_) {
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
  if (!stall_armed_ && (Fetching() || UrlLoadIdle())) {
    stall_armed_ = true;
    ArmTimer(TimerKind::kStalled, absl::Milliseconds(kStalledAfterMs));
  }
}

bool PlaybackStateMachine::UrlLoadIdle() const {
  return url_source_.has_value() && opened_ &&
         network_ == NetworkState::kLoading && !fetch_complete_ &&
         !deferred_open_ && !error_.has_value() &&
         port_state_ != PortState::kStarved;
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
        EvaluateLive();
        UpdateLiveCatchUp();
        ReportTransportStatistics();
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
      } else if (UrlLoadIdle() && !data_since_stall_check_) {
        network_ = NetworkState::kIdle;
        Fire(MediaEventType::kSuspend);
        UpdateState();
      }
      data_since_stall_check_ = false;
      break;
  }
  UpdateTimers();
}

void PlaybackStateMachine::ResumeDeferredOpen() {
  if (!deferred_open_ || (source_ == nullptr && !url_source_.has_value())) {
    return;
  }
  deferred_open_ = false;
  network_ = NetworkState::kLoading;
  if (url_source_.has_value()) {
    OpenUrlPlayer();
    return;
  }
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
  Fire(MediaEventType::kPlaying);
  if (!AwaitingPortStart()) {
    CompletePendingPlays(PlayResultCode::kOk, std::nullopt);
  }
}

bool PlaybackStateMachine::AwaitingPortStart() const {
  return port_may_refuse_start_ && !port_start_confirmed_;
}

void PlaybackStateMachine::ConfirmPortStart() {
  if (!AwaitingPortStart() || applied_rate_ <= 0.0) {
    return;
  }
  port_start_confirmed_ = true;
  CompletePendingPlays(PlayResultCode::kOk, std::nullopt);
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

void PlaybackStateMachine::SetDisplaySettings(
    const penumbra::DisplaySettings& display) {
  assert(sequence_.CalledOnValidSequence());
  if (shut_down_ || display_settings_ == display) {
    return;
  }
  display_settings_ = display;
  if (Control() != nullptr) {
    static_cast<void>(Control()->SetDisplaySettings(display));
  }
}

void PlaybackStateMachine::SetAudioSessionSettings(
    const penumbra::AudioSessionSettings& settings) {
  assert(sequence_.CalledOnValidSequence());
  if (shut_down_ || audio_session_settings_ == settings) {
    return;
  }
  audio_session_settings_ = settings;
  if (Control() != nullptr) {
    static_cast<void>(Control()->SetAudioSessionSettings(settings));
  }
}

void PlaybackStateMachine::SetEnqueueAhead(penumbra::TimeDelta enqueue_ahead) {
  assert(sequence_.CalledOnValidSequence());
  enqueue_ahead_ = enqueue_ahead;
}

void PlaybackStateMachine::SetSampleDecryptor(SampleDecryptor decryptor) {
  assert(sequence_.CalledOnValidSequence());
  decryptor_ = std::move(decryptor);
}

void PlaybackStateMachine::SetSampleKeyGate(SampleStore::SampleGate gate) {
  assert(sequence_.CalledOnValidSequence());
  key_gate_ = std::move(gate);
}

void PlaybackStateMachine::OnDecryptionKeysChanged() {
  assert(sequence_.CalledOnValidSequence());
  if (shut_down_ || resolving_seek_ || player_ == nullptr) {
    return;
  }
  for (TrackState& track : tracks_) {
    if (!ServeGrant(track)) {
      return;
    }
  }
  FillTracks();
  Reevaluate();
}

void PlaybackStateMachine::FailDecryption(base::ErrorDetail detail) {
  assert(sequence_.CalledOnValidSequence());
  if (shut_down_) {
    return;
  }
  FailFatal(std::move(detail));
}

void PlaybackStateMachine::BeginLoad() {
  AbortAndReset();
  can_autoplay_ = true;
  recreate_attempts_ = 0;
  recreated_at_.reset();
  ++no_source_generation_;
}

void PlaybackStateMachine::ScheduleSelection(
    std::function<void(PlaybackStateMachine&)> select) {
  network_ = NetworkState::kNoSource;
  UpdateState();
  events_.SetDeliveryPaused(true);
  const absl::Status status = control_->PostTask(
      [anchor = anchor_, generation = source_generation_,
       select = std::move(select)] {
        auto* machine = anchor->machine;
        if (machine != nullptr && machine->source_generation_ == generation) {
          select(*machine);
        }
      },
      absl::ZeroDuration());
  if (!status.ok()) {
    FailFatal(DetailForStatus(status, base::ErrorCode::kPlayerInternal));
  }
}

void PlaybackStateMachine::Load(SourceFactory resolve_source) {
  assert(sequence_.CalledOnValidSequence());
  if (shut_down_) {
    return;
  }
  BeginLoad();
  if (!resolve_source) {
    SetNoSourceForCurrentTask();
    return;
  }
  ScheduleSelection(
      [resolve = std::move(resolve_source)](PlaybackStateMachine& machine) {
        machine.SelectResource(resolve);
      });
}

void PlaybackStateMachine::LoadUrl(UrlSource source) {
  assert(sequence_.CalledOnValidSequence());
  if (shut_down_) {
    return;
  }
  BeginLoad();
  url_source_ = std::move(source);
  ScheduleSelection(
      [](PlaybackStateMachine& machine) { machine.SelectUrlResource(); });
}

void PlaybackStateMachine::FailLoad(base::ErrorDetail detail) {
  assert(sequence_.CalledOnValidSequence());
  if (shut_down_) {
    return;
  }
  BeginLoad();
  ScheduleSelection(
      [detail = std::move(detail)](PlaybackStateMachine& machine) mutable {
        machine.events_.SetDeliveryPaused(false);
        machine.network_ = NetworkState::kLoading;
        machine.Fire(MediaEventType::kLoadStart);
        machine.FailFatal(std::move(detail));
      });
}

absl::Status PlaybackStateMachine::SetBounds(penumbra::OutputBounds bounds) {
  assert(sequence_.CalledOnValidSequence());
  if (shut_down_) {
    return absl::FailedPreconditionError("player is shut down");
  }
  if (bounds.width < 0 || bounds.height < 0) {
    return absl::InvalidArgumentError("bounds extent must not be negative");
  }
  url_bounds_ = bounds;
  if (url_player_ == nullptr) {
    return absl::OkStatus();
  }
  return url_player_->SetBounds(bounds);
}

void PlaybackStateMachine::SetNoSourceForCurrentTask() {
  if (network_ != NetworkState::kEmpty || source_ != nullptr ||
      url_source_.has_value() || error_.has_value()) {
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
            machine->source_ != nullptr || machine->url_source_.has_value() ||
            machine->error_.has_value()) {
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
  if (url_source_.has_value()) {
    if (url_player_ == nullptr || !url_description_.has_value()) {
      return false;
    }
    if (auto gap = CheckUrlPlayerGap(UrlPlayerGap::kSelectAudioTrack,
                                     url_source_->capabilities)) {
      RaiseUrlGap(std::move(*gap));
      return false;
    }
    if (!url_player_->SelectAudioTrack(id).ok()) {
      return false;
    }
    url_audio_choice_ = std::string(id);
    return true;
  }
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

bool PlaybackStateMachine::SelectTextTrack(std::string_view id) {
  assert(sequence_.CalledOnValidSequence());
  if (!url_source_.has_value() || !url_description_.has_value() ||
      error_.has_value()) {
    return false;
  }
  if (auto gap = CheckUrlPlayerGap(UrlPlayerGap::kSelectTextTrack,
                                   url_source_->capabilities)) {
    RaiseUrlGap(std::move(*gap));
    return false;
  }
  if (url_player_ != nullptr && !url_player_->SelectTextTrack(id).ok()) {
    return false;
  }
  url_text_choice_ = std::string(id);
  return true;
}

std::vector<penumbra::UrlTrack> PlaybackStateMachine::UrlTextTracks() const {
  assert(sequence_.CalledOnValidSequence());
  return url_description_.has_value() ? url_description_->text_tracks
                                      : std::vector<penumbra::UrlTrack>{};
}

bool PlaybackStateMachine::SelectVideoTrack(std::string_view id) {
  assert(sequence_.CalledOnValidSequence());
  if (url_source_.has_value()) {
    RaiseUrlGap(UrlPlayerGapDetail(UrlPlayerGap::kSelectVideoTrack));
    return false;
  }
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
  if (url_source_.has_value()) {
    return true;
  }
  return source_ != nullptr && source_->ClearVideoTrackSelection();
}

std::string PlaybackStateMachine::SelectedAudioTrackId() const {
  assert(sequence_.CalledOnValidSequence());
  if (url_source_.has_value()) {
    if (url_description_.has_value()) {
      for (const penumbra::UrlTrack& track : url_description_->audio_tracks) {
        if (track.selected) {
          return track.id;
        }
      }
    }
    return {};
  }
  return source_ == nullptr ? std::string{} : source_->SelectedAudioTrackId();
}

std::string PlaybackStateMachine::SelectedVideoTrackId() const {
  assert(sequence_.CalledOnValidSequence());
  if (url_source_.has_value()) {
    return description_.video_tracks.empty() ? std::string{}
                                             : description_.video_tracks[0].id;
  }
  return source_ == nullptr ? std::string{} : source_->SelectedVideoTrackId();
}

std::optional<absl::Time> PlaybackStateMachine::DateAt(
    penumbra::MediaTime position) const {
  assert(sequence_.CalledOnValidSequence());
  if (url_source_.has_value()) {
    if (!opened_ || !url_description_.has_value() ||
        !url_description_->zero_date_unix_micros.has_value() ||
        !url_source_->capabilities.features.wall_clock ||
        !position.is_finite()) {
      return std::nullopt;
    }
    return absl::FromUnixMicros(*url_description_->zero_date_unix_micros +
                                position.InMicroseconds());
  }
  return source_ == nullptr || !opened_ ? std::nullopt
                                        : source_->DateAt(position);
}

std::optional<absl::Time> PlaybackStateMachine::TimelineStartDate() const {
  assert(sequence_.CalledOnValidSequence());
  if (url_source_.has_value()) {
    return DateAt(penumbra::MediaTime::Zero());
  }
  return source_ == nullptr || !opened_ ? std::nullopt
                                        : source_->TimelineStartDate();
}

void PlaybackStateMachine::AbortAndReset() {
  EndQoeSession();
  events_.DropEvents();
  ResetTimers();
  deferred_open_ = false;
  RefreshPosition();
  const NetworkState previous = network_;
  const penumbra::MediaTime previous_position = position_;
  TearDownPipeline();
  url_source_.reset();
  url_description_.reset();
  url_audio_choice_.reset();
  url_text_choice_.reset();
  url_rate_gap_.reset();
  reported_url_gaps_.clear();
  output_conditions_.Reset();
  ReportOutputConditions();
  ReportRenditionCap(std::nullopt);
  ReportLiveBounds(std::nullopt);
  ReportTransportStatistics(std::nullopt);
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
  port_may_refuse_start_ = false;
  port_start_confirmed_ = false;
  position_ = penumbra::MediaTime::Zero();
  duration_ = penumbra::MediaTime::Unknown();
  live_.reset();
  producer_clock_.Reset();
  at_live_edge_ = false;
  live_join_unstarted_ = false;
  live_catchup_.following = false;
  live_catchup_.supported = true;
  live_catchup_.rate = 1.0;
  live_catchup_.controller.reset();
  live_catchup_.config.reset();
  live_catchup_.rebuffers = 0;
  live_catchup_.held = false;
  description_ = {};
  picture_.reset();
  pending_sizes_.clear();
  pending_periods_.clear();
  default_start_position_.reset();
  default_start_position_seconds_.reset();
  default_start_mode_ = SeekMode::kAccurate;
  port_paused_ = false;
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
  if (std::optional<base::ErrorDetail> rejection = source_->Rejection()) {
    source_.reset();
    FailFatal(*std::move(rejection));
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

bool PlaybackStateMachine::Play(PlayCallback done, PlayAdmission admission) {
  assert(sequence_.CalledOnValidSequence());
  if (shut_down_) {
    return false;
  }
  SetNoSourceForCurrentTask();
  if (admission == PlayAdmission::kCheckPolicy && !PlaybackAllowed()) {
    PushCompletion(std::move(done), PlayResultCode::kNotAllowed);
    return false;
  }
  if (error_.has_value() && error_->code == MediaErrorCode::kSrcNotSupported) {
    PushCompletion(std::move(done), PlayResultCode::kNotSupported,
                   error_->detail);
    return false;
  }
  pending_plays_.push_back(std::move(done));
  port_paused_ = false;
  InternalPlay();
  return true;
}

void PlaybackStateMachine::InternalPlay() {
  RefreshPosition();
  if (playback_ended_) {
    RunSeek(penumbra::MediaTime::Zero());
  }
  if (paused_) {
    paused_ = false;
    OpenQoeSession();
    Fire(MediaEventType::kPlay);
    if (ready_ <= ReadyState::kHaveCurrentData) {
      Fire(MediaEventType::kWaiting);
    } else {
      NotifyAboutPlaying();
    }
  } else if (ready_ >= ReadyState::kHaveFutureData && !AwaitingPortStart()) {
    CompletePendingPlays(PlayResultCode::kOk, std::nullopt);
  }
  can_autoplay_ = false;
  SyncPortRateOrFail();
  ResumeDeferredOpen();
  UpdateState();
  EvaluateLive();
}

void PlaybackStateMachine::Pause() {
  assert(sequence_.CalledOnValidSequence());
  if (shut_down_) {
    return;
  }
  SetNoSourceForCurrentTask();
  port_paused_ = false;
  InternalPause(PlayResultCode::kAbort);
}

void PlaybackStateMachine::InternalPause(PlayResultCode pending_plays) {
  RefreshPosition();
  can_autoplay_ = false;
  if (!paused_) {
    paused_ = true;
    live_join_unstarted_ = false;
    Fire(MediaEventType::kTimeUpdate);
    Fire(MediaEventType::kPause);
    CompletePendingPlays(pending_plays, std::nullopt);
  }
  SetLiveFollowing(false);
  SyncPortRateOrFail();
  UpdateState();
  EvaluateLive();
}

absl::Status PlaybackStateMachine::SeekToLive() {
  assert(sequence_.CalledOnValidSequence());
  if (shut_down_) {
    return absl::FailedPreconditionError("player is shut down");
  }
  if (error_.has_value()) {
    return absl::FailedPreconditionError("playback has failed");
  }
  if (opened_ && url_source_.has_value()) {
    const std::optional<penumbra::TimeRange> range = UrlSeekableRange();
    if (!range.has_value()) {
      return absl::FailedPreconditionError("the presentation is not live");
    }
    RunSeek(range->end);
    return absl::OkStatus();
  }
  if (!opened_ || !live_.has_value()) {
    return absl::FailedPreconditionError("the presentation is not live");
  }
  const LiveTimeline timeline = *live_;
  ClearLiveCatchUp();
  live_catchup_.following = true;
  RunSeek(LivePosition(timeline));
  return absl::OkStatus();
}

void PlaybackStateMachine::SetLivePolicy(const LivePolicy& policy) {
  assert(sequence_.CalledOnValidSequence());
  live_policy_ = policy;
}

std::optional<SeekableRange> PlaybackStateMachine::GetSeekableRange() const {
  if (!live_.has_value()) {
    return description_.seekable_range;
  }
  const penumbra::TimeRange range = LiveSeekableRange(*live_, live_policy_);
  return SeekableRange{.start = range.start, .end = range.end};
}

std::optional<penumbra::TimeDelta> PlaybackStateMachine::LiveLatency() {
  assert(sequence_.CalledOnValidSequence());
  if (opened_ && url_source_.has_value()) {
    const std::optional<penumbra::TimeRange> range = UrlSeekableRange();
    if (!range.has_value()) {
      return std::nullopt;
    }
    RefreshPosition();
    return range->end - position_;
  }
  if (!opened_ || !live_.has_value()) {
    return std::nullopt;
  }
  const LiveTimeline timeline = *live_;
  RefreshPosition();
  return pipeline::LiveLatency(timeline, position_);
}

std::optional<penumbra::TimeDelta> PlaybackStateMachine::ProducerLatency(
    std::int64_t now_unix_us) {
  assert(sequence_.CalledOnValidSequence());
  if (!opened_ || !live_.has_value() || !producer_clock_.HasReference()) {
    return std::nullopt;
  }
  RefreshPosition();
  return producer_clock_.LatencyAt(position_, now_unix_us);
}

std::optional<penumbra::TimeDelta> PlaybackStateMachine::TargetLatency() const {
  if (!opened_ || !live_.has_value()) {
    return std::nullopt;
  }
  return LiveLatencyOrigin(*live_) - LivePosition(*live_);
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
  SetLiveFollowing(false);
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
  if (const std::optional<SeekableRange> range = GetSeekableRange();
      range.has_value()) {
    target = std::clamp(target, range->start, range->end);
  } else if (duration_.is_finite()) {
    target = std::min(target, duration_);
  }
  live_join_unstarted_ = false;
  const bool was_seeking = seeking_;
  seeking_ = true;
  playback_ended_ = false;
  position_ = target;
  if (Control() == nullptr) {
    fetch_complete_ = false;
    if (network_ == NetworkState::kIdle) {
      network_ = NetworkState::kLoading;
    }
  }
  if (!was_seeking) {
    Fire(MediaEventType::kSeeking);
  }
  std::optional<SeekPoint> resolved;
  if (url_player_ != nullptr) {
    const absl::Status status = IssueUrlSeek(target, mode);
    if (!status.ok()) {
      HandlePortFailure({.status = status,
                         .category = penumbra::PortErrorCategory::kPlatform,
                         .recovery = penumbra::RecoveryHint::kRecreate});
      return;
    }
  } else if (player_ != nullptr &&
             !BeginSeekResolution(target, mode, resolved)) {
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
  if (url_source_.has_value()) {
    if (auto gap = CheckUrlPlayerRate(rate, url_source_->capabilities)) {
      RaiseUrlGap(std::move(*gap));
      return absl::UnimplementedError(
          "the URL player cannot play at this rate");
    }
  }
  const double previous = playback_rate_;
  const LiveCatchUp saved_catchup = live_catchup_;
  playback_rate_ = rate;
  live_catchup_.rate = 1.0;
  live_catchup_.controller.reset();
  live_catchup_.config.reset();
  absl::Status status = SyncPortRate();
  if (!status.ok()) {
    playback_rate_ = previous;
    live_catchup_ = saved_catchup;
    return status;
  }
  live_catchup_.following = false;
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
  if (url_source_.has_value() && !preserves_pitch) {
    if (auto gap = CheckUrlPlayerGap(UrlPlayerGap::kPreservesPitchOff,
                                     url_source_->capabilities)) {
      RaiseUrlGap(std::move(*gap));
      return absl::UnimplementedError(
          "the URL player always preserves the pitch");
    }
  }
  if (Control() != nullptr) {
    const absl::Status status = Control()->SetPreservesPitch(preserves_pitch);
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
  if (Control() != nullptr) {
    const absl::Status status = Control()->SetVolume(EffectiveVolume());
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
  if (Control() != nullptr) {
    const absl::Status status = Control()->SetVolume(EffectiveVolume());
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
      OpenQoeSession();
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
  if (url_source_.has_value()) {
    return ReadyState::kHaveEnoughData;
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
  if (shut_down_ || output_released_ || !opened_ || error_.has_value()) {
    return;
  }
  RefreshPosition();
  const ReadyState target = ComputeReadyState();
  if (observability::TraceEnabled(observability::Category::kBuffer)) {
    const std::int64_t ahead_ms =
        store_.Ahead(position_).InMicroseconds() / 1000;
    if (std::exchange(traced_buffer_ahead_ms_, ahead_ms) != ahead_ms) {
      LUX_TRACE_COUNTER(kBuffer, "buffer_ahead_ms", ahead_ms);
    }
  }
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
  EvaluateLive();
}

void PlaybackStateMachine::RefreshPosition() {
  if (Control() == nullptr) {
    return;
  }
  const auto snapshot = Control()->GetSnapshot();
  if (!snapshot.ok()) {
    return;
  }
  AccountDroppedFrames(*snapshot);
  if (std::exchange(traced_frames_decoded_, snapshot->frames.decoded) !=
      snapshot->frames.decoded) {
    LUX_TRACE_COUNTER(kDecode, "frames_decoded", snapshot->frames.decoded);
  }
  ObserveOutputConditions(snapshot->output);
  if (playback_ended_ || seeking_ || error_.has_value()) {
    return;
  }
  if (snapshot->media_time.is_finite()) {
    const penumbra::MediaTime reported =
        std::max(snapshot->media_time, penumbra::MediaTime::Zero());
    position_ = reported;
    if (duration_.is_finite() && position_ > duration_) {
      position_ = duration_;
    }
    ApplyDuePicture();
  }
}

void PlaybackStateMachine::NotePictureChanges(
    std::span<const penumbra::EncodedSample> samples,
    const std::vector<SampleRenditionChange>& changes) {
  for (const penumbra::EncodedSample& sample : samples) {
    if (sample.config_change == nullptr) {
      continue;
    }
    const auto* info =
        std::get_if<penumbra::VideoInfo>(&sample.config_change->format);
    if (info == nullptr || info->display_width <= 0 ||
        info->display_height <= 0) {
      continue;
    }
    const penumbra::MediaTime from =
        penumbra::ToMediaTime(sample.pts.is_known() ? sample.pts : sample.dts,
                              penumbra::Rounding::kNearest)
            .value_or(penumbra::MediaTime::Unknown());
    pending_sizes_.push_back({.from = from,
                              .width = info->display_width,
                              .height = info->display_height});
  }
  for (const SampleRenditionChange& change : changes) {
    pending_periods_.push_back({.from = change.time,
                                .period = static_cast<std::uint64_t>(
                                    std::max<std::int64_t>(change.period, 0))});
  }
  ApplyDuePicture();
}

void PlaybackStateMachine::ApplyDuePicture() {
  const auto due = [this](penumbra::MediaTime from) {
    return !from.is_finite() || !position_.is_finite() || from <= position_;
  };
  std::int32_t width = picture_.has_value() ? picture_->display_width : 0;
  std::int32_t height = picture_.has_value() ? picture_->display_height : 0;
  std::uint64_t period = picture_.has_value() ? picture_->period : 0;
  while (!pending_sizes_.empty() && due(pending_sizes_.front().from)) {
    width = pending_sizes_.front().width;
    height = pending_sizes_.front().height;
    pending_sizes_.pop_front();
  }
  while (!pending_periods_.empty() && due(pending_periods_.front().from)) {
    period = pending_periods_.front().period;
    pending_periods_.pop_front();
  }
  SetPicture(width, height, period);
}

void PlaybackStateMachine::SetUrlPicture(std::int32_t width,
                                         std::int32_t height) {
  if (width > 0 && height > 0) {
    picture_ = PictureInfo{
        .display_width = width, .display_height = height, .period = 0};
  } else {
    picture_.reset();
  }
}

void PlaybackStateMachine::ClearPendingPictures() {
  pending_sizes_.clear();
  pending_periods_.clear();
}

void PlaybackStateMachine::DropPendingPicturesFrom(penumbra::MediaTime from) {
  const auto recalled = [from](const auto& pending) {
    return pending.from.is_finite() && pending.from >= from;
  };
  std::erase_if(pending_sizes_, recalled);
  std::erase_if(pending_periods_, recalled);
}

void PlaybackStateMachine::RestorePictureFromStore() {
  if (!picture_.has_value()) {
    return;
  }
  for (const penumbra::StreamConfig& stream : description_.streams) {
    const std::shared_ptr<const penumbra::StreamInfo> next =
        store_.NextConfiguration(stream.info.track_id);
    if (next == nullptr) {
      continue;
    }
    if (const auto* info = std::get_if<penumbra::VideoInfo>(&next->format)) {
      SetPicture(info->display_width, info->display_height, picture_->period);
      return;
    }
  }
}

void PlaybackStateMachine::InitPicture() {
  ClearPendingPictures();
  picture_.reset();
  for (const penumbra::StreamConfig& stream : description_.streams) {
    const auto* info = std::get_if<penumbra::VideoInfo>(&stream.info.format);
    if (info != nullptr && info->display_width > 0 &&
        info->display_height > 0) {
      picture_ = PictureInfo{.display_width = info->display_width,
                             .display_height = info->display_height,
                             .period = 0};
      return;
    }
  }
}

void PlaybackStateMachine::SetPicture(std::int32_t width, std::int32_t height,
                                      std::uint64_t period) {
  if (width <= 0 || height <= 0) {
    return;
  }
  const bool resized = !picture_.has_value() ||
                       picture_->display_width != width ||
                       picture_->display_height != height;
  picture_ = PictureInfo{
      .display_width = width, .display_height = height, .period = period};
  if (resized) {
    Fire(MediaEventType::kResize);
  }
}

void PlaybackStateMachine::AccountDroppedFrames(
    const penumbra::PlaybackSnapshot& snapshot) {
  const uint64_t dropped = snapshot.frames.dropped;
  const uint64_t previous = std::exchange(port_dropped_frames_, dropped);
  if (dropped != previous) {
    LUX_TRACE_COUNTER(kRender, "frames_dropped", dropped);
  }
  if (dropped > previous && config_.on_frames_dropped) {
    config_.on_frames_dropped(dropped - previous);
  }
  if (dropped > previous && config_.on_late_video) {
    config_.on_late_video();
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
  limits.memory_max_height = memory_profile_.RenditionHeightCap().value_or(0);
  return limits;
}

void PlaybackStateMachine::FlushDroppedFrames() {
  if (Control() == nullptr) {
    return;
  }
  const auto snapshot = Control()->GetSnapshot();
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
  const PlaybackState previous = tracker_.GetState();
  const PlaybackState next = DeriveState();
  if (next != previous) {
    tracker_.Transition(next);
    TrackQoe(previous, next);
  }
  UpdateTimers();
}

void PlaybackStateMachine::ReportQoe(
    const observability::MetricsEvent& event) const {
  if (config_.on_metric) {
    config_.on_metric(event);
  }
}

void PlaybackStateMachine::OpenQoeSession() {
  if (qoe_.open || config_.clock == nullptr || error_.has_value()) {
    return;
  }
  qoe_ = QoeSession{.open = true,
                    .startup_pending = true,
                    .begin = config_.clock->NowTicks(),
                    .playing_since = std::nullopt,
                    .stall_since = std::nullopt,
                    .watched_ms = 0};
}

void PlaybackStateMachine::TrackQoe(PlaybackState previous,
                                    PlaybackState next) {
  if (!qoe_.open || config_.clock == nullptr) {
    return;
  }
  const base::TimeTicks now = config_.clock->NowTicks();
  const auto elapsed_ms = [now](base::TimeTicks since) {
    return absl::ToInt64Milliseconds(now - since);
  };
  if (previous == PlaybackState::kPlaying) {
    if (const auto since = std::exchange(qoe_.playing_since, std::nullopt);
        since.has_value()) {
      qoe_.watched_ms += elapsed_ms(*since);
      if (next == PlaybackState::kBuffering) {
        qoe_.stall_since = now;
      }
    }
  } else if (previous == PlaybackState::kBuffering &&
             next != PlaybackState::kPlaying) {
    if (const auto since = std::exchange(qoe_.stall_since, std::nullopt);
        since.has_value() && next == PlaybackState::kPaused) {
      ReportQoe(observability::PlaybackStall{.stall_duration_ms =
                                                 elapsed_ms(*since)});
    }
  }
  if (next == PlaybackState::kPlaying) {
    if (qoe_.startup_pending) {
      qoe_.startup_pending = false;
      ReportQoe(observability::PlaybackStart{.initial_startup_time_ms =
                                                 elapsed_ms(qoe_.begin)});
    } else if (const auto since = std::exchange(qoe_.stall_since, std::nullopt);
               since.has_value()) {
      ReportQoe(observability::PlaybackStall{.stall_duration_ms =
                                                 elapsed_ms(*since)});
    }
    qoe_.playing_since = now;
  } else if (next == PlaybackState::kEnded) {
    EndQoeSession();
  }
}

void PlaybackStateMachine::EndQoeSession() {
  if (!qoe_.open) {
    return;
  }
  if (const auto since = qoe_.playing_since;
      since.has_value() && config_.clock != nullptr) {
    qoe_.watched_ms +=
        absl::ToInt64Milliseconds(config_.clock->NowTicks() - *since);
  }
  const std::int64_t watched_ms = qoe_.watched_ms;
  qoe_ = QoeSession{};
  ReportQoe(observability::PlaybackSessionEnded{.watched_time_ms = watched_ms});
}

double PlaybackStateMachine::DesiredPortRate() const {
  if (paused_ || seeking_ || playback_ended_ || error_.has_value() ||
      ready_ < ReadyState::kHaveFutureData) {
    return 0.0;
  }
  return playback_rate_ * live_catchup_.rate;
}

absl::Status PlaybackStateMachine::SyncPortRate() {
  if (Control() == nullptr) {
    return absl::OkStatus();
  }
  double desired = DesiredPortRate();
  if (url_source_.has_value()) {
    desired = UrlAdjustedRate(desired);
  }
  if (SameRate(desired, applied_rate_)) {
    return absl::OkStatus();
  }
  absl::Status status = Control()->SetPlaybackRate(desired);
  if (!status.ok()) {
    return status;
  }
  applied_rate_ = desired;
  if (desired <= 0.0) {
    port_start_confirmed_ = false;
  }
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
  config.output_mode = description_.output_mode;
  config.initial_ticket = ticket_ + 1;
  config.allow_preroll = true;
  config.preserves_pitch = preserves_pitch_;
  config.playback_rate = playback_rate_;
  config.minimum_audible_rate = config_.minimum_audible_rate;
  config.maximum_audible_rate = config_.maximum_audible_rate;
  config.decoder = decoder_settings_;
  config.sync = sync_settings_;
  config.display = display_settings_;
  config.audio_session = audio_session_settings_;
  config.enqueue_ahead = enqueue_ahead_;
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
  store_.ResetDeliveredConfigurations(description_.streams);
  port_dropped_frames_ = 0;
  applied_rate_ = 0.0;
  const auto limits = factory_.GetLimits();
  port_may_refuse_start_ = limits.ok() && limits->may_refuse_start;
  port_playback_rates_ = limits.ok()
                             ? UsablePlaybackRates(limits->playback_rates)
                             : penumbra::PlaybackRateSupport{};
  port_start_confirmed_ = false;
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

penumbra::PlaybackControl* PlaybackStateMachine::Control() const {
  if (url_player_ != nullptr) {
    return url_player_.get();
  }
  return player_.get();
}

void PlaybackStateMachine::ReportUrlGap(base::ErrorDetail detail) {
  assert(sequence_.CalledOnValidSequence());
  if (shut_down_ || !url_source_.has_value()) {
    return;
  }
  if (network_ == NetworkState::kNoSource) {
    url_source_->load_gaps.push_back(std::move(detail));
    return;
  }
  if (reported_url_gaps_.insert(detail.context).second) {
    RaiseUrlGap(std::move(detail));
  }
}

void PlaybackStateMachine::RaiseUrlGap(base::ErrorDetail detail) {
  Fire(MediaEventType::kWarning, std::move(detail));
}

double PlaybackStateMachine::UrlAdjustedRate(double desired) {
  if (!url_source_.has_value()) {
    return desired;
  }
  const penumbra::UrlPlayerCapabilities& capabilities =
      url_source_->capabilities;
  std::optional<base::ErrorDetail> gap =
      CheckUrlPlayerRate(desired, capabilities);
  if (!gap.has_value()) {
    return desired;
  }
  if (!url_rate_gap_.has_value() || !SameRate(*url_rate_gap_, desired)) {
    url_rate_gap_ = desired;
    RaiseUrlGap(*std::move(gap));
  }
  return std::clamp(desired, capabilities.minimum_rate,
                    capabilities.maximum_rate);
}

std::optional<penumbra::TimeRange> PlaybackStateMachine::UrlSeekableRange()
    const {
  if (!url_description_.has_value() || !url_description_->live ||
      !url_description_->timeline.seekable) {
    return std::nullopt;
  }
  const penumbra::TimeRange& range = *url_description_->timeline.seekable;
  if (!range.start.is_finite() || !range.end.is_finite()) {
    return std::nullopt;
  }
  return range;
}

bool PlaybackStateMachine::UrlAtLiveEdge() const {
  if (!url_source_.has_value() || !url_description_.has_value() ||
      !url_description_->live || !position_.is_finite()) {
    return false;
  }
  const std::optional<penumbra::TimeRange> range = UrlSeekableRange();
  return range.has_value() &&
         position_ >= range->end - live_policy_.live_edge_threshold;
}

void PlaybackStateMachine::SelectUrlResource() {
  events_.SetDeliveryPaused(false);
  network_ = NetworkState::kLoading;
  Fire(MediaEventType::kLoadStart);
  if (url_source_.has_value()) {
    std::vector<base::ErrorDetail> gaps = std::move(url_source_->load_gaps);
    url_source_->load_gaps.clear();
    for (base::ErrorDetail& gap : gaps) {
      ReportUrlGap(std::move(gap));
    }
  }
  if (preload_ == player::Preload::kNone && !autoplay_ && paused_) {
    deferred_open_ = true;
    network_ = NetworkState::kIdle;
    Fire(MediaEventType::kSuspend);
    UpdateState();
    return;
  }
  UpdateState();
  OpenUrlPlayer();
}

void PlaybackStateMachine::OpenUrlPlayer(penumbra::MediaTime start) {
  if (output_released_) {
    pending_url_start_ = start;
    return;
  }
  const absl::Status status = CreateUrlPort(start);
  if (!status.ok()) {
    FailFatal(DetailForCreateFailure(status));
  }
}

absl::Status PlaybackStateMachine::CreateUrlPort(penumbra::MediaTime start) {
  if (url_provider_ == nullptr || !url_source_.has_value()) {
    return absl::UnimplementedError("the port has no URL player");
  }
  penumbra::UrlPlayerConfig config;
  config.initial_ticket = ticket_ + 1;
  config.url = url_source_->url;
  config.start_position = start;
  config.video_ceiling = url_source_->video_ceiling;
  config.display = display_settings_;
  config.allow_external_playback = url_source_->allow_external_playback;
  config.preserves_pitch = preserves_pitch_;
  if (!config.preserves_pitch) {
    if (auto gap = CheckUrlPlayerGap(UrlPlayerGap::kPreservesPitchOff,
                                     url_source_->capabilities)) {
      RaiseUrlGap(std::move(*gap));
      config.preserves_pitch = true;
    }
  }
  config.playback_rate = 0.0;
  ++port_generation_;
  auto receiver =
      std::make_shared<PortReceiver>(anchor_, control_, port_generation_);
  auto dispatcher = std::make_shared<penumbra::CallbackDispatcher>(
      config.initial_ticket, control_, std::move(receiver));
  const penumbra::SeekTicket initial = config.initial_ticket;
  auto created = url_provider_->CreateUrlPlayer(std::move(config), dispatcher);
  if (!created.ok()) {
    dispatcher->Stop();
    return created.status();
  }
  url_player_ = *std::move(created);
  dispatcher_ = std::move(dispatcher);
  ticket_ = initial;
  port_dropped_frames_ = 0;
  applied_rate_ = 0.0;
  port_may_refuse_start_ = false;
  port_start_confirmed_ = false;
  port_state_ = PortState::kNone;
  absl::Status status = url_player_->SetVolume(EffectiveVolume());
  if (status.ok() && url_bounds_.has_value()) {
    status = url_player_->SetBounds(*url_bounds_);
  }
  if (!status.ok()) {
    StopPort();
  }
  return status;
}

absl::Status PlaybackStateMachine::IssueUrlSeek(penumbra::MediaTime position,
                                                SeekMode mode) {
  const penumbra::SeekTicket next = ticket_ + 1;
  absl::Status status = dispatcher_->AdvanceTicket(next);
  if (!status.ok()) {
    return status;
  }
  ticket_ = next;
  position_ = position;
  port_state_ = PortState::kNone;
  rebuffering_ = false;
  FlushDroppedFrames();
  port_dropped_frames_ = 0;
  if (config_.evidence != nullptr) {
    config_.evidence->Record(observability::SeekEvidence(
        next,
        mode == SeekMode::kFast ? penumbra::EvidenceSeekMode::kFast
                                : penumbra::EvidenceSeekMode::kAccurate,
        position.InMicroseconds(), position.InMicroseconds()));
  }
  return mode == SeekMode::kFast ? url_player_->FastSeek(next, position)
                                 : url_player_->Seek(next, position);
}

void PlaybackStateMachine::OnUrlMediaChanged() {
  if (url_player_ == nullptr || error_.has_value()) {
    return;
  }
  auto described = url_player_->GetMediaDescription();
  if (!described.ok()) {
    return;
  }
  ApplyUrlDescription(*std::move(described));
}

void PlaybackStateMachine::RestoreUrlSelections() {
  if (url_player_ == nullptr || !url_description_.has_value()) {
    return;
  }
  const auto needs_restore = [](const std::optional<std::string>& choice,
                                const std::vector<penumbra::UrlTrack>& tracks) {
    return choice.has_value() &&
           std::ranges::any_of(tracks, [&choice](const penumbra::UrlTrack& t) {
             return choice->empty() ? t.selected
                                    : t.id == *choice && !t.selected;
           });
  };
  if (url_audio_choice_.has_value() &&
      needs_restore(url_audio_choice_, url_description_->audio_tracks)) {
    url_player_->SelectAudioTrack(*url_audio_choice_).IgnoreError();
  }
  if (url_text_choice_.has_value() &&
      needs_restore(url_text_choice_, url_description_->text_tracks)) {
    url_player_->SelectTextTrack(*url_text_choice_).IgnoreError();
  }
}

void PlaybackStateMachine::ApplyUrlDescription(
    penumbra::UrlMediaDescription next) {
  const bool first = !opened_;
  const std::optional<penumbra::UrlMediaDescription> previous =
      std::move(url_description_);
  url_description_ = std::move(next);
  const penumbra::UrlMediaDescription& current = *url_description_;
  RestoreUrlSelections();
  const penumbra::MediaTime previous_duration = duration_;
  duration_ = current.timeline.duration;
  if (current.timeline.seekable.has_value()) {
    description_.seekable_range =
        SeekableRange{.start = current.timeline.seekable->start,
                      .end = current.timeline.seekable->end};
  } else {
    description_.seekable_range.reset();
  }
  description_.duration = duration_;
  description_.audio_tracks.clear();
  for (const penumbra::UrlTrack& track : current.audio_tracks) {
    description_.audio_tracks.push_back(
        {.id = track.id,
         .kind = track.descriptive ? player::AudioTrackKind::kDescriptions
                                   : player::AudioTrackKind::kMain,
         .label = track.label,
         .language = track.language,
         .enabled = track.selected});
  }
  description_.video_tracks.clear();
  if (current.video_width > 0 && current.video_height > 0) {
    description_.video_tracks.push_back({.id = "video",
                                         .kind = player::VideoTrackKind::kMain,
                                         .label = {},
                                         .language = {},
                                         .selected = true,
                                         .height = current.video_height,
                                         .bitrate_bps = 0,
                                         .codec = {}});
  }
  events_.Wake();
  const auto gained_coverage = [](const penumbra::UrlMediaDescription& before,
                                  const penumbra::UrlMediaDescription& after) {
    return std::ranges::any_of(
        after.buffered, [&before](const penumbra::TimeRange& range) {
          return std::ranges::none_of(
              before.buffered, [&range](const penumbra::TimeRange& known) {
                return known.start <= range.start && range.end <= known.end;
              });
        });
  };
  if (!previous.has_value() || gained_coverage(*previous, current)) {
    data_since_progress_ = true;
    data_since_stall_check_ = true;
    stalled_fired_ = false;
    if (previous.has_value() && network_ == NetworkState::kIdle &&
        !fetch_complete_ && !deferred_open_) {
      network_ = NetworkState::kLoading;
    }
  }
  const bool resized = !previous.has_value()
                           ? current.video_width > 0
                           : (current.video_width != previous->video_width ||
                              current.video_height != previous->video_height);
  opened_ = true;
  SetUrlPicture(current.video_width, current.video_height);
  if (first ? duration_ != penumbra::MediaTime::Unknown()
            : duration_ != previous_duration) {
    Fire(MediaEventType::kDurationChange);
  }
  if (resized) {
    Fire(MediaEventType::kResize);
  }
  if (first) {
    SetReadyState(ReadyState::kHaveMetadata);
    UpdateState();
    if (default_start_position_.has_value()) {
      const penumbra::MediaTime start = *default_start_position_;
      const SeekMode mode = default_start_mode_;
      default_start_position_.reset();
      default_start_position_seconds_.reset();
      default_start_mode_ = SeekMode::kAccurate;
      RunSeek(start, mode);
      CheckUrlLoadComplete();
      return;
    }
  } else if (duration_.is_finite() && position_ > duration_) {
    RunSeek(duration_);
    CheckUrlLoadComplete();
    return;
  }
  CheckUrlLoadComplete();
  Reevaluate();
}

void PlaybackStateMachine::CheckUrlLoadComplete() {
  if (!url_description_.has_value() || fetch_complete_ ||
      url_description_->live || !duration_.is_finite()) {
    return;
  }
  const bool covered = std::ranges::any_of(
      url_description_->buffered, [this](const penumbra::TimeRange& range) {
        return range.start <= penumbra::MediaTime::Zero() &&
               range.end >= duration_;
      });
  if (!covered) {
    return;
  }
  fetch_complete_ = true;
  network_ = NetworkState::kIdle;
  Fire(MediaEventType::kProgress);
  Fire(MediaEventType::kSuspend);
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
  ClearPendingPictures();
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
  const bool store_outdated =
      source_ != nullptr &&
      std::ranges::any_of(tracks_, &TrackState::unspliced_selection) &&
      source_->CanRefetch();
  const bool from_store = source_ != nullptr && !store_outdated &&
                          store_.Covers(point.presentation_time) &&
                          store_.Rewind(point.decode_time);
  port_state_ = PortState::kNone;
  rebuffering_ = false;
  FlushDroppedFrames();
  port_dropped_frames_ = 0;
  if (from_store) {
    RestorePictureFromStore();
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

absl::Status PlaybackStateMachine::SeekPortToJoin(
    penumbra::MediaTime position) {
  const penumbra::SeekTicket next = ticket_ + 1;
  absl::Status status = dispatcher_->AdvanceTicket(next);
  if (!status.ok()) {
    return status;
  }
  ticket_ = next;
  port_state_ = PortState::kNone;
  return player_->Seek(next, position);
}

void PlaybackStateMachine::ResetTracks() {
  RestartTracks();
  for (TrackState& track : tracks_) {
    track.requested = 0;
    track.unspliced_selection = false;
  }
}

void PlaybackStateMachine::RestartTracks() {
  for (TrackState& track : tracks_) {
    track.grant = 0;
    track.eos_written = false;
    track.port_holds_samples = false;
    track.refused = nullptr;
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
  const auto found = std::ranges::find(tracks_, type, &TrackState::type);
  if (found != tracks_.end()) {
    found->reselected = true;
    found->unspliced_selection = true;
  }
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
    finishing_video_group_ = true;
    source_->RequestSamples(source_ticket_, track.track_id, count);
    finishing_video_group_ = false;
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
  if (!opened_ || player_ == nullptr || source_ == nullptr ||
      (type == penumbra::StreamType::kVideo && finishing_video_group_)) {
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
    auto plan = PlanTrackRestart(state, CurrentSwitchPolicy());
    if (plan.has_value() && replaced_height > 0 &&
        !store_.HasVideoHeightAtLeast(track.track_id, replaced_height,
                                      plan->earliest)) {
      return std::nullopt;
    }
    return plan;
  };
  auto plan = plan_restart();
  if (!plan.has_value()) {
    return RestartOutcome::kUnnecessary;
  }
  const bool has_video_tail = type == penumbra::StreamType::kVideo &&
                              source_->QueuedVideoContinuation() != 0;
  if (has_video_tail && !FinishQueuedVideoGroup(track)) {
    FillTracks();
    return RestartOutcome::kRefused;
  }
  if (has_video_tail) {
    plan = plan_restart();
  }
  if (playback_ended_ || !plan.has_value()) {
    FillTracks();
    return RestartOutcome::kUnnecessary;
  }
  const uint64_t generation = source_generation_;
  if (!source_->RestartTrack(source_ticket_, track.track_id, *plan)) {
    if (has_video_tail) {
      FillTracks();
    }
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

std::unique_ptr<PlaybackStateMachine> PlaybackStateMachine::CreateAdPipeline()
    const {
  Config config = config_;
  config.observe_memory_pressure = false;
  config.on_transition = {};
  config.on_frames_dropped = {};
  config.on_metric = {};
  config.evidence.reset();
  auto ad = std::make_unique<PlaybackStateMachine>(factory_, control_,
                                                   std::move(config));
  ad->decoder_settings_ = decoder_settings_;
  ad->sync_settings_ = sync_settings_;
  ad->display_settings_ = display_settings_;
  ad->volume_ = volume_;
  ad->muted_ = muted_;
  return ad;
}

bool PlaybackStateMachine::PrepareOutputHandoff() {
  if (url_source_ || error_ || seeking_ || resolving_seek_) {
    return false;
  }
  RefreshPosition();
  if (!opened_ || description_.seekable_on_resume) {
    return true;
  }
  const auto point =
      source_->ResolveSeek(store_.ClampToEnd(position_), SeekMode::kAccurate,
                           config_.fast_seek_snap);
  return store_.Covers(point.presentation_time) &&
         store_.Rewind(point.decode_time);
}

std::weak_ptr<void> PlaybackStateMachine::ReleaseOutput() {
  if (url_player_ != nullptr) {
    pending_url_start_ = position_;
  }
  ++output_generation_;
  output_released_ = true;
  ResetTimers();
  ++port_generation_;
  StopPort();
  return stopping_output_;
}

void PlaybackStateMachine::AcquireOutput(const std::weak_ptr<void>& previous) {
  const uint64_t generation = ++output_generation_;
  if (!previous.expired()) {
    output_released_ = true;
    stopping_output_ = previous;
    control_
        ->PostTask(
            [anchor = anchor_, generation, previous] {
              auto* machine = anchor->machine;
              if (machine != nullptr &&
                  machine->output_generation_ == generation) {
                machine->AcquireOutput(previous);
              }
            },
            kStopRetryDelay)
        .IgnoreError();
    return;
  }
  output_released_ = false;
  if (error_.has_value()) {
    return;
  }
  if (auto pending = std::exchange(pending_description_, std::nullopt)) {
    OnSourceOpened(std::move(*pending));
  } else if (auto start = std::exchange(pending_url_start_, std::nullopt)) {
    OpenUrlPlayer(opened_ ? position_ : *start);
    Reevaluate();
  } else if (opened_) {
    RebuildPort();
  }
  UpdateTimers();
}

void PlaybackStateMachine::StopPort() {
  if (Control() == nullptr) {
    return;
  }
  FlushDroppedFrames();
  port_dropped_frames_ = 0;
  std::unique_ptr<penumbra::PlaybackControl> player =
      url_player_ != nullptr
          ? std::unique_ptr<penumbra::PlaybackControl>(std::move(url_player_))
          : std::unique_ptr<penumbra::PlaybackControl>(std::move(player_));
  auto dispatcher = std::move(dispatcher_);
  if (player->Stop().ok()) {
    dispatcher->Stop();
    return;
  }
  auto holder = std::make_shared<StopHolder>(StopHolder{
      .player = std::move(player), .dispatcher = std::move(dispatcher)});
  stopping_output_ = holder;
  control_
      ->PostTask(
          [control = control_, holder = std::move(holder)]() mutable {
            RetryStop(control, std::move(holder));
          },
          kStopRetryDelay)
      .IgnoreError();
}

void PlaybackStateMachine::TearDownPipeline() {
  pending_description_.reset();
  pending_url_start_.reset();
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
  if (pending_description_) {
    pending_description_->audio_tracks = audio;
    pending_description_->video_tracks = video;
    return;
  }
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
  if (output_released_) {
    pending_description_ = std::move(description);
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
  description_.output_mode = description.output_mode;
  delivery_accounting_.Reset(std::ranges::any_of(
      description_.streams, [](const penumbra::StreamConfig& stream) {
        return stream.info.type() == penumbra::StreamType::kVideo;
      }));
  description_.audio_tracks = std::move(description.audio_tracks);
  description_.video_tracks = std::move(description.video_tracks);
  description_.duration = description.duration;
  description_.seekable_range = description.seekable_range;
  description_.seekable_on_resume = description.seekable_on_resume;
  duration_ = description.duration;
  live_ = description.live;
  ReportLiveBounds(live_);
  live_catchup_.following =
      live_.has_value() && !default_start_position_.has_value();
  live_catchup_.origin_seen_at =
      config_.clock != nullptr ? config_.clock->NowTicks() : base::TimeTicks();
  std::optional<penumbra::MediaTime> join_position;
  if (live_.has_value() && description.start_position.has_value() &&
      description.start_position->is_finite() &&
      !default_start_position_.has_value()) {
    const penumbra::TimeRange range = LiveSeekableRange(*live_, live_policy_);
    position_ = std::clamp(*description.start_position, range.start, range.end);
    join_position = position_;
    live_join_unstarted_ = true;
  }
  absl::Status status = CreatePort();
  if (status.ok()) {
    source_ticket_ = ticket_;
    if (join_position.has_value()) {
      status = SeekPortToJoin(*join_position);
    }
  }
  if (!status.ok()) {
    FailFatal(DetailForCreateFailure(status));
    return;
  }
  store_.SetTracks(description_.streams);
  for (const auto& stream : description_.streams) {
    tracks_.push_back({.track_id = stream.info.track_id,
                       .type = stream.info.type(),
                       .grant = 0,
                       .requested = 0,
                       .eos_written = false,
                       .reselected = false,
                       .unspliced_selection = false,
                       .port_holds_samples = false,
                       .recreated_for_change = false,
                       .refused = nullptr,
                       .refused_at = penumbra::MediaTime::Unknown(),
                       .refusal = absl::OkStatus()});
  }
  opened_ = true;
  InitPicture();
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
  if (pending_description_) {
    pending_description_->duration = duration;
    return;
  }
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
  if (pending_description_) {
    pending_description_->seekable_range = range;
    return;
  }
  if (!opened_) {
    return;
  }
  const bool changed = !SameSeekableRange(description_.seekable_range, range);
  description_.seekable_range = range;
  if (changed && !live_.has_value()) {
    PushTimeline();
  }
}

void PlaybackStateMachine::OnSourceLiveTimeline(
    std::optional<LiveTimeline> timeline) {
  assert(sequence_.CalledOnValidSequence());
  if (pending_description_) {
    pending_description_->live = timeline;
    return;
  }
  if (!opened_ || timeline == live_) {
    return;
  }
  const std::optional<SeekableRange> before = GetSeekableRange();
  const bool origin_moved =
      !live_.has_value() || !timeline.has_value() ||
      LiveLatencyOrigin(*live_) != LiveLatencyOrigin(*timeline);
  live_ = timeline;
  ReportLiveBounds(live_);
  if (origin_moved && config_.clock != nullptr) {
    live_catchup_.origin_seen_at = config_.clock->NowTicks();
  }
  if (!live_.has_value()) {
    live_join_unstarted_ = false;
    SetLiveFollowing(false);
  }
  if (!SameSeekableRange(before, GetSeekableRange())) {
    PushTimeline();
  }
  RefreshPosition();
  EvaluateLive();
}

void PlaybackStateMachine::OnSourceProducerReference(
    const ProducerReference& reference) {
  assert(sequence_.CalledOnValidSequence());
  if (opened_ || pending_description_) {
    producer_clock_.Observe(reference);
  }
}

void PlaybackStateMachine::EvaluateLive() {
  if (shut_down_ || output_released_ || !opened_) {
    return;
  }
  const bool at_edge = !error_.has_value() &&
                       (live_.has_value() ? pipeline::IsAtLiveEdge(
                                                *live_, live_policy_, position_)
                                          : UrlAtLiveEdge());
  if (at_edge != at_live_edge_) {
    at_live_edge_ = at_edge;
    Fire(MediaEventType::kLiveEdgeChange);
  }
  if (!live_.has_value() || error_.has_value() || paused_ || seeking_ ||
      playback_ended_ || !IsBehindLiveWindow(*live_, live_policy_, position_)) {
    return;
  }
  RecoverBehindWindow();
}

void PlaybackStateMachine::SetLiveFollowing(bool following) {
  if (following == live_catchup_.following) {
    return;
  }
  live_catchup_.following = following;
  if (!following) {
    ClearLiveCatchUp();
  }
}

void PlaybackStateMachine::ClearLiveCatchUp() {
  live_catchup_.controller.reset();
  live_catchup_.config.reset();
  if (SameRate(live_catchup_.rate, 1.0)) {
    return;
  }
  live_catchup_.rate = 1.0;
  SyncPortRateOrFail();
}

void PlaybackStateMachine::HoldLiveCatchUp(bool held) {
  live_catchup_.held = held;
  if (held) {
    ClearLiveCatchUp();
  }
}

void PlaybackStateMachine::ApplyLiveCatchUpRate(double rate) {
  live_catchup_.rate = rate;
  if (SyncPortRate().ok()) {
    return;
  }
  live_catchup_.rate = 1.0;
  live_catchup_.supported = false;
  live_catchup_.controller.reset();
  live_catchup_.config.reset();
  SyncPortRateOrFail();
}

std::int64_t PlaybackStateMachine::LiveLatencyMs(
    const LiveTimeline& timeline) const {
  const penumbra::TimeDelta since_origin =
      penumbra::TimeDelta::FromMicroseconds(absl::ToInt64Microseconds(
          config_.clock->NowTicks() - live_catchup_.origin_seen_at));
  return SmoothedLiveLatency(timeline, position_, since_origin)
             .InMicroseconds() /
         1000;
}

void PlaybackStateMachine::ReportTransportStatistics() {
  if (source_ != nullptr) {
    ReportTransportStatistics(source_->GetTransportStatistics());
  }
}

void PlaybackStateMachine::ReportTransportStatistics(
    const std::optional<penumbra::TransportStatistics>& statistics) {
  if (!config_.on_metric || (!statistics.has_value() && !reported_transport_)) {
    return;
  }
  reported_transport_ = statistics.has_value();
  config_.on_metric(
      observability::TransportStatisticsSample{.statistics = statistics});
}

void PlaybackStateMachine::ReportLiveBounds(
    const std::optional<LiveTimeline>& timeline) {
  observability::LiveLatencyBounds bounds{
      .target_ms = 0, .min_ms = 0, .max_ms = 0};
  if (timeline.has_value()) {
    bounds.target_ms = timeline->target_latency.InMicroseconds() / 1000;
    bounds.min_ms = timeline->min_latency.InMicroseconds() / 1000;
    bounds.max_ms = timeline->max_latency.InMicroseconds() / 1000;
  }
  const bool unchanged =
      reported_live_bounds_.has_value()
          ? reported_live_bounds_->target_ms == bounds.target_ms &&
                reported_live_bounds_->min_ms == bounds.min_ms &&
                reported_live_bounds_->max_ms == bounds.max_ms
          : bounds.target_ms == 0 && bounds.min_ms == 0 && bounds.max_ms == 0;
  if (unchanged) {
    return;
  }
  reported_live_bounds_ = bounds;
  if (config_.on_metric) {
    config_.on_metric(bounds);
  }
}

void PlaybackStateMachine::UpdateLiveCatchUp() {
  if (config_.clock == nullptr || shut_down_) {
    return;
  }
  if (opened_ && live_.has_value() && !error_.has_value() &&
      config_.on_metric) {
    config_.on_metric(
        observability::LiveLatencySample{.latency_ms = LiveLatencyMs(*live_)});
  }
  if (!opened_ || !live_.has_value() || error_.has_value() || playback_ended_ ||
      !SameRate(playback_rate_, 1.0) || live_catchup_.held) {
    ClearLiveCatchUp();
    return;
  }
  if (!live_catchup_.following && at_live_edge_ && !paused_ && !seeking_) {
    live_catchup_.following = true;
  }
  if (!live_catchup_.following || paused_ || seeking_ || rebuffering_ ||
      player_ == nullptr || ready_ < ReadyState::kHaveFutureData) {
    return;
  }
  const std::optional<BufferedRange> buffered = GetBufferedRange();
  if (!buffered.has_value()) {
    return;
  }
  const LiveTimeline timeline = *live_;
  LiveLatencyConfig wanted;
  wanted.target_latency_ms = timeline.target_latency.InMicroseconds() / 1000;
  wanted.min_latency_ms = timeline.min_latency.InMicroseconds() / 1000;
  wanted.max_latency_ms = timeline.max_latency.InMicroseconds() / 1000;
  wanted.min_rate = std::max(timeline.min_rate, port_playback_rates_.minimum);
  wanted.max_rate = std::min(timeline.max_rate, port_playback_rates_.maximum);
  wanted.rate_step = port_playback_rates_.step;
  wanted.rate_supported =
      live_catchup_.supported && (port_playback_rates_.minimum < 1.0 ||
                                  port_playback_rates_.maximum > 1.0);
  if (!ValidateLiveLatencyConfig(wanted)) {
    ClearLiveCatchUp();
    return;
  }
  const auto same = [](const LiveLatencyConfig& a, const LiveLatencyConfig& b) {
    return a.target_latency_ms == b.target_latency_ms &&
           a.min_latency_ms == b.min_latency_ms &&
           a.max_latency_ms == b.max_latency_ms && a.min_rate == b.min_rate &&
           a.max_rate == b.max_rate && a.rate_step == b.rate_step &&
           a.rate_supported == b.rate_supported;
  };
  if (!live_catchup_.controller.has_value() ||
      !live_catchup_.config.has_value() ||
      !same(*live_catchup_.config, wanted)) {
    const bool replaced = live_catchup_.controller.has_value();
    live_catchup_.config = wanted;
    live_catchup_.controller.emplace(wanted);
    for (int i = 0; i < live_catchup_.rebuffers; ++i) {
      live_catchup_.controller->OnRebuffer();
    }
    if (replaced && !SameRate(live_catchup_.rate, 1.0)) {
      live_catchup_.rate = 1.0;
      SyncPortRateOrFail();
    }
  }
  const base::TimeTicks now = config_.clock->NowTicks();
  const std::int64_t latency_ms = LiveLatencyMs(timeline);
  const std::int64_t buffer_ms = std::max<std::int64_t>(
      0, (buffered->end - position_).InMicroseconds() / 1000);
  const LiveLatencyDecision decision = live_catchup_.controller->Update(
      {.now_ms = absl::ToInt64Milliseconds(now.SinceOrigin()),
       .latency_ms = latency_ms,
       .buffer_ms = buffer_ms});
  switch (decision.action) {
    case LiveLatencyAction::kHold:
      break;
    case LiveLatencyAction::kSetRate:
      ApplyLiveCatchUpRate(decision.rate);
      break;
    case LiveLatencyAction::kSeekToLive:
      live_catchup_.rate = 1.0;
      live_catchup_.controller->OnSeek();
      RunSeek(LivePosition(timeline));
      break;
  }
}

void PlaybackStateMachine::RecoverBehindWindow() {
  if (!live_.has_value()) {
    return;
  }
  const LiveTimeline timeline = *live_;
  if (live_join_unstarted_) {
    RunSeek(LivePosition(timeline));
    return;
  }
  const std::optional<penumbra::MediaTime> destination =
      BehindWindowDestination(timeline, live_policy_);
  base::ErrorDetail detail = MakeDetail(
      base::ErrorCode::kLiveBehindWindow,
      {{"policy", std::string(BehindWindowPolicyName(live_policy_.recovery))},
       {"position_ms", Milliseconds(position_)},
       {"window_start_ms",
        Milliseconds(LiveSeekableRange(timeline, live_policy_).start)}});
  if (!destination.has_value()) {
    detail.severity = base::ErrorSeverity::kFatal;
    FailFatal(std::move(detail));
    return;
  }
  detail.context.emplace("destination_ms", Milliseconds(*destination));
  Fire(MediaEventType::kWarning, std::move(detail));
  RunSeek(*destination);
}

penumbra::Timeline PlaybackStateMachine::CurrentTimeline() const {
  penumbra::Timeline timeline;
  timeline.duration = duration_;
  if (const std::optional<SeekableRange> range = GetSeekableRange();
      range.has_value()) {
    timeline.seekable =
        penumbra::TimeRange{.start = range->start, .end = range->end};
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
  if (resolving_seek_ || ticket != source_ticket_ ||
      (player_ == nullptr && !output_released_) || samples.empty()) {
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
  LUX_TRACE(kDemux, "append_samples");
  TraceSampleFlows(track_id, samples, true);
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
  std::optional<absl::Status> truncation;
  const SampleStore::SpliceGate truncate =
      [this, &track, &truncation](penumbra::MediaTime at, bool recalled) {
        if (player_ == nullptr || !(recalled || track.eos_written)) {
          return true;
        }
        absl::Status status =
            player_->TruncateTrack(ticket_, track.track_id, at);
        if (recalled && absl::IsOutOfRange(status)) {
          return false;
        }
        truncation = std::move(status);
        return true;
      };
  const absl::StatusOr<SampleStore::Splice> splice = store_.AppendReplacement(
      track.track_id, std::move(samples), RecallFloor(position_, policy),
      renditions, truncate);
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
  track.unspliced_selection = false;
  if (splice->recalled && track.type == penumbra::StreamType::kVideo) {
    DropPendingPicturesFrom(splice->at);
  }
  if (truncation.has_value()) {
    track.grant = 0;
    track.eos_written = false;
    track.refused = nullptr;
    if (!truncation->ok()) {
      HandlePortFailure({.status = *truncation,
                         .category = penumbra::PortErrorCategory::kPlatform,
                         .recovery = penumbra::RecoveryHint::kRecreate});
      return false;
    }
  }
  return true;
}

bool PlaybackStateMachine::AdoptConfigurations(
    uint32_t track_id, std::span<const penumbra::EncodedSample> samples) {
  const auto found = std::ranges::find(
      description_.streams, track_id, [](const penumbra::StreamConfig& stream) {
        return stream.info.track_id;
      });
  if (found == description_.streams.end()) {
    return false;
  }
  bool adopted = false;
  for (const penumbra::EncodedSample& sample : samples) {
    if (sample.config_change == nullptr ||
        SameStreamConfiguration(found->info, *sample.config_change)) {
      continue;
    }
    found->info = *sample.config_change;
    found->info.track_id = track_id;
    adopted = true;
  }
  return adopted;
}

bool PlaybackStateMachine::DecryptSamples(
    uint32_t track_id, std::vector<penumbra::EncodedSample>& samples) {
  if (!decryptor_) {
    return true;
  }
  for (penumbra::EncodedSample& sample : samples) {
    if (!sample.encryption.has_value()) {
      continue;
    }
    const absl::Status status = decryptor_(sample);
    if (status.ok()) {
      continue;
    }
    const bool configuration =
        status.code() == absl::StatusCode::kInvalidArgument ||
        status.code() == absl::StatusCode::kFailedPrecondition;
    FailFatal(MakeDetail(configuration
                             ? base::ErrorCode::kDrmConfigurationUnsupported
                             : base::ErrorCode::kDrmBackendOperationFailed,
                         {{"reason", std::string(status.message())},
                          {"track", std::to_string(track_id)}}));
    return false;
  }
  return true;
}

void PlaybackStateMachine::RecordRenditionChanges(
    std::uint32_t track_id,
    const std::vector<SampleRenditionChange>& changes) const {
  if (config_.evidence == nullptr) {
    return;
  }
  for (const auto& change : changes) {
    if (!change.new_variant) {
      continue;
    }
    config_.evidence->Record(observability::RenditionEvidence(
        ticket_, track_id,
        change.time.is_finite() ? change.time.InMicroseconds()
                                : penumbra::kEvidenceUnknown,
        change.index, change.bitrate));
  }
}

bool PlaybackStateMachine::ServeGrant(TrackState& track) {
  if (track.grant == 0 || track.eos_written || track.refused != nullptr ||
      player_ == nullptr) {
    return true;
  }
  if (store_.HasUnread(track.track_id)) {
    return WriteUnread(track, track.grant);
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

bool PlaybackStateMachine::WriteUnread(TrackState& track,
                                       std::size_t max_samples) {
  std::vector<SampleRenditionChange> changes;
  SampleStore::ReadMark mark = store_.Mark(track.track_id);
  std::vector<penumbra::EncodedSample> samples =
      store_.Read(track.track_id, max_samples, &changes, key_gate_);
  if (samples.empty()) {
    return true;
  }
  if (!DecryptSamples(track.track_id, samples)) {
    return false;
  }
  const std::size_t grant = std::exchange(track.grant, 0);
  LUX_TRACE(kDecode, "write_samples");
  TraceSampleFlows(track.track_id, samples, false);
  const absl::Status status =
      player_->WriteSamples(ticket_, track.track_id,
                            std::span<const penumbra::EncodedSample>(samples));
  if (status.ok()) {
    track.port_holds_samples = true;
    track.recreated_for_change = false;
    if (track.type == penumbra::StreamType::kVideo) {
      NotePictureChanges(samples, changes);
    }
    RecordRenditionChanges(track.track_id, changes);
    return true;
  }
  const bool unsupported = status.code() == absl::StatusCode::kUnimplemented;
  if (unsupported && track.reselected &&
      AdoptConfigurations(track.track_id, samples)) {
    if (track.type == penumbra::StreamType::kVideo) {
      NotePictureChanges(samples, changes);
    }
    RecordRenditionChanges(track.track_id, changes);
    RefreshPosition();
    store_.SetTracks(description_.streams);
    AcquireOutput(ReleaseOutput());
    return false;
  }
  if (unsupported) {
    const auto change =
        std::ranges::find_if(samples.rbegin(), samples.rend(),
                             [](const penumbra::EncodedSample& sample) {
                               return sample.config_change != nullptr;
                             });
    if (change != samples.rend()) {
      store_.Restore(track.track_id, std::move(mark));
      track.grant = grant;
      const auto before = static_cast<std::size_t>(
          std::ranges::distance(change, samples.rend()) - 1);
      return before > 0 ? WriteUnread(track, before)
                        : HandleRefusedChange(track, *change, status);
    }
  }
  HandlePortFailure({.status = status,
                     .category = penumbra::PortErrorCategory::kPlatform,
                     .recovery = unsupported ? penumbra::RecoveryHint::kRecreate
                                             : penumbra::RecoveryHint::kFatal});
  return false;
}

bool PlaybackStateMachine::HandleRefusedChange(
    TrackState& track, const penumbra::EncodedSample& sample,
    const absl::Status& status) {
  track.refused = sample.config_change;
  track.refused_at = penumbra::ToMediaTime(sample.pts, penumbra::Rounding::kUp)
                         .value_or(penumbra::MediaTime::Unknown());
  track.refusal = status;
  if (track.port_holds_samples &&
      player_->EndOfStream(ticket_, track.track_id).ok()) {
    track.grant = 0;
    return true;
  }
  RecreateForRefusedChanges(status);
  return false;
}

bool PlaybackStateMachine::RecreateAfterDrain(
    const penumbra::StateChanged& change) {
  const bool ended = change.state == penumbra::PlayerState::kEndOfStream;
  const bool starved = change.state == penumbra::PlayerState::kStarved &&
                       !change.track_id.has_value();
  if (!ended && !starved) {
    return false;
  }
  const auto drained =
      std::ranges::find_if(tracks_, [&change](const TrackState& track) {
        return track.refused != nullptr &&
               change.track_id.value_or(track.track_id) == track.track_id;
      });
  if (drained == tracks_.end()) {
    return false;
  }
  RecreateForRefusedChanges(drained->refusal);
  return true;
}

void PlaybackStateMachine::RecreateForRefusedChanges(absl::Status refusal) {
  penumbra::MediaTime resume = penumbra::MediaTime::Unknown();
  bool repeated = false;
  for (TrackState& track : tracks_) {
    const std::shared_ptr<const penumbra::StreamInfo> refused =
        std::exchange(track.refused, nullptr);
    if (refused == nullptr) {
      continue;
    }
    repeated = std::exchange(track.recreated_for_change, true) || repeated;
    for (penumbra::StreamConfig& stream : description_.streams) {
      if (stream.info.track_id == track.track_id) {
        stream.info = *refused;
      }
    }
    if (track.refused_at.is_finite() &&
        (!resume.is_finite() || track.refused_at > resume)) {
      resume = track.refused_at;
    }
  }
  if (repeated) {
    HandlePortFailure({.status = std::move(refusal),
                       .category = penumbra::PortErrorCategory::kPlatform,
                       .recovery = penumbra::RecoveryHint::kRecreate},
                      resume);
    return;
  }
  if (Control() == nullptr || shut_down_ || error_.has_value()) {
    return;
  }
  RefreshPosition();
  if (resume.is_finite() && resume > position_) {
    position_ = resume;
  }
  RecreatePort();
}

void PlaybackStateMachine::RecreatePort() { AcquireOutput(ReleaseOutput()); }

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
  if (resolving_seek_ || ticket != source_ticket_ ||
      (player_ == nullptr && !output_released_)) {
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
    if (!output_released_) {
      RefetchAtPosition();
    }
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
  if (shut_down_ || Control() == nullptr || event.ticket != ticket_) {
    return;
  }
  if (std::holds_alternative<penumbra::MediaChanged>(event.detail)) {
    OnUrlMediaChanged();
  } else if (const auto* request =
                 std::get_if<penumbra::NeedsData>(&event.detail)) {
    OnNeedsData(*request);
  } else if (const auto* change =
                 std::get_if<penumbra::StateChanged>(&event.detail)) {
    OnPortState(*change);
  } else if (const auto* failure =
                 std::get_if<penumbra::PortError>(&event.detail)) {
    HandlePortFailure(*failure);
  } else if (const auto* request =
                 std::get_if<penumbra::PlaybackRequested>(&event.detail)) {
    OnPlaybackRequested(*request);
  }
}

void PlaybackStateMachine::OnPlaybackRequested(
    const penumbra::PlaybackRequested& request) {
  if (request.request == penumbra::PlaybackRequest::kPause) {
    if (!paused_) {
      port_paused_ = true;
      InternalPause(PlayResultCode::kAbort);
    }
    return;
  }
  if (!port_paused_) {
    return;
  }
  port_paused_ = false;
  if (!paused_ || playback_ended_ || error_.has_value() || !PlaybackAllowed()) {
    return;
  }
  InternalPlay();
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
      if (track.requested != 0 || !AcceptsSamples(track) ||
          (finishing_video_group_ &&
           track.type == penumbra::StreamType::kVideo)) {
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
  if (resolving_seek_ || RecreateAfterDrain(change) ||
      change.track_id.has_value()) {
    return;
  }
  switch (change.state) {
    case penumbra::PlayerState::kReady:
      if (port_state_ != PortState::kEnded) {
        port_state_ = PortState::kReady;
      }
      if (url_player_ != nullptr) {
        if (seeking_) {
          const auto snapshot = url_player_->GetSnapshot();
          if (snapshot.ok() && snapshot->media_time.is_finite()) {
            position_ =
                std::max(snapshot->media_time, penumbra::MediaTime::Zero());
          }
        }
        OnUrlMediaChanged();
      }
      break;
    case penumbra::PlayerState::kStarved:
      if (port_state_ == PortState::kPresenting) {
        port_state_ = PortState::kStarved;
        rebuffering_ = true;
        live_catchup_.rebuffers =
            std::min(live_catchup_.rebuffers + 1, kMaxLiveRebuffers);
        if (live_catchup_.controller.has_value()) {
          live_catchup_.controller->OnRebuffer();
        }
      }
      break;
    case penumbra::PlayerState::kPresenting:
      port_state_ = PortState::kPresenting;
      rebuffering_ = false;
      live_join_unstarted_ = false;
      ConfirmPortStart();
      break;
    case penumbra::PlayerState::kEndOfStream:
      port_state_ = PortState::kEnded;
      ConfirmPortStart();
      if (seeking_) {
        Reevaluate();
      }
      HandleEndOfPlayback();
      return;
  }
  Reevaluate();
}

void PlaybackStateMachine::HandlePortFailure(const penumbra::PortError& error,
                                             penumbra::MediaTime resume_floor) {
  switch (error.recovery) {
    case penumbra::RecoveryHint::kTransient:
      if (RefusesStart(error) && !shut_down_ && !paused_) {
        InternalPause(PlayResultCode::kNotAllowed);
      }
      return;
    case penumbra::RecoveryHint::kRecreate:
      if (Control() == nullptr || shut_down_ || error_.has_value()) {
        return;
      }
      RefreshPosition();
      if (resume_floor.is_finite() && resume_floor > position_) {
        position_ = resume_floor;
      }
      if (recreated_at_.has_value() &&
          MovedBy(position_, *recreated_at_, config_.recreate_progress_ms)) {
        recreate_attempts_ = 0;
      }
      recreated_at_ = position_;
      if (++recreate_attempts_ > config_.max_recreate_attempts) {
        const auto fallback =
            error.category == penumbra::PortErrorCategory::kCapability
                ? base::ErrorCode::kCapabilityChanged
                : CodeForCategory(error.category, error.status.code());
        FailFatal(DetailForStatus(error.status, fallback));
        return;
      }
      RecreatePort();
      return;
    case penumbra::RecoveryHint::kFatal:
      FailFatal(DetailForStatus(
          error.status, CodeForCategory(error.category, error.status.code())));
      return;
  }
}

void PlaybackStateMachine::FailFatal(base::ErrorDetail detail) {
  if (shut_down_ || error_.has_value()) {
    return;
  }
  OpenQoeSession();
  if (qoe_.open) {
    ReportQoe(observability::PlaybackFailed{
        .error_code = static_cast<std::int32_t>(detail.code),
        .during_startup = qoe_.startup_pending});
    EndQoeSession();
  }
  const bool before_metadata = ready_ == ReadyState::kHaveNothing;
  const MediaErrorCode code = before_metadata ? MediaErrorCode::kSrcNotSupported
                                              : MediaErrorFor(detail);
  TearDownPipeline();
  error_ = MediaError{.code = code, .detail = detail};
  network_ = before_metadata ? NetworkState::kNoSource : NetworkState::kIdle;
  Fire(MediaEventType::kError, detail);
  if (std::exchange(at_live_edge_, false)) {
    Fire(MediaEventType::kLiveEdgeChange);
  }
  if (before_metadata) {
    CompletePendingPlays(PlayResultCode::kNotSupported, detail);
  }
  UpdateState();
}

}
