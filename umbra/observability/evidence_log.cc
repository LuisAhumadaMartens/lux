#include "umbra/observability/evidence_log.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "absl/time/time.h"
#include "penumbra/interface/evidence.h"
#include "umbra/base/tick_clock.h"
#include "umbra/base/time_ticks.h"

namespace umbra::observability {
namespace {

constexpr size_t kMinimumCapacity = 2;
constexpr size_t kMaximumCapacity = size_t{1} << 20U;

size_t RoundCapacity(size_t capacity) {
  return std::bit_ceil(
      std::clamp(capacity, kMinimumCapacity, kMaximumCapacity));
}

}

EvidenceLog::EvidenceLog(size_t capacity)
    : EvidenceLog(base::GetDefaultTickClock(), capacity) {}

EvidenceLog::EvidenceLog(const base::TickClock& clock, size_t capacity)
    : clock_(clock), cells_(RoundCapacity(capacity)), mask_(cells_.size() - 1) {
  uint64_t sequence = 0;
  for (Cell& cell : cells_) {
    cell.sequence.store(sequence, std::memory_order_relaxed);
    ++sequence;
  }
}

void EvidenceLog::Record(const penumbra::EvidenceRecord& record) noexcept {
  const int64_t now =
      record.monotonic_ns == penumbra::kEvidenceUnknown ? NowNs() : 0;
  uint64_t position = enqueue_.load(std::memory_order_relaxed);
  Cell* cell = nullptr;
  for (;;) {
    cell = &cells_[position & mask_];
    const uint64_t sequence = cell->sequence.load(std::memory_order_acquire);
    if (sequence == position) {
      if (enqueue_.compare_exchange_weak(position, position + 1,
                                         std::memory_order_relaxed)) {
        break;
      }
      continue;
    }
    if (sequence < position) {
      pending_lost_.fetch_add(1, std::memory_order_relaxed);
      lost_.fetch_add(1, std::memory_order_relaxed);
      return;
    }
    position = enqueue_.load(std::memory_order_relaxed);
  }
  cell->record = record;
  if (record.monotonic_ns == penumbra::kEvidenceUnknown) {
    cell->record.monotonic_ns = now;
  }
  cell->sequence.store(position + 1, std::memory_order_release);
  recorded_.fetch_add(1, std::memory_order_relaxed);
}

size_t EvidenceLog::Drain(std::vector<penumbra::EvidenceRecord>& records) {
  size_t drained = 0;
  for (;;) {
    Cell& cell = cells_[dequeue_ & mask_];
    if (cell.sequence.load(std::memory_order_acquire) != dequeue_ + 1) {
      break;
    }
    records.push_back(cell.record);
    cell.sequence.store(dequeue_ + mask_ + 1, std::memory_order_release);
    ++dequeue_;
    ++drained;
  }
  const uint64_t lost = pending_lost_.exchange(0, std::memory_order_relaxed);
  if (lost > 0) {
    records.push_back({.kind = penumbra::EvidenceKind::kLost,
                       .detail = 0,
                       .track_id = 0,
                       .ticket = 0,
                       .monotonic_ns = NowNs(),
                       .media_time_us = penumbra::kEvidenceUnknown,
                       .clock_time_us = penumbra::kEvidenceUnknown,
                       .duration_us = penumbra::kEvidenceUnknown,
                       .count = static_cast<int64_t>(lost),
                       .value = penumbra::kEvidenceUnknown});
    ++drained;
  }
  return drained;
}

uint64_t EvidenceLog::Recorded() const noexcept {
  return recorded_.load(std::memory_order_relaxed);
}

uint64_t EvidenceLog::Lost() const noexcept {
  return lost_.load(std::memory_order_relaxed);
}

int64_t EvidenceLog::NowNs() const noexcept {
  return absl::ToInt64Nanoseconds(clock_.NowTicks().SinceOrigin());
}

}
