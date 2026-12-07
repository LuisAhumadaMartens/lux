#ifndef PENUMBRA_DESKTOP_VIDEO_PRESENT_FEEDBACK_H_
#define PENUMBRA_DESKTOP_VIDEO_PRESENT_FEEDBACK_H_

#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <vector>

#include "absl/status/status.h"
#include "penumbra/desktop/video/presenter.h"

namespace penumbra::desktop {

struct HostTimeBridge {
  int64_t host_ns_at_sample = 0;
  int64_t ticks_ns_at_sample = 0;

  [[nodiscard]] int64_t ToTicks(int64_t host_ns) const {
    return ticks_ns_at_sample + (host_ns - host_ns_at_sample);
  }
};

struct PresentFeedbackCounters {
  uint64_t delivered = 0;
  uint64_t discarded = 0;
  uint64_t abandoned = 0;
  uint64_t unmatched = 0;
};

class PresentFeedbackQueue {
 public:
  static constexpr size_t kDefaultCapacity = 8;

  explicit PresentFeedbackQueue(size_t capacity = kDefaultCapacity);
  ~PresentFeedbackQueue() = default;
  PresentFeedbackQueue(const PresentFeedbackQueue&) = delete;
  PresentFeedbackQueue& operator=(const PresentFeedbackQueue&) = delete;

  absl::Status Submitted(uint64_t refresh_sequence);
  void Presented(uint64_t refresh_sequence, int64_t actual_present_ticks_ns);
  void Discarded(uint64_t refresh_sequence);
  [[nodiscard]] std::vector<PresentFeedback> TakeReady();
  [[nodiscard]] size_t Pending() const;
  [[nodiscard]] PresentFeedbackCounters Counters() const;

 private:
  enum class Outcome : uint8_t { kPending, kPresented, kDiscarded };

  struct Entry {
    uint64_t refresh_sequence = 0;
    Outcome outcome = Outcome::kPending;
    int64_t actual_present_ticks_ns = 0;
  };

  void Resolve(uint64_t refresh_sequence, Outcome outcome, int64_t ticks_ns);

  const size_t capacity_;
  mutable std::mutex mutex_;
  std::deque<Entry> entries_;
  std::optional<uint64_t> last_submitted_;
  PresentFeedbackCounters counters_;
};

}

#endif
