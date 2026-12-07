#include "umbra/pipeline/buffer_manager.h"

#include <algorithm>
#include <cstdint>
#include <optional>

#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"

namespace umbra::pipeline {

BufferManager::BufferManager() = default;

BufferManager::BufferManager(Config config) : config_(config) {}

bool BufferManager::ValidateConfig(const Config& config) {
  return config.forward_goal_ms >= 1000 && config.forward_goal_ms <= 600000 &&
         config.back_goal_ms >= 0 && config.back_goal_ms <= 600000 &&
         config.start_threshold_ms >= 0 && config.start_threshold_ms <= 60000 &&
         config.rebuffer_threshold_ms >= 0 &&
         config.rebuffer_threshold_ms <= 60000 && config.video_max_bytes > 0 &&
         config.audio_max_bytes > 0;
}

bool BufferManager::SetConfig(Config config) {
  if (!ValidateConfig(config)) {
    return false;
  }
  config_ = config;
  return true;
}

void BufferManager::SetPortBudgets(penumbra::BufferBudgets budgets) {
  port_budgets_ = budgets;
}

void BufferManager::SetMemoryPressure(penumbra::MemoryPressure pressure) {
  if (pressure == penumbra::MemoryPressure::kNormal) {
    pressure_.reset();
  } else {
    pressure_ = pressure;
  }
}

bool BufferManager::CanFetch(penumbra::StreamType type,
                             penumbra::MediaTime position,
                             penumbra::MediaTime buffered_end,
                             std::uint64_t stored_bytes,
                             std::int64_t goal_limit_ms) const {
  if (!position.is_finite()) {
    return false;
  }
  const std::int64_t ahead_ms =
      buffered_end.is_finite()
          ? std::max<std::int64_t>(
                0, (buffered_end - position).InMicroseconds() / 1000)
          : 0;
  const std::int64_t goal_ms =
      std::min(EffectiveForwardGoalMs(), goal_limit_ms);
  return ahead_ms < goal_ms && WithinBudget(type, stored_bytes);
}

bool BufferManager::WithinBudget(penumbra::StreamType type,
                                 std::uint64_t stored_bytes) const {
  return stored_bytes < BudgetFor(type);
}

penumbra::MediaTime BufferManager::BackCutoff(
    penumbra::MediaTime position) const {
  if (pressure_.has_value()) {
    return position;
  }
  return position - penumbra::TimeDelta::FromMilliseconds(config_.back_goal_ms);
}

std::int64_t BufferManager::EffectiveForwardGoalMs() const {
  if (pressure_ == penumbra::MemoryPressure::kModerate) {
    return std::max<std::int64_t>(1000, config_.forward_goal_ms * 3 / 4);
  }
  if (pressure_ == penumbra::MemoryPressure::kCritical) {
    return std::max<std::int64_t>(1000, config_.forward_goal_ms / 2);
  }
  return config_.forward_goal_ms;
}

std::uint64_t BufferManager::BudgetFor(penumbra::StreamType type) const {
  const std::uint64_t configured = type == penumbra::StreamType::kAudio
                                       ? config_.audio_max_bytes
                                       : config_.video_max_bytes;
  const std::optional<std::uint64_t>& port_budget =
      type == penumbra::StreamType::kAudio ? port_budgets_.audio_max_bytes
                                           : port_budgets_.video_max_bytes;
  const std::uint64_t effective =
      port_budget.has_value() ? std::min(configured, *port_budget) : configured;
  if (pressure_ == penumbra::MemoryPressure::kModerate) {
    return (effective / 4 * 3) + ((effective % 4 * 3) / 4);
  }
  if (pressure_ == penumbra::MemoryPressure::kCritical) {
    return std::max<std::uint64_t>(1, effective / 2);
  }
  return effective;
}

}
