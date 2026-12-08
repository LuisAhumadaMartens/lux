#include "penumbra/desktop/video/refresh_sequencer.h"

#include "penumbra/desktop/video/presenter.h"

namespace penumbra::desktop {

RefreshSequencer::RefreshSequencer(DisplayLinkSwitch& link) : link_(link) {
  link_.SetPaused(true);
}

void RefreshSequencer::Request(RefreshDemand demand) {
  ++counters_.requests;
  if (demand == RefreshDemand::kContinuous) {
    continuous_ = true;
  } else {
    continuous_ = false;
    single_pending_ = true;
  }
  if (state_ == RefreshState::kIdle) {
    state_ = RefreshState::kArmed;
    link_.SetPaused(false);
  }
}

bool RefreshSequencer::Open() {
  if (state_ != RefreshState::kArmed) {
    ++counters_.spurious;
    return false;
  }
  state_ = RefreshState::kOpen;
  single_pending_ = false;
  submitted_ = false;
  ++counters_.opened;
  return true;
}

void RefreshSequencer::Submit() {
  if (state_ != RefreshState::kOpen || submitted_) {
    return;
  }
  submitted_ = true;
  ++counters_.submitted;
}

void RefreshSequencer::Close() {
  if (state_ != RefreshState::kOpen) {
    return;
  }
  if (!submitted_) {
    ++counters_.skipped;
  }
  submitted_ = false;
  if (continuous_ || single_pending_) {
    state_ = RefreshState::kArmed;
    return;
  }
  state_ = RefreshState::kIdle;
  link_.SetPaused(true);
}

}
