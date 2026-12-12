#ifndef PENUMBRA_INTERFACE_DROP_ATTRIBUTION_H_
#define PENUMBRA_INTERFACE_DROP_ATTRIBUTION_H_

#include <cstdint>
#include <optional>

#include "penumbra/interface/media_time.h"

namespace penumbra {

enum class DropCause : uint8_t { kDecodeLate, kPresentLate };

struct DropTriggerEvent {
  uint64_t decode_late = 0;
  uint64_t frames_due = 0;
  int32_t max_percent = 0;
  TimeDelta window;
  int32_t coded_height = 0;
};

class DropAttribution {
 public:
  DropAttribution(int32_t max_percent, TimeDelta window)
      : max_percent_(max_percent), window_(window) {}

  void Reconfigure(int32_t max_percent, TimeDelta window) {
    max_percent_ = max_percent;
    window_ = window;
  }

  void RestartWindow() {
    window_start_ = TimeDelta::Unknown();
    window_due_ = 0;
    window_decode_late_ = 0;
  }

  std::optional<DropTriggerEvent> RecordFrameDue(TimeDelta now) {
    auto event = Advance(now);
    ++window_due_;
    return event;
  }

  std::optional<DropTriggerEvent> RecordDrop(DropCause cause, TimeDelta now) {
    auto event = Advance(now);
    if (cause == DropCause::kDecodeLate) {
      ++window_decode_late_;
      ++decode_late_total_;
    } else {
      ++present_late_total_;
    }
    return event;
  }

  std::optional<DropTriggerEvent> RecordBatch(uint64_t frames_due,
                                              uint64_t decode_late,
                                              TimeDelta now) {
    auto event = Advance(now);
    window_due_ += frames_due;
    window_decode_late_ += decode_late;
    decode_late_total_ += decode_late;
    return event;
  }

  std::optional<DropTriggerEvent> Poll(TimeDelta now) { return Advance(now); }

  [[nodiscard]] uint64_t DecodeLate() const { return decode_late_total_; }
  [[nodiscard]] uint64_t PresentLate() const { return present_late_total_; }
  [[nodiscard]] uint64_t Triggers() const { return triggers_; }

 private:
  std::optional<DropTriggerEvent> Advance(TimeDelta now) {
    if (window_start_.is_unknown()) {
      window_start_ = now;
      return std::nullopt;
    }
    if (!window_.is_finite() || window_ <= TimeDelta::Zero() ||
        now - window_start_ < window_) {
      return std::nullopt;
    }
    std::optional<DropTriggerEvent> event;
    if (window_due_ > 0 &&
        window_decode_late_ * 100 >
            window_due_ *
                static_cast<uint64_t>(max_percent_ < 0 ? 0 : max_percent_)) {
      event = DropTriggerEvent{.decode_late = window_decode_late_,
                               .frames_due = window_due_,
                               .max_percent = max_percent_,
                               .window = window_,
                               .coded_height = 0};
      ++triggers_;
    }
    window_start_ = now;
    window_due_ = 0;
    window_decode_late_ = 0;
    return event;
  }

  int32_t max_percent_;
  TimeDelta window_;
  TimeDelta window_start_ = TimeDelta::Unknown();
  uint64_t window_due_ = 0;
  uint64_t window_decode_late_ = 0;
  uint64_t decode_late_total_ = 0;
  uint64_t present_late_total_ = 0;
  uint64_t triggers_ = 0;
};

}

#endif
