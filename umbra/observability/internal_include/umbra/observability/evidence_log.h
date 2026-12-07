#ifndef UMBRA_OBSERVABILITY_EVIDENCE_LOG_H_
#define UMBRA_OBSERVABILITY_EVIDENCE_LOG_H_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "penumbra/interface/evidence.h"
#include "umbra/base/tick_clock.h"

namespace umbra::observability {

class EvidenceLog final : public penumbra::EvidenceRecorder {
 public:
  static constexpr size_t kDefaultCapacity = 4096;

  explicit EvidenceLog(size_t capacity = kDefaultCapacity);
  EvidenceLog(const base::TickClock& clock, size_t capacity);
  EvidenceLog(const EvidenceLog&) = delete;
  EvidenceLog& operator=(const EvidenceLog&) = delete;
  ~EvidenceLog() override = default;

  void Record(const penumbra::EvidenceRecord& record) noexcept override;
  [[nodiscard]] int64_t NowNs() const noexcept override;

  size_t Drain(std::vector<penumbra::EvidenceRecord>& records);

  [[nodiscard]] size_t Capacity() const noexcept { return cells_.size(); }
  [[nodiscard]] uint64_t Recorded() const noexcept;
  [[nodiscard]] uint64_t Lost() const noexcept;

 private:
  struct Cell {
    std::atomic<uint64_t> sequence{0};
    penumbra::EvidenceRecord record;
  };

  const base::TickClock& clock_;
  std::vector<Cell> cells_;
  uint64_t mask_;
  std::atomic<uint64_t> enqueue_{0};
  uint64_t dequeue_ = 0;
  std::atomic<uint64_t> pending_lost_{0};
  std::atomic<uint64_t> recorded_{0};
  std::atomic<uint64_t> lost_{0};
};

}

#endif
