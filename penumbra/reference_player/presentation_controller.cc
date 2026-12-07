#include "penumbra/reference_player/presentation_controller.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"

namespace penumbra {
namespace {

constexpr int64_t kAudioPrerollMilliseconds = 200;
constexpr int64_t kHighWatermarkMilliseconds = 1000;
constexpr size_t kVideoPrerollFrames = 1;
constexpr size_t kVideoMaxFrames = 8;

bool Exhausted(const StreamOutputLevel& level) {
  return level.units == 0 && level.buffered <= TimeDelta::Zero();
}

void Emit(PlayerState state, PresentationDecision& decision) {
  decision.events.push_back({.state = state, .track_id = std::nullopt});
}

absl::Status ValidateStream(const StreamFlowConfig& stream) {
  if (stream.type != StreamType::kVideo && stream.type != StreamType::kAudio) {
    return absl::InvalidArgumentError(
        "presentation flow covers audio and video streams");
  }
  const StreamFlowLimits& limits = stream.limits;
  if (!limits.preroll.is_finite() || limits.preroll < TimeDelta::Zero()) {
    return absl::InvalidArgumentError(
        "preroll must be finite and not negative");
  }
  if (!limits.high_watermark.is_finite() ||
      limits.high_watermark <= TimeDelta::Zero()) {
    return absl::InvalidArgumentError(
        "high watermark must be finite and positive");
  }
  if (limits.preroll == TimeDelta::Zero() && limits.preroll_units == 0) {
    return absl::InvalidArgumentError(
        "a stream needs a preroll duration or a preroll unit count");
  }
  return absl::OkStatus();
}

}

StreamFlowLimits PresentationController::DefaultLimits(StreamType type) {
  if (type == StreamType::kAudio) {
    return {.preroll = TimeDelta::FromMilliseconds(kAudioPrerollMilliseconds),
            .preroll_units = 0,
            .high_watermark =
                TimeDelta::FromMilliseconds(kHighWatermarkMilliseconds),
            .max_units = 0};
  }
  return {
      .preroll = TimeDelta::Zero(),
      .preroll_units = kVideoPrerollFrames,
      .high_watermark = TimeDelta::FromMilliseconds(kHighWatermarkMilliseconds),
      .max_units = kVideoMaxFrames};
}

absl::StatusOr<PresentationController> PresentationController::Create(
    std::vector<StreamFlowConfig> streams, bool allow_preroll) {
  if (streams.empty()) {
    return absl::InvalidArgumentError("presentation flow needs a stream");
  }
  for (size_t index = 0; index < streams.size(); ++index) {
    absl::Status status = ValidateStream(streams[index]);
    if (!status.ok()) {
      return status;
    }
    for (size_t earlier = 0; earlier < index; ++earlier) {
      if (streams[earlier].track_id == streams[index].track_id) {
        return absl::InvalidArgumentError("duplicate track identifier");
      }
    }
  }
  return PresentationController(std::move(streams), allow_preroll);
}

PresentationController::PresentationController(
    std::vector<StreamFlowConfig> streams, bool allow_preroll)
    : streams_(std::move(streams)),
      finished_(streams_.size(), false),
      allow_preroll_(allow_preroll) {}

absl::Status PresentationController::SetRate(double rate) {
  if (!std::isfinite(rate) || rate < 0.0) {
    return absl::InvalidArgumentError("invalid playback rate");
  }
  rate_ = rate;
  return absl::OkStatus();
}

void PresentationController::Reset() {
  std::ranges::fill(finished_, false);
  phase_ = PresentationPhase::kPrerolling;
}

std::optional<size_t> PresentationController::MasterIndex() const {
  for (const StreamType type : {StreamType::kAudio, StreamType::kVideo}) {
    for (size_t index = 0; index < streams_.size(); ++index) {
      if (streams_[index].type == type && !finished_[index]) {
        return index;
      }
    }
  }
  return std::nullopt;
}

std::optional<uint32_t> PresentationController::MasterTrack() const {
  const std::optional<size_t> index = MasterIndex();
  if (!index.has_value()) {
    return std::nullopt;
  }
  return streams_[*index].track_id;
}

bool PresentationController::Full(size_t index,
                                  const StreamOutputLevel& level) const {
  const StreamFlowLimits& limits = streams_[index].limits;
  return level.buffered >= limits.high_watermark ||
         (limits.max_units != 0 && level.units >= limits.max_units);
}

bool PresentationController::Prerolled(size_t index,
                                       const StreamOutputLevel& level) const {
  if (finished_[index] || level.drained || Full(index, level)) {
    return true;
  }
  const StreamFlowLimits& limits = streams_[index].limits;
  return level.buffered >= limits.preroll &&
         level.units >= limits.preroll_units;
}

bool PresentationController::AllPrerolled(
    std::span<const StreamOutputLevel> levels) const {
  for (size_t index = 0; index < streams_.size(); ++index) {
    if (!Prerolled(index, levels[index])) {
      return false;
    }
  }
  return true;
}

bool PresentationController::MasterStarved(
    std::span<const StreamOutputLevel> levels) const {
  const std::optional<size_t> master = MasterIndex();
  if (!master.has_value()) {
    return false;
  }
  const StreamOutputLevel& level = levels[*master];
  if (level.input_ended || level.drained) {
    return false;
  }
  return level.underrun || Exhausted(level);
}

void PresentationController::FinishDrainedStreams(
    std::span<const StreamOutputLevel> levels, PresentationDecision& decision) {
  for (size_t index = 0; index < streams_.size(); ++index) {
    if (finished_[index] || !levels[index].drained ||
        !Exhausted(levels[index])) {
      continue;
    }
    finished_[index] = true;
    decision.events.push_back({.state = PlayerState::kEndOfStream,
                               .track_id = streams_[index].track_id});
  }
  if (!MasterIndex().has_value()) {
    phase_ = PresentationPhase::kEnded;
    Emit(PlayerState::kEndOfStream, decision);
  }
}

void PresentationController::Advance(std::span<const StreamOutputLevel> levels,
                                     PresentationDecision& decision) {
  switch (phase_) {
    case PresentationPhase::kPrerolling:
      if (!AllPrerolled(levels)) {
        return;
      }
      phase_ = PresentationPhase::kReady;
      Emit(PlayerState::kReady, decision);
      if (rate_ > 0.0) {
        phase_ = PresentationPhase::kPresenting;
        Emit(PlayerState::kPresenting, decision);
      }
      return;
    case PresentationPhase::kReady:
      if (rate_ > 0.0) {
        phase_ = PresentationPhase::kPresenting;
        Emit(PlayerState::kPresenting, decision);
      }
      return;
    case PresentationPhase::kPresenting:
      if (MasterStarved(levels)) {
        phase_ = PresentationPhase::kPrerolling;
        Emit(PlayerState::kStarved, decision);
        return;
      }
      if (rate_ <= 0.0) {
        phase_ = PresentationPhase::kReady;
        Emit(PlayerState::kReady, decision);
      }
      return;
    case PresentationPhase::kEnded:
      return;
  }
}

PresentationDecision PresentationController::Update(
    std::span<const StreamOutputLevel> levels) {
  PresentationDecision decision;
  assert(levels.size() == streams_.size());
  if (levels.size() != streams_.size() || phase_ == PresentationPhase::kEnded) {
    decision.clock_running = ClockRunning();
    return decision;
  }
  FinishDrainedStreams(levels, decision);
  if (phase_ != PresentationPhase::kEnded) {
    Advance(levels, decision);
    if (allow_preroll_ || rate_ > 0.0) {
      for (size_t index = 0; index < streams_.size(); ++index) {
        if (!finished_[index] && !levels[index].input_ended &&
            !Full(index, levels[index])) {
          decision.grantable.push_back(streams_[index].track_id);
        }
      }
    }
  }
  decision.clock_running = ClockRunning();
  return decision;
}

}
