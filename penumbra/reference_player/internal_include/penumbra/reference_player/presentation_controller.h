#ifndef PENUMBRA_REFERENCE_PLAYER_PRESENTATION_CONTROLLER_H_
#define PENUMBRA_REFERENCE_PLAYER_PRESENTATION_CONTROLLER_H_

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/stream_info.h"

namespace penumbra {

enum class PresentationPhase : uint8_t {
  kPrerolling,
  kReady,
  kPresenting,
  kEnded,
};

struct StreamFlowLimits {
  TimeDelta preroll = TimeDelta::Zero();
  size_t preroll_units = 0;
  TimeDelta high_watermark = TimeDelta::FromSeconds(1);
  size_t max_units = 0;
};

struct StreamFlowConfig {
  uint32_t track_id = 0;
  StreamType type = StreamType::kVideo;
  StreamFlowLimits limits;
};

struct StreamOutputLevel {
  TimeDelta buffered = TimeDelta::Zero();
  size_t units = 0;
  bool input_ended = false;
  bool drained = false;
  bool underrun = false;
};

struct PresentationDecision {
  std::vector<StateChanged> events;
  std::vector<uint32_t> grantable;
  bool clock_running = false;
};

class PresentationController {
 public:
  [[nodiscard]] static StreamFlowLimits DefaultLimits(StreamType type);
  [[nodiscard]] static absl::StatusOr<PresentationController> Create(
      std::vector<StreamFlowConfig> streams, bool allow_preroll);

  absl::Status SetRate(double rate);
  void Reset();
  [[nodiscard]] PresentationDecision Update(
      std::span<const StreamOutputLevel> levels);

  [[nodiscard]] PresentationPhase Phase() const { return phase_; }
  [[nodiscard]] bool ClockRunning() const {
    return phase_ == PresentationPhase::kPresenting;
  }
  [[nodiscard]] double Rate() const { return rate_; }
  [[nodiscard]] std::optional<uint32_t> MasterTrack() const;

 private:
  PresentationController(std::vector<StreamFlowConfig> streams,
                         bool allow_preroll);

  [[nodiscard]] std::optional<size_t> MasterIndex() const;
  [[nodiscard]] bool Full(size_t index, const StreamOutputLevel& level) const;
  [[nodiscard]] bool Prerolled(size_t index,
                               const StreamOutputLevel& level) const;
  [[nodiscard]] bool AllPrerolled(
      std::span<const StreamOutputLevel> levels) const;
  [[nodiscard]] bool MasterStarved(
      std::span<const StreamOutputLevel> levels) const;
  void FinishDrainedStreams(std::span<const StreamOutputLevel> levels,
                            PresentationDecision& decision);
  void Advance(std::span<const StreamOutputLevel> levels,
               PresentationDecision& decision);

  std::vector<StreamFlowConfig> streams_;
  std::vector<bool> finished_;
  bool allow_preroll_ = false;
  PresentationPhase phase_ = PresentationPhase::kPrerolling;
  double rate_ = 0.0;
};

}

#endif
