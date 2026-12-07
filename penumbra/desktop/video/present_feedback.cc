#include "penumbra/desktop/video/present_feedback.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <vector>

#include "absl/status/status.h"
#include "penumbra/desktop/video/presenter.h"

namespace penumbra::desktop {

PresentFeedbackQueue::PresentFeedbackQueue(size_t capacity)
    : capacity_(std::max<size_t>(capacity, 1)) {}

absl::Status PresentFeedbackQueue::Submitted(uint64_t refresh_sequence) {
  const std::scoped_lock lock(mutex_);
  if (last_submitted_.has_value() && refresh_sequence <= *last_submitted_) {
    return absl::InvalidArgumentError(
        "Refresh sequences must be submitted in increasing order");
  }
  last_submitted_ = refresh_sequence;
  if (entries_.size() == capacity_) {
    ++counters_.abandoned;
    entries_.pop_front();
  }
  entries_.push_back(Entry{.refresh_sequence = refresh_sequence,
                           .outcome = Outcome::kPending,
                           .actual_present_ticks_ns = 0});
  return absl::OkStatus();
}

void PresentFeedbackQueue::Presented(uint64_t refresh_sequence,
                                     int64_t actual_present_ticks_ns) {
  Resolve(
      refresh_sequence,
      actual_present_ticks_ns > 0 ? Outcome::kPresented : Outcome::kDiscarded,
      actual_present_ticks_ns);
}

void PresentFeedbackQueue::Discarded(uint64_t refresh_sequence) {
  Resolve(refresh_sequence, Outcome::kDiscarded, 0);
}

void PresentFeedbackQueue::Resolve(uint64_t refresh_sequence, Outcome outcome,
                                   int64_t ticks_ns) {
  const std::scoped_lock lock(mutex_);
  const auto entry =
      std::ranges::find(entries_, refresh_sequence, &Entry::refresh_sequence);
  if (entry == entries_.end() || entry->outcome != Outcome::kPending) {
    ++counters_.unmatched;
    return;
  }
  entry->outcome = outcome;
  entry->actual_present_ticks_ns = ticks_ns;
}

std::vector<PresentFeedback> PresentFeedbackQueue::TakeReady() {
  const std::scoped_lock lock(mutex_);
  std::vector<PresentFeedback> ready;
  while (!entries_.empty() && entries_.front().outcome != Outcome::kPending) {
    const Entry& entry = entries_.front();
    if (entry.outcome == Outcome::kPresented) {
      ready.push_back(PresentFeedback{
          .refresh_sequence = entry.refresh_sequence,
          .actual_present_ticks_ns = entry.actual_present_ticks_ns});
      ++counters_.delivered;
    } else {
      ++counters_.discarded;
    }
    entries_.pop_front();
  }
  return ready;
}

size_t PresentFeedbackQueue::Pending() const {
  const std::scoped_lock lock(mutex_);
  return entries_.size();
}

PresentFeedbackCounters PresentFeedbackQueue::Counters() const {
  const std::scoped_lock lock(mutex_);
  return counters_;
}

}
