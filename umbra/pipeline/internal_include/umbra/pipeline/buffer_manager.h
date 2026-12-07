#ifndef UMBRA_PIPELINE_BUFFER_MANAGER_H_
#define UMBRA_PIPELINE_BUFFER_MANAGER_H_

#include <cstdint>
#include <optional>

#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"

namespace umbra::pipeline {

class BufferManager {
 public:
  struct Config {
    std::int64_t forward_goal_ms = 30000;
    std::int64_t back_goal_ms = 10000;
    std::int64_t start_threshold_ms = 1000;
    std::int64_t rebuffer_threshold_ms = 4000;
    std::uint64_t video_max_bytes = std::uint64_t{128} * 1024U * 1024U;
    std::uint64_t audio_max_bytes = std::uint64_t{16} * 1024U * 1024U;
  };

  BufferManager();
  explicit BufferManager(Config config);

  [[nodiscard]] static bool ValidateConfig(const Config& config);
  [[nodiscard]] bool SetConfig(Config config);
  void SetPortBudgets(penumbra::BufferBudgets budgets);
  void SetMemoryPressure(penumbra::MemoryPressure pressure);
  [[nodiscard]] bool CanFetch(penumbra::StreamType type,
                              penumbra::MediaTime position,
                              penumbra::MediaTime buffered_end,
                              std::uint64_t stored_bytes,
                              std::int64_t goal_limit_ms) const;
  [[nodiscard]] bool WithinBudget(penumbra::StreamType type,
                                  std::uint64_t stored_bytes) const;
  [[nodiscard]] penumbra::MediaTime BackCutoff(
      penumbra::MediaTime position) const;
  [[nodiscard]] const Config& GetConfig() const { return config_; }
  [[nodiscard]] std::int64_t EffectiveForwardGoalMs() const;

 private:
  [[nodiscard]] std::uint64_t BudgetFor(penumbra::StreamType type) const;

  Config config_;
  std::optional<penumbra::MemoryPressure> pressure_;
  penumbra::BufferBudgets port_budgets_;
};

}

#endif
