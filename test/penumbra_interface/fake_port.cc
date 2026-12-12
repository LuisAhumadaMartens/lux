#include "fake_port.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "penumbra/interface/callback_dispatcher.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/decoder_types.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/encryption_info.h"
#include "penumbra/interface/evidence.h"
#include "penumbra/interface/evidence_records.h"
#include "penumbra/interface/fallback_demuxer.h"
#include "penumbra/interface/http_transport.h"
#include "penumbra/interface/interface.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/interface/stream_provider.h"
#include "penumbra/interface/task_runner.h"

namespace penumbra::test {
namespace {

int64_t LatestEnd(const std::vector<MediaTime>& ends) {
  int64_t latest = 0;
  for (const MediaTime end : ends) {
    latest = std::max(latest, end.InMicroseconds());
  }
  return latest;
}

constexpr int64_t kModelAudioMicros = 21'333;
constexpr int64_t kModelVideoMicros = 33'333;
constexpr int64_t kModelAudioPrerollMicros = 200'000;
constexpr int64_t kModelWatermarkMicros = 1'000'000;
constexpr size_t kModelMaxUnits = 8;

absl::Status CheckBounds(OutputBounds bounds) {
  if (bounds.width < 0 || bounds.height < 0) {
    return absl::InvalidArgumentError("negative output extent");
  }
  return absl::OkStatus();
}

absl::Status CheckConfig(const StreamConfig& config) {
  if (config.info.codec == CodecId::kUnknown ||
      config.info.type() == StreamType::kText) {
    return absl::UnimplementedError("fake codec is unsupported");
  }
  if (config.info.type() == StreamType::kAudio) {
    const auto& format = std::get<AudioInfo>(config.info.format);
    if (format.sample_rate <= 0 || format.channel_count != 2 ||
        (format.sample_format != SampleFormat::kF32 &&
         format.sample_format != SampleFormat::kF32Planar &&
         format.sample_format != SampleFormat::kUnknown)) {
      return absl::UnimplementedError(
          "fake decoder emits stereo float audio only");
    }
  }
  return absl::OkStatus();
}

absl::Status CheckSample(const EncodedSample& sample,
                         const StreamConfig& config) {
  if (sample.track_id != config.info.track_id ||
      ValidateEncryption(sample) != EncryptionCheck::kValid ||
      (sample.encryption.has_value() &&
       config.encryption_scheme != sample.encryption->scheme)) {
    return absl::InvalidArgumentError("invalid sample track or encryption");
  }
  if (sample.config_change != nullptr) {
    if (sample.config_change->track_id != sample.track_id) {
      return absl::InvalidArgumentError("configuration changes track identity");
    }
    if (sample.config_change->codec != config.info.codec ||
        sample.config_change->type() != config.info.type()) {
      return absl::UnimplementedError(
          "configuration change requires recreation");
    }
    return CheckConfig({.info = *sample.config_change,
                        .encryption_scheme = config.encryption_scheme,
                        .output_mode = config.output_mode});
  }
  return absl::OkStatus();
}

}

FakePlayer::FakePlayer(PlayerConfig config,
                       std::shared_ptr<PlayerCallbacks> callbacks,
                       std::shared_ptr<InstanceBudget> budget,
                       FakeFaults faults, bool modelled)
    : config_(std::move(config)),
      ticket_(config_.initial_ticket),
      callbacks_(std::move(callbacks)),
      budget_(std::move(budget)),
      faults_(faults),
      modelled_(modelled) {
  ++budget_->active;
  ++budget_->created;
  budget_->latest = this;
  if (faults_.half_known_display) {
    snapshot_.output.display_width = 1280;
  }
  if (modelled_) {
    rate_ = config_.playback_rate;
    snapshot_.media_time = MediaTime::Zero();
    ModelReset();
    recorder_ = config_.evidence;
    if (recorder_ != nullptr && !faults_.evidence_no_attach) {
      recorder_->Record(PortAttachedEvidence(config_.initial_ticket));
    }
  }
}

FakePlayer::~FakePlayer() {
  if (budget_->on_player_destroyed) {
    budget_->on_player_destroyed();
  }
  --budget_->active;
  if (budget_->latest == this) {
    budget_->latest = nullptr;
  }
}

absl::Status FakePlayer::CheckRunning() const {
  PortCallScope const scope;
  assert(sequence_.CalledOnValidSequence());
  if (stopped_) {
    return absl::FailedPreconditionError("player is stopped");
  }
  return absl::OkStatus();
}

const StreamConfig* FakePlayer::FindStream(uint32_t track_id) const {
  auto it = std::ranges::find_if(config_.streams,
                                 [track_id](const StreamConfig& stream) {
                                   return stream.info.track_id == track_id;
                                 });
  return it == config_.streams.end() ? nullptr : &*it;
}

absl::Status FakePlayer::ConsumeGrant(uint32_t track_id, size_t count) {
  if (FindStream(track_id) == nullptr || count == 0) {
    return absl::InvalidArgumentError("unknown track or empty write");
  }
  auto it = grants_.find(track_id);
  if (it == grants_.end() || ended_[track_id]) {
    return absl::FailedPreconditionError("write without needs-data grant");
  }
  if (count > it->second) {
    return absl::InvalidArgumentError("write exceeds needs-data grant");
  }
  grants_.erase(it);
  return absl::OkStatus();
}

absl::Status FakePlayer::WriteSamples(SeekTicket ticket, uint32_t track_id,
                                      std::span<const EncodedSample> samples) {
  auto status = CheckRunning();
  if (!status.ok()) {
    return status;
  }
  if (ticket < ticket_) {
    return absl::OkStatus();
  }
  if (ticket != ticket_ || config_.input_mode != InputMode::kSamples) {
    return absl::InvalidArgumentError("wrong ticket or input mode");
  }
  const auto* stream = FindStream(track_id);
  if (stream == nullptr) {
    return absl::InvalidArgumentError("unknown track");
  }
  for (const auto& sample : samples) {
    status = CheckSample(sample, *stream);
    if (!status.ok()) {
      return status;
    }
  }
  status = ConsumeGrant(track_id, samples.size());
  if (!status.ok()) {
    return status;
  }
  for (const auto& sample : samples) {
    if (sample.config_change != nullptr) {
      for (auto& configured : config_.streams) {
        if (configured.info.track_id == track_id) {
          configured.info = *sample.config_change;
        }
      }
    }
  }
  samples_.insert(samples_.end(), samples.begin(), samples.end());
  snapshot_.frames.decoded += samples.size();
  if (modelled_) {
    ModelAdd(track_id, samples);
    return ModelUpdate();
  }
  return absl::OkStatus();
}

absl::Status FakePlayer::WriteFragment(SeekTicket ticket,
                                       uint32_t requested_track,
                                       const MediaFragment& fragment) {
  auto status = CheckRunning();
  if (!status.ok()) {
    return status;
  }
  if (ticket < ticket_) {
    return absl::OkStatus();
  }
  if (ticket != ticket_ || config_.input_mode != InputMode::kFragments ||
      fragment.data.empty() || fragment.track_ids.empty() ||
      std::ranges::find(fragment.track_ids, requested_track) ==
          fragment.track_ids.end()) {
    return absl::InvalidArgumentError("invalid fragment or ticket");
  }
  for (auto track : fragment.track_ids) {
    if (FindStream(track) == nullptr || ended_[track]) {
      return absl::InvalidArgumentError(
          "fragment contains unknown or ended track");
    }
  }
  status = ConsumeGrant(requested_track, 1);
  if (!status.ok()) {
    return status;
  }
  fragments_.push_back(fragment);
  return absl::OkStatus();
}

absl::Status FakePlayer::EndOfStream(SeekTicket ticket, uint32_t track_id) {
  auto status = CheckRunning();
  if (!status.ok()) {
    return status;
  }
  if (ticket < ticket_) {
    return absl::OkStatus();
  }
  if (ticket != ticket_ || FindStream(track_id) == nullptr) {
    return absl::InvalidArgumentError("unknown track or ticket");
  }
  status = ConsumeGrant(track_id, 1);
  if (!status.ok()) {
    return status;
  }
  ended_[track_id] = true;
  if (modelled_) {
    if (ModelStream* model = ModelFind(track_id); model != nullptr) {
      model->input_ended = true;
    }
    return ModelUpdate();
  }
  if (deferred_end_reports_) {
    return absl::OkStatus();
  }
  std::optional<CallbackScope> scope;
  if (!faults_.deliver_outside_callback_scope) {
    scope.emplace();
  }
  status = callbacks_->OnEvent(
      {.ticket = ticket_,
       .detail = StateChanged{.state = PlayerState::kEndOfStream,
                              .track_id = track_id}});
  if (!status.ok()) {
    return status;
  }
  const bool all_drained =
      std::ranges::all_of(config_.streams, [this](const StreamConfig& stream) {
        return ended_[stream.info.track_id];
      });
  if (all_drained && !aggregate_ended_) {
    aggregate_ended_ = true;
    return callbacks_->OnEvent(
        {.ticket = ticket_,
         .detail = StateChanged{.state = PlayerState::kEndOfStream,
                                .track_id = std::nullopt}});
  }
  return absl::OkStatus();
}

absl::Status FakePlayer::AdvanceTicket(SeekTicket ticket) {
  auto status = CheckRunning();
  if (!status.ok()) {
    return status;
  }
  if (faults_.ignore_seek_ticket) {
    return absl::OkStatus();
  }
  if (ticket <= ticket_) {
    return absl::InvalidArgumentError("seek ticket must increase");
  }
  ticket_ = ticket;
  grants_.clear();
  ended_.clear();
  aggregate_ended_ = false;
  samples_.clear();
  fragments_.clear();
  snapshot_.frames = {};
  if (modelled_) {
    ModelReset();
    frame_taken_ = false;
    RecordClock();
  }
  return absl::OkStatus();
}

absl::Status FakePlayer::Seek(SeekTicket ticket, MediaTime position) {
  auto status = CheckRunning();
  if (!status.ok()) {
    return status;
  }
  if (!position.is_finite()) {
    return absl::InvalidArgumentError("seek position must be finite");
  }
  if (!seek_failures_.empty()) {
    auto failure = seek_failures_.front();
    seek_failures_.erase(seek_failures_.begin());
    return failure;
  }
  status = AdvanceTicket(ticket);
  if (status.ok()) {
    snapshot_.media_time = position;
    seeks_.push_back(position);
  }
  return status;
}

absl::Status FakePlayer::Flush(SeekTicket ticket) {
  ++flush_calls_;
  return AdvanceTicket(ticket);
}

absl::Status FakePlayer::TruncateTrack(SeekTicket ticket, uint32_t track_id,
                                       MediaTime from) {
  auto status = CheckRunning();
  if (!status.ok()) {
    return status;
  }
  if (ticket < ticket_) {
    return absl::OkStatus();
  }
  if (!truncation_failures_.empty()) {
    auto failure = truncation_failures_.front();
    truncation_failures_.erase(truncation_failures_.begin());
    return failure;
  }
  if (ticket != ticket_ || FindStream(track_id) == nullptr ||
      !from.is_finite()) {
    return absl::InvalidArgumentError("unknown track, ticket or position");
  }
  if (!truncation_guard_.has_value()) {
    return absl::UnimplementedError("the port cannot truncate a track");
  }
  if (snapshot_.media_time.is_finite() &&
      from < snapshot_.media_time + *truncation_guard_) {
    return absl::OutOfRangeError("truncation inside the guard");
  }
  ModelStream* model = modelled_ ? ModelFind(track_id) : nullptr;
  if (model != nullptr ? model->reported
                       : ended_[track_id] && !deferred_end_reports_) {
    return absl::FailedPreconditionError("track has reported its end");
  }
  bool cut = false;
  std::erase_if(samples_, [&](const EncodedSample& sample) {
    if (sample.track_id != track_id) {
      return false;
    }
    const auto start = ToMediaTime(sample.pts, Rounding::kNearest);
    cut = cut || (start.has_value() && start->is_finite() && *start >= from);
    return cut;
  });
  if (model != nullptr) {
    std::erase_if(model->ends, [from](MediaTime end) { return end > from; });
    model->input_ended = false;
  }
  if (!faults_.truncation_keeps_grant) {
    grants_.erase(track_id);
  }
  ended_[track_id] = false;
  truncations_.push_back({.track_id = track_id, .from = from});
  if (faults_.truncation_discards_other_track) {
    DiscardOtherTracks(track_id);
  }
  if (faults_.truncation_reports_state) {
    status = ModelEmit(PlayerState::kStarved, std::nullopt);
    if (!status.ok()) {
      return status;
    }
  }
  return modelled_ ? ModelUpdate() : absl::OkStatus();
}

absl::Status FakePlayer::SetTimeline(const Timeline& timeline) {
  auto status = CheckRunning();
  if (!status.ok()) {
    return status;
  }
  timelines_.push_back(timeline);
  if (!timeline_failures_.empty()) {
    auto failure = timeline_failures_.front();
    timeline_failures_.erase(timeline_failures_.begin());
    return failure;
  }
  return absl::OkStatus();
}

void FakePlayer::DiscardOtherTracks(uint32_t track_id) {
  std::erase_if(samples_, [track_id](const EncodedSample& sample) {
    return sample.track_id != track_id;
  });
  std::erase_if(grants_, [track_id](const auto& grant) {
    return grant.first != track_id;
  });
  for (ModelStream& other : model_streams_) {
    if (other.track_id != track_id) {
      other.ends.clear();
    }
  }
}

absl::Status FakePlayer::SetPlaybackRate(double rate) {
  auto status = CheckRunning();
  if (!status.ok()) {
    return status;
  }
  if (!std::isfinite(rate) || rate < 0) {
    return absl::InvalidArgumentError("invalid playback rate");
  }
  rates_.push_back(rate);
  rate_ = rate;
  return modelled_ ? ModelUpdate() : absl::OkStatus();
}

absl::Status FakePlayer::SetPreservesPitch(bool preserves_pitch) {
  auto status = CheckRunning();
  if (!status.ok()) {
    return status;
  }
  preserves_pitch_ = preserves_pitch;
  return absl::OkStatus();
}

absl::Status FakePlayer::SetVolume(double volume) {
  auto status = CheckRunning();
  if (!status.ok()) {
    return status;
  }
  if (!std::isfinite(volume) || volume < 0 || volume > 1) {
    return absl::InvalidArgumentError("volume must be in [0, 1]");
  }
  volumes_.push_back(volume);
  return absl::OkStatus();
}

absl::Status FakePlayer::SetBounds(uint32_t track_id, OutputBounds bounds) {
  auto status = CheckRunning();
  if (!status.ok()) {
    return status;
  }
  const auto* stream = FindStream(track_id);
  if (stream == nullptr || stream->info.type() != StreamType::kVideo ||
      stream->output_mode != OutputMode::kPunchOut) {
    return absl::InvalidArgumentError("bounds require a punch-out video track");
  }
  status = CheckBounds(bounds);
  if (status.ok()) {
    bounds_[track_id] = bounds;
  }
  return status;
}

absl::StatusOr<PlaybackSnapshot> FakePlayer::GetSnapshot() const {
  auto status = CheckRunning();
  if (!status.ok()) {
    return status;
  }
  return snapshot_;
}

absl::StatusOr<std::optional<DecodedVideoFrame>> FakePlayer::GetCurrentFrame(
    uint32_t track_id) const {
  auto status = CheckRunning();
  if (!status.ok()) {
    return status;
  }
  const auto* stream = FindStream(track_id);
  if (stream == nullptr || stream->info.type() != StreamType::kVideo ||
      stream->output_mode != OutputMode::kTexture) {
    return absl::InvalidArgumentError("frame requires a texture video track");
  }
  return std::optional<DecodedVideoFrame>{};
}

absl::Status FakePlayer::Stop() {
  PortCallScope const scope;
  assert(sequence_.CalledOnValidSequence());
  ++stop_calls_;
  if (stop_failures_ > 0) {
    --stop_failures_;
    return absl::UnavailableError("player is not quiescent");
  }
  stopped_ = true;
  grants_.clear();
  samples_.clear();
  fragments_.clear();
  callbacks_.reset();
  return absl::OkStatus();
}

absl::Status FakePlayer::RequestData(uint32_t track_id, size_t max_samples) {
  auto status = CheckRunning();
  if (!status.ok()) {
    return status;
  }
  if (FindStream(track_id) == nullptr || max_samples == 0) {
    return absl::InvalidArgumentError("invalid needs-data request");
  }
  if (grants_.contains(track_id) || ended_[track_id]) {
    return absl::FailedPreconditionError(
        "track already has a grant or is ended");
  }
  grants_[track_id] = max_samples;
  std::optional<CallbackScope> scope;
  if (!faults_.deliver_outside_callback_scope) {
    scope.emplace();
  }
  status = callbacks_->OnEvent(
      {.ticket = ticket_,
       .detail = NeedsData{.track_id = track_id, .max_samples = max_samples}});
  if (!status.ok()) {
    grants_.erase(track_id);
  }
  return status;
}

absl::Status FakePlayer::ReportError(PortError error) {
  auto status = CheckRunning();
  if (!status.ok()) {
    return status;
  }
  if (error.status.ok()) {
    return absl::InvalidArgumentError("error callback needs a non-OK status");
  }
  std::optional<CallbackScope> scope;
  if (!faults_.deliver_outside_callback_scope) {
    scope.emplace();
  }
  return callbacks_->OnEvent({.ticket = ticket_, .detail = std::move(error)});
}

absl::Status FakePlayer::Advance(absl::Duration elapsed) {
  auto status = CheckRunning();
  if (!status.ok()) {
    return status;
  }
  if (!snapshot_.media_time.is_finite()) {
    snapshot_.media_time = MediaTime::Zero();
  }
  ++advances_;
  if (modelled_) {
    if (phase_ != ModelPhase::kPresenting) {
      RecordIdleSilence();
      return absl::OkStatus();
    }
    auto step = static_cast<int64_t>(
        static_cast<double>(absl::ToInt64Microseconds(elapsed)) * rate_);
    const ModelStream* master = ModelMaster();
    if (master != nullptr) {
      int64_t limit = snapshot_.media_time.InMicroseconds();
      if (!master->ends.empty()) {
        limit = LatestEnd(master->ends);
      }
      if (master->input_ended) {
        for (const auto& stream : model_streams_) {
          if (!ModelFinished(stream) && !stream.ends.empty()) {
            limit = std::max(limit, LatestEnd(stream.ends));
          }
        }
      }
      step = std::min(
          step,
          std::max<int64_t>(0, limit - snapshot_.media_time.InMicroseconds()));
    }
    const MediaTime before = snapshot_.media_time;
    snapshot_.media_time =
        snapshot_.media_time + TimeDelta::FromMicroseconds(step);
    RecordOutput(before, snapshot_.media_time);
    return ModelUpdate();
  }
  auto delta = TimeDelta::FromMicroseconds(static_cast<int64_t>(
      static_cast<double>(absl::ToInt64Microseconds(elapsed)) * rate_));
  if (faults_.regress_media_time && advances_ % 2 == 0) {
    delta = -delta - delta;
  }
  snapshot_.media_time = snapshot_.media_time + delta;
  return absl::OkStatus();
}

absl::Status FakePlayer::EmitState(PlayerState state,
                                   std::optional<uint32_t> track_id) {
  auto status = CheckRunning();
  if (!status.ok()) {
    return status;
  }
  CallbackScope const scope;
  RecordState(state, track_id);
  return callbacks_->OnEvent(
      {.ticket = ticket_,
       .detail = StateChanged{.state = state, .track_id = track_id}});
}

void FakePlayer::RecordEvidence(const EvidenceRecord& record) const {
  if (recorder_ != nullptr) {
    recorder_->Record(record);
  }
}

void FakePlayer::RecordState(PlayerState state,
                             std::optional<uint32_t> track_id) const {
  if (faults_.evidence_state_unrecorded && state == PlayerState::kReady) {
    return;
  }
  RecordEvidence(
      PlayerStateEvidence(ticket_, state, track_id, snapshot_.media_time));
}

void FakePlayer::RecordClock() {
  if (recorder_ == nullptr || faults_.evidence_clock_unrecorded) {
    return;
  }
  const double rate = phase_ == ModelPhase::kPresenting ? rate_ : 0.0;
  const int64_t value = std::llround(rate * 1'000'000.0);
  if (value == clock_value_) {
    return;
  }
  clock_value_ = value;
  const SeekTicket clock_ticket =
      faults_.evidence_stale_ticket ? config_.initial_ticket : ticket_;
  RecordEvidence(ClockEvidence(clock_ticket, snapshot_.media_time, rate));
}

void FakePlayer::RecordOutput(MediaTime from, MediaTime to) {
  if (recorder_ == nullptr) {
    return;
  }
  for (const ModelStream& stream : model_streams_) {
    if (stream.audio) {
      RecordAudio(stream, from, to);
    } else {
      RecordVideo(stream, to);
    }
  }
}

std::optional<MediaTime> FakePlayer::TakeFrame(MediaTime time, bool refuse) {
  if (!modelled_ || !CheckRunning().ok()) {
    return std::nullopt;
  }
  for (const ModelStream& stream : model_streams_) {
    if (stream.audio) {
      continue;
    }
    std::vector<MediaTime> ends = stream.ends;
    std::ranges::sort(ends);
    for (const MediaTime end : ends) {
      const int64_t start = end.InMicroseconds() - kModelVideoMicros;
      if (frame_taken_ && start <= last_frame_start_) {
        continue;
      }
      if (start > time.InMicroseconds()) {
        return std::nullopt;
      }
      frame_taken_ = true;
      last_frame_start_ = start;
      const MediaTime presented = MediaTime::FromMicroseconds(start);
      const TimeDelta duration = TimeDelta::FromMicroseconds(kModelVideoMicros);
      if (!faults_.evidence_take_unrecorded) {
        RecordEvidence(VideoPresentedEvidence(
            ticket_, stream.track_id, presented, duration, time, std::nullopt));
      }
      if (refuse && !faults_.evidence_refusal_unpaired) {
        RecordEvidence(VideoDroppedEvidence(
            ticket_, stream.track_id, VideoDropReason::kRefused, presented,
            duration, time, std::nullopt));
      }
      return presented;
    }
  }
  return std::nullopt;
}

void FakePlayer::RecordVideo(const ModelStream& stream, MediaTime to) {
  const int64_t now = to.InMicroseconds();
  std::vector<MediaTime> ends = stream.ends;
  std::ranges::sort(ends);
  for (const MediaTime end : ends) {
    const int64_t start = end.InMicroseconds() - kModelVideoMicros;
    if (start > now || (frame_taken_ && start <= last_frame_start_)) {
      continue;
    }
    frame_taken_ = true;
    last_frame_start_ = start;
    const EvidenceRecord record = VideoPresentedEvidence(
        ticket_, stream.track_id, MediaTime::FromMicroseconds(start),
        TimeDelta::FromMicroseconds(kModelVideoMicros), to, std::nullopt);
    RecordEvidence(record);
    if (faults_.evidence_frame_twice && start > 0 &&
        start < 2 * kModelVideoMicros) {
      RecordEvidence(record);
    }
  }
}

void FakePlayer::RecordAudio(const ModelStream& stream, MediaTime from,
                             MediaTime to) {
  const StreamConfig* config = FindStream(stream.track_id);
  const auto* audio = config == nullptr
                          ? nullptr
                          : std::get_if<AudioInfo>(&config->info.format);
  const int64_t begin = from.InMicroseconds();
  const int64_t end = std::min(to.InMicroseconds(), LatestEnd(stream.ends));
  if (audio == nullptr || end <= begin) {
    return;
  }
  int64_t first = begin;
  if (faults_.evidence_audio_gap && ++audio_spans_ == 3) {
    first += 10'000;
  }
  RecordEvidence(AudioRenderedEvidence(
      ticket_, stream.track_id, MediaTime::FromMicroseconds(first),
      TimeDelta::FromMicroseconds(end - begin),
      std::llround(static_cast<double>(end - begin) * audio->sample_rate /
                   1'000'000.0),
      audio->sample_rate));
}

void FakePlayer::RecordIdleSilence() {
  if (recorder_ == nullptr || !faults_.evidence_silence_while_held) {
    return;
  }
  for (const ModelStream& stream : model_streams_) {
    if (stream.audio) {
      RecordEvidence(AudioSilenceEvidence(ticket_, stream.track_id,
                                          AudioSilenceReason::kUnderrun,
                                          snapshot_.media_time, 480, 48000));
    }
  }
}

void FakePlayer::ModelAdd(uint32_t track_id,
                          std::span<const EncodedSample> samples) {
  ModelStream* model = ModelFind(track_id);
  if (model == nullptr) {
    return;
  }
  for (const auto& sample : samples) {
    const auto start = ToMediaTime(sample.pts, Rounding::kNearest);
    if (start.has_value()) {
      model->ends.push_back(
          *start + TimeDelta::FromMicroseconds(
                       model->audio ? kModelAudioMicros : kModelVideoMicros));
    }
  }
}

void FakePlayer::ModelReset() {
  phase_ = ModelPhase::kPrerolling;
  model_streams_.clear();
  for (const auto& stream : config_.streams) {
    model_streams_.push_back({.track_id = stream.info.track_id,
                              .audio = stream.info.type() == StreamType::kAudio,
                              .ends = {},
                              .input_ended = false,
                              .reported = false});
  }
}

FakePlayer::ModelStream* FakePlayer::ModelFind(uint32_t track_id) {
  auto it = std::ranges::find_if(model_streams_,
                                 [track_id](const ModelStream& stream) {
                                   return stream.track_id == track_id;
                                 });
  return it == model_streams_.end() ? nullptr : &*it;
}

int64_t FakePlayer::ModelBuffered(const ModelStream& stream) const {
  if (stream.ends.empty()) {
    return 0;
  }
  const int64_t now = snapshot_.media_time.is_finite()
                          ? snapshot_.media_time.InMicroseconds()
                          : 0;
  return std::max<int64_t>(0, LatestEnd(stream.ends) - now);
}

size_t FakePlayer::ModelUnits(const ModelStream& stream) const {
  if (stream.audio) {
    return 0;
  }
  const int64_t now = snapshot_.media_time.is_finite()
                          ? snapshot_.media_time.InMicroseconds()
                          : 0;
  return static_cast<size_t>(std::ranges::count_if(
      stream.ends,
      [now](MediaTime end) { return end.InMicroseconds() > now; }));
}

bool FakePlayer::ModelExhausted(const ModelStream& stream) const {
  return ModelBuffered(stream) == 0 && ModelUnits(stream) == 0;
}

bool FakePlayer::ModelFinished(const ModelStream& stream) const {
  if (faults_.end_before_last_output) {
    return stream.input_ended;
  }
  return stream.input_ended && ModelExhausted(stream);
}

bool FakePlayer::ModelPrerolled(const ModelStream& stream) const {
  if (faults_.ready_before_preroll) {
    return std::ranges::any_of(model_streams_, [](const ModelStream& other) {
      return !other.ends.empty();
    });
  }
  if (stream.input_ended || ModelFinished(stream)) {
    return true;
  }
  const int64_t buffered = ModelBuffered(stream);
  const size_t units = ModelUnits(stream);
  if (buffered >= kModelWatermarkMicros || units >= kModelMaxUnits) {
    return true;
  }
  return stream.audio ? buffered >= kModelAudioPrerollMicros : units >= 1;
}

const FakePlayer::ModelStream* FakePlayer::ModelMaster() const {
  for (const bool audio : {true, false}) {
    for (const auto& stream : model_streams_) {
      if (stream.audio == audio && !ModelFinished(stream)) {
        return &stream;
      }
    }
  }
  return nullptr;
}

absl::Status FakePlayer::ModelEmit(PlayerState state,
                                   std::optional<uint32_t> track_id) {
  std::optional<CallbackScope> scope;
  if (!faults_.deliver_outside_callback_scope) {
    scope.emplace();
  }
  RecordState(state, track_id);
  return callbacks_->OnEvent(
      {.ticket = ticket_,
       .detail = StateChanged{.state = state, .track_id = track_id}});
}

absl::Status FakePlayer::ModelUpdate() {
  const absl::Status status = ModelUpdateState();
  RecordClock();
  return status;
}

absl::Status FakePlayer::ModelUpdateState() {
  if (phase_ == ModelPhase::kEnded) {
    return absl::OkStatus();
  }
  for (auto& stream : model_streams_) {
    if (!stream.reported && ModelFinished(stream)) {
      stream.reported = true;
      auto status = ModelEmit(PlayerState::kEndOfStream, stream.track_id);
      if (!status.ok()) {
        return status;
      }
    }
  }
  const bool all_finished = std::ranges::all_of(
      model_streams_,
      [this](const ModelStream& stream) { return ModelFinished(stream); });
  if (all_finished && !model_streams_.empty()) {
    phase_ = ModelPhase::kEnded;
    return ModelEmit(PlayerState::kEndOfStream);
  }
  const ModelStream* master = ModelMaster();
  if (phase_ == ModelPhase::kPresenting && master != nullptr &&
      !master->input_ended && ModelExhausted(*master)) {
    phase_ = ModelPhase::kPrerolling;
    return ModelEmit(PlayerState::kStarved);
  }
  if (phase_ == ModelPhase::kPrerolling) {
    const bool prerolled = std::ranges::all_of(
        model_streams_,
        [this](const ModelStream& stream) { return ModelPrerolled(stream); });
    if (!prerolled) {
      return absl::OkStatus();
    }
    phase_ = ModelPhase::kReady;
    auto status = absl::OkStatus();
    if (rate_ <= 0 || !faults_.presenting_without_ready) {
      status = ModelEmit(PlayerState::kReady);
    }
    if (!status.ok()) {
      return status;
    }
  }
  if (phase_ == ModelPhase::kReady && rate_ > 0) {
    phase_ = ModelPhase::kPresenting;
    return ModelEmit(PlayerState::kPresenting);
  }
  if (phase_ == ModelPhase::kPresenting && rate_ <= 0) {
    phase_ = ModelPhase::kReady;
    return ModelEmit(PlayerState::kReady);
  }
  return absl::OkStatus();
}

FakeDecoder::FakeDecoder(StreamConfig config, SeekTicket ticket,
                         std::shared_ptr<DecoderCallbacks> callbacks,
                         FakeFaults faults)
    : config_(std::move(config)),
      ticket_(ticket),
      callbacks_(std::move(callbacks)),
      faults_(faults) {}

absl::Status FakeDecoder::CheckRunning() const {
  PortCallScope const scope;
  assert(sequence_.CalledOnValidSequence());
  return stopped_ ? absl::FailedPreconditionError("decoder is stopped")
                  : absl::OkStatus();
}

absl::Status FakeDecoder::WriteSamples(SeekTicket ticket,
                                       std::span<const EncodedSample> samples) {
  auto status = CheckRunning();
  if (!status.ok()) {
    return status;
  }
  if (ticket < ticket_) {
    return absl::OkStatus();
  }
  if (ticket != ticket_ || samples.empty()) {
    return absl::InvalidArgumentError("invalid decoder write");
  }
  if (ended_ || grant_ == 0) {
    return absl::FailedPreconditionError("decoder write without a grant");
  }
  if (samples.size() > grant_) {
    return absl::InvalidArgumentError("decoder write exceeds the grant");
  }
  for (const auto& sample : samples) {
    status = CheckSample(sample, config_);
    if (!status.ok()) {
      return status;
    }
    if (!ToMediaTime(sample.pts, Rounding::kNearest).has_value()) {
      return absl::InvalidArgumentError("invalid decoder timestamp");
    }
  }
  grant_ = 0;
  if (stale_output_.has_value()) {
    const auto stale = *stale_output_;
    stale_output_.reset();
    status = EmitOutput(stale);
    if (!status.ok()) {
      return status;
    }
  }
  for (const auto& sample : samples) {
    const auto presentation_time = ToMediaTime(sample.pts, Rounding::kNearest);
    if (!presentation_time.has_value()) {
      return absl::InvalidArgumentError("invalid decoder timestamp");
    }
    if (sample.config_change != nullptr) {
      config_.info = *sample.config_change;
    }
    status = EmitOutput(*presentation_time);
    if (!status.ok()) {
      return status;
    }
  }
  return absl::OkStatus();
}

absl::Status FakeDecoder::EmitOutput(MediaTime presentation_time) {
  absl::Status status;
  CallbackScope const scope;
  if (config_.info.type() == StreamType::kVideo) {
    DecodedVideoFrame frame;
    auto storage = std::make_shared<std::array<uint8_t, 6>>();
    frame.storage = storage;
    frame.presentation_time = presentation_time;
    frame.width = frame.height = 2;
    frame.format = PixelFormat::kI420;
    frame.planes = {{{.data = storage->data(), .stride = 2},
                     {.data = &(*storage)[4], .stride = 1},
                     {.data = &(*storage)[5], .stride = 1}}};
    status =
        callbacks_->OnDecoded({.ticket = ticket_, .detail = std::move(frame)});
  } else {
    DecodedAudioBuffer buffer;
    auto storage = std::make_shared<std::array<uint8_t, 8>>();
    buffer.storage = storage;
    buffer.presentation_time =
        faults_.shift_decoder_audio_timestamps
            ? presentation_time + TimeDelta::FromMicroseconds(1)
            : presentation_time;
    const auto& audio = std::get<AudioInfo>(config_.info.format);
    buffer.sample_rate = audio.sample_rate;
    buffer.channel_count = audio.channel_count;
    buffer.format = SampleFormat::kF32;
    buffer.frame_count = 1;
    buffer.planes[0] = storage->data();
    status =
        callbacks_->OnDecoded({.ticket = ticket_, .detail = std::move(buffer)});
  }
  last_output_ = presentation_time;
  return status;
}

absl::Status FakeDecoder::EndOfStream(SeekTicket ticket) {
  auto status = CheckRunning();
  if (!status.ok()) {
    return status;
  }
  if (ticket < ticket_) {
    return absl::OkStatus();
  }
  if (ticket != ticket_) {
    return absl::InvalidArgumentError("wrong decoder ticket");
  }
  if (grant_ == 0 || ended_) {
    return absl::FailedPreconditionError("decoder end without a grant");
  }
  grant_ = 0;
  ended_ = true;
  CallbackScope const scope;
  return callbacks_->OnDecoded(
      {.ticket = ticket_,
       .detail = StateChanged{.state = PlayerState::kEndOfStream,
                              .track_id = config_.info.track_id}});
}

absl::Status FakeDecoder::Flush(SeekTicket ticket) {
  auto status = CheckRunning();
  if (!status.ok()) {
    return status;
  }
  if (ticket <= ticket_) {
    return absl::InvalidArgumentError("decoder ticket must increase");
  }
  ticket_ = ticket;
  if (!faults_.retain_decoder_grant_on_flush) {
    grant_ = 0;
  }
  ended_ = false;
  if (faults_.leak_stale_output_after_flush) {
    stale_output_ = last_output_;
  }
  return absl::OkStatus();
}

absl::Status FakeDecoder::Stop() {
  PortCallScope const scope;
  assert(sequence_.CalledOnValidSequence());
  stopped_ = true;
  grant_ = 0;
  callbacks_.reset();
  return absl::OkStatus();
}

absl::Status FakeDecoder::RequestData(size_t count) {
  auto status = CheckRunning();
  if (!status.ok()) {
    return status;
  }
  if (count == 0) {
    return absl::InvalidArgumentError("empty decoder grant");
  }
  if (grant_ != 0 || ended_) {
    return absl::FailedPreconditionError("decoder has a grant or is ended");
  }
  grant_ = count;
  CallbackScope const scope;
  status = callbacks_->OnDecoded(
      {.ticket = ticket_,
       .detail =
           NeedsData{.track_id = config_.info.track_id, .max_samples = count}});
  if (!status.ok()) {
    grant_ = 0;
  }
  return status;
}

void SourceCallBarrier::Open() {
  assert(state_.load() == kClosed);
  state_.store(0, std::memory_order_release);
}

bool SourceCallBarrier::TryEnter() {
  auto state = state_.load(std::memory_order_acquire);
  while ((state & kClosed) == 0) {
    if (state == kClosed - 1) {
      return false;
    }
    if (state_.compare_exchange_weak(state, state + 1,
                                     std::memory_order_acquire,
                                     std::memory_order_relaxed)) {
      return true;
    }
  }
  return false;
}

void SourceCallBarrier::Leave() {
  state_.fetch_sub(1, std::memory_order_release);
}

bool SourceCallBarrier::Close() {
  return (state_.fetch_or(kClosed, std::memory_order_acq_rel) &
          (kClosed - 1)) == 0;
}

absl::Status FakeVideoSink::Start(std::shared_ptr<VideoFrameSource> frames) {
  PortCallScope const scope;
  if (stopped_ || frames_ != nullptr) {
    return absl::FailedPreconditionError(
        "video sink stopped or already started");
  }
  if (frames == nullptr) {
    return absl::InvalidArgumentError("missing frame source");
  }
  frames_ = std::move(frames);
  source_calls_.Open();
  return absl::OkStatus();
}

absl::Status FakeVideoSink::SetBounds(OutputBounds bounds) {
  PortCallScope const scope;
  return stopped_ ? absl::FailedPreconditionError("video sink stopped")
                  : CheckBounds(bounds);
}

absl::Status FakeVideoSink::Stop() {
  PortCallScope const scope;
  stopped_ = true;
  if (!source_calls_.Close()) {
    return absl::UnavailableError("video source call is in flight");
  }
  frames_.reset();
  return absl::OkStatus();
}

std::optional<DecodedVideoFrame> FakeVideoSink::Vsync(MediaTime time) {
  if (!source_calls_.TryEnter()) {
    return std::nullopt;
  }
  CallbackScope const scope;
  auto frame = frames_->TakeDueFrame(time);
  source_calls_.Leave();
  return frame;
}

absl::Status FakeAudioSink::Start(AudioInfo format,
                                  std::shared_ptr<AudioSource> audio) {
  PortCallScope const scope;
  if (stopped_ || audio_ != nullptr) {
    return absl::FailedPreconditionError(
        "audio sink stopped or already started");
  }
  if (audio == nullptr || format.sample_rate <= 0 ||
      format.channel_count <= 0 ||
      format.sample_format == SampleFormat::kUnknown) {
    return absl::InvalidArgumentError("invalid audio source or format");
  }
  if (format.sample_format != SampleFormat::kF32) {
    return absl::UnimplementedError("fake audio sink supports interleaved F32");
  }
  format_ = format;
  audio_ = std::move(audio);
  source_calls_.Open();
  return absl::OkStatus();
}

absl::StatusOr<TimeDelta> FakeAudioSink::GetOutputLatency() const {
  PortCallScope const scope;
  if (stopped_) {
    return absl::FailedPreconditionError("audio sink stopped");
  }
  if (invalid_read_.load()) {
    return absl::DataLossError("audio source returned invalid frame bytes");
  }
  return TimeDelta::Zero();
}

absl::Status FakeAudioSink::Stop() {
  PortCallScope const scope;
  stopped_ = true;
  if (!source_calls_.Close()) {
    return absl::UnavailableError("audio source call is in flight");
  }
  audio_.reset();
  return absl::OkStatus();
}

size_t FakeAudioSink::Render(std::span<uint8_t> destination) {
  if (!source_calls_.TryEnter()) {
    std::ranges::fill(destination, 0);
    return 0;
  }
  CallbackScope const scope;
  const size_t frame_bytes =
      static_cast<size_t>(format_.channel_count) * sizeof(float);
  size_t read = 0;
  if (destination.size() % frame_bytes == 0) {
    read = audio_->Read(destination);
  } else {
    invalid_read_.store(true);
  }
  if (read > destination.size() || read % frame_bytes != 0) {
    invalid_read_.store(true);
    read = 0;
  }
  std::fill(destination.begin() + static_cast<std::ptrdiff_t>(read),
            destination.end(), 0);
  source_calls_.Leave();
  return read;
}

FakePort::FakePort(std::shared_ptr<ControlTaskRunner> runner, FakeFaults faults,
                   bool modelled)
    : runner_(std::move(runner)), faults_(faults), modelled_(modelled) {
  http_->SetFaults(
      {.deliver_after_stop = faults.transport_callback_after_stop,
       .regress_arrival_times = faults.transport_arrival_regresses});
}

absl::StatusOr<PortLimits> FakePort::GetLimits() const {
  PortCallScope const scope;
  return PortLimits{.api_version = kApiVersion,
                    .max_players = 1,
                    .truncation_guard = truncation_guard_};
}

BufferBudgets FakePort::GetBufferBudgets() const {
  PortCallScope const scope;
  return buffer_budgets_;
}

absl::StatusOr<std::unique_ptr<Player>> FakePort::CreatePlayer(
    PlayerConfig config, std::shared_ptr<PlayerCallbacks> callbacks) {
  PortCallScope const scope;
  if (config.api_version != kApiVersion || config.initial_ticket == 0 ||
      config.streams.empty() || callbacks == nullptr) {
    return absl::InvalidArgumentError("invalid player configuration");
  }
  std::vector<uint32_t> tracks;
  for (const auto& stream : config.streams) {
    auto status = CheckConfig(stream);
    if (!status.ok()) {
      return status;
    }
    if (std::ranges::find(tracks, stream.info.track_id) != tracks.end()) {
      return absl::InvalidArgumentError("duplicate track");
    }
    tracks.push_back(stream.info.track_id);
  }
  if (!budget_->create_failures.empty()) {
    auto failure = budget_->create_failures.front();
    budget_->create_failures.erase(budget_->create_failures.begin());
    return failure;
  }
  if (budget_->active >= 1) {
    return absl::ResourceExhaustedError("fake player instance limit reached");
  }
  auto player = std::make_unique<FakePlayer>(
      std::move(config), std::move(callbacks), budget_, faults_, modelled_);
  player->SetTruncationGuard(truncation_guard_);
  player->SetDeferredEndReports(deferred_end_reports_);
  return player;
}

absl::StatusOr<DecodingCapability> FakePort::QueryDecoding(
    const CapabilityRequest& request) const {
  PortCallScope const scope;
  DecodingCapability result;
  result.supported =
      CheckConfig({.info = request.stream,
                   .encryption_scheme = request.encryption_scheme,
                   .output_mode = OutputMode::kTexture})
          .ok() &&
      request.key_system.empty();
  result.smooth = result.supported;
  result.power_efficient = false;
  result.accepts_fragments = result.supported;
  return result;
}

absl::StatusOr<bool> FakePort::CanChangeType(const StreamConfig& from,
                                             const StreamConfig& to) const {
  PortCallScope const scope;
  return from.info.type() == to.info.type() &&
         from.info.codec == to.info.codec &&
         from.encryption_scheme == to.encryption_scheme &&
         from.output_mode == to.output_mode && CheckConfig(to).ok();
}

absl::StatusOr<std::vector<DecoderCandidate>> FakePort::GetDecoderCandidates(
    StreamType type) const {
  PortCallScope const scope;
  if (type == StreamType::kText) {
    return absl::UnimplementedError("fake port has no text decoders");
  }
  DecoderCandidate candidate;
  candidate.name = type == StreamType::kVideo ? "fake.video" : "fake.audio";
  candidate.kind = DecoderKind::kBundledSoftware;
  if (type == StreamType::kVideo) {
    candidate.codecs = {CodecId::kH264, CodecId::kHevc, CodecId::kVp9,
                        CodecId::kAv1,  CodecId::kVp8,  CodecId::kTheora};
  } else {
    candidate.codecs = {CodecId::kAac,   CodecId::kOpus, CodecId::kAc3,
                        CodecId::kEac3,  CodecId::kFlac, CodecId::kMp3,
                        CodecId::kVorbis};
  }
  return std::vector<DecoderCandidate>{std::move(candidate)};
}

absl::StatusOr<std::unique_ptr<Decoder>> FakePort::CreateDecoder(
    const DecoderCandidate& candidate, StreamConfig config, SeekTicket ticket,
    std::shared_ptr<DecoderCallbacks> callbacks) {
  PortCallScope const scope;
  if (candidate.name.empty() || config.info.type() == StreamType::kText ||
      ticket == 0 || callbacks == nullptr) {
    return absl::InvalidArgumentError("invalid decoder configuration");
  }
  if (std::ranges::find(candidate.codecs, config.info.codec) ==
      candidate.codecs.end()) {
    return absl::InvalidArgumentError("candidate does not decode this stream");
  }
  auto status = CheckConfig(config);
  if (!status.ok()) {
    return status;
  }
  return std::make_unique<FakeDecoder>(std::move(config), ticket,
                                       std::move(callbacks), faults_);
}

absl::StatusOr<std::unique_ptr<VideoSink>> FakePort::CreateVideoSink(
    OutputMode mode) {
  PortCallScope const scope;
  if (mode != OutputMode::kTexture && mode != OutputMode::kPunchOut) {
    return absl::InvalidArgumentError("unknown output mode");
  }
  return std::make_unique<FakeVideoSink>();
}

absl::StatusOr<std::unique_ptr<AudioSink>> FakePort::CreateAudioSink() {
  PortCallScope const scope;
  return std::make_unique<FakeAudioSink>();
}

absl::StatusOr<std::shared_ptr<ControlTaskRunner>> FakePort::CreateTaskRunner(
    TaskPriority priority, BlockingPolicy blocking) {
  PortCallScope const scope;
  if (blocking == BlockingPolicy::kMayBlock) {
    return absl::UnimplementedError("manual event-loop runner cannot block");
  }
  if (priority != TaskPriority::kControl &&
      priority != TaskPriority::kBackground) {
    return absl::InvalidArgumentError("invalid task priority");
  }
  return runner_;
}

absl::StatusOr<std::shared_ptr<HttpTransport>> FakePort::GetHttpTransport() {
  PortCallScope const scope;
  return http_;
}

absl::Status FakePort::SetControlTaskRunner(
    const std::shared_ptr<ControlTaskRunner>& runner) {
  PortCallScope const scope;
  if (runner == nullptr) {
    return absl::InvalidArgumentError("a control task runner is required");
  }
  runner_ = runner;
  return absl::OkStatus();
}

std::vector<std::shared_ptr<ByteStreamProvider>> FakePort::ByteStreamProviders()
    const {
  PortCallScope const scope;
  return {byte_streams_};
}

std::vector<std::shared_ptr<ElementaryStreamProvider>>
FakePort::ElementaryStreamProviders() const {
  PortCallScope const scope;
  return {elementary_streams_};
}

absl::StatusOr<FallbackProbe> FakePort::ProbeFallbackDemuxer(
    std::span<const uint8_t> window, std::string_view name_hint) const {
  PortCallScope const scope;
  static_cast<void>(window);
  static_cast<void>(name_hint);
  return absl::UnimplementedError("the port has no fallback demuxer");
}

absl::StatusOr<std::unique_ptr<FallbackDemuxer>> FakePort::OpenFallbackDemuxer(
    FallbackDemuxerRequest request, std::shared_ptr<FallbackByteSource> source,
    std::shared_ptr<FallbackDemuxerCallbacks> callbacks) {
  PortCallScope const scope;
  static_cast<void>(request);
  if (faults_.fallback_retains_recipients) {
    retained_fallback_source_ = std::move(source);
    retained_fallback_callbacks_ = std::move(callbacks);
  }
  return absl::UnimplementedError("the port has no fallback demuxer");
}

absl::Status FakePort::Log(LogLevel level, std::string_view redacted_message) {
  PortCallScope const scope;
  if (level != LogLevel::kVerbose && level != LogLevel::kDebug &&
      level != LogLevel::kInfo && level != LogLevel::kWarning &&
      level != LogLevel::kError) {
    return absl::InvalidArgumentError("invalid log level");
  }
  std::scoped_lock const lock(hooks_mutex_);
  logs_.push_back({level, std::string(redacted_message)});
  return absl::OkStatus();
}

absl::Status FakePort::SetMemoryPressureObserver(
    std::shared_ptr<MemoryPressureObserver> observer) {
  PortCallScope const scope;
  std::scoped_lock const lock(hooks_mutex_);
  if (memory_callbacks_ != 0) {
    return absl::UnavailableError("memory pressure callback is in flight");
  }
  memory_observer_ = std::move(observer);
  return absl::OkStatus();
}

absl::StatusOr<CaptionPreferences> FakePort::GetCaptionPreferences() const {
  PortCallScope const scope;
  std::scoped_lock const lock(hooks_mutex_);
  return caption_preferences_;
}

absl::Status FakePort::SetCaptionPreferencesObserver(
    std::shared_ptr<CaptionPreferencesObserver> observer) {
  PortCallScope const scope;
  std::scoped_lock const lock(hooks_mutex_);
  if (caption_callbacks_ != 0) {
    return absl::UnavailableError("platform preference callback is in flight");
  }
  caption_preferences_observer_ = std::move(observer);
  return absl::OkStatus();
}

absl::StatusOr<AudioPreferences> FakePort::GetAudioPreferences() const {
  PortCallScope const scope;
  std::scoped_lock const lock(hooks_mutex_);
  return audio_preferences_;
}

void FakePort::SetAudioPreferences(AudioPreferences preferences) {
  std::scoped_lock const lock(hooks_mutex_);
  audio_preferences_ = std::move(preferences);
}

absl::Status FakePort::SignalMemoryPressure(MemoryPressure pressure) {
  std::shared_ptr<MemoryPressureObserver> observer;
  {
    std::scoped_lock const lock(hooks_mutex_);
    if (memory_observer_ == nullptr) {
      return absl::FailedPreconditionError(
          "memory pressure observer is absent");
    }
    observer = memory_observer_;
    ++caption_callbacks_;
  }
  CallbackScope const scope;
  auto status = observer->OnMemoryPressure(pressure);
  {
    std::scoped_lock const lock(hooks_mutex_);
    --caption_callbacks_;
  }
  return status;
}

absl::Status FakePort::SignalCaptionPreferences(
    CaptionPreferences preferences) {
  std::shared_ptr<CaptionPreferencesObserver> observer;
  CaptionPreferences current;
  {
    std::scoped_lock const lock(hooks_mutex_);
    caption_preferences_ = preferences;
    current = caption_preferences_;
    observer = caption_preferences_observer_;
    if (observer == nullptr) {
      return absl::FailedPreconditionError(
          "caption preferences observer is absent");
    }
    ++caption_callbacks_;
  }
  CallbackScope const scope;
  observer->OnCaptionPreferencesChanged(current);
  {
    std::scoped_lock const lock(hooks_mutex_);
    --caption_callbacks_;
  }
  return absl::OkStatus();
}

std::vector<FakeLogEntry> FakePort::Logs() const {
  std::scoped_lock const lock(hooks_mutex_);
  return logs_;
}

}
