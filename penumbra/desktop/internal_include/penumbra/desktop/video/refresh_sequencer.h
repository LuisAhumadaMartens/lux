#ifndef PENUMBRA_DESKTOP_VIDEO_REFRESH_SEQUENCER_H_
#define PENUMBRA_DESKTOP_VIDEO_REFRESH_SEQUENCER_H_

#include <cstdint>

#include "penumbra/desktop/video/presenter.h"

namespace penumbra::desktop {

enum class RefreshState : uint8_t {
  kIdle,
  kArmed,
  kOpen,
};

class DisplayLinkSwitch {
 public:
  virtual ~DisplayLinkSwitch() = default;
  virtual void SetPaused(bool paused) = 0;
};

struct RefreshCounters {
  uint64_t requests = 0;
  uint64_t opened = 0;
  uint64_t submitted = 0;
  uint64_t skipped = 0;
  uint64_t spurious = 0;
};

class RefreshSequencer {
 public:
  explicit RefreshSequencer(DisplayLinkSwitch& link);
  ~RefreshSequencer() = default;
  RefreshSequencer(const RefreshSequencer&) = delete;
  RefreshSequencer& operator=(const RefreshSequencer&) = delete;

  void Request(RefreshDemand demand);
  [[nodiscard]] bool Open();
  void Submit();
  void Close();

  [[nodiscard]] RefreshState State() const { return state_; }
  [[nodiscard]] bool IsOpen() const { return state_ == RefreshState::kOpen; }
  [[nodiscard]] bool Continuous() const { return continuous_; }
  [[nodiscard]] RefreshCounters Counters() const { return counters_; }

 private:
  DisplayLinkSwitch& link_;
  RefreshState state_ = RefreshState::kIdle;
  bool continuous_ = false;
  bool single_pending_ = false;
  bool submitted_ = false;
  RefreshCounters counters_;
};

}

#endif
