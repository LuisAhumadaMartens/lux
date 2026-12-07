#include "umbra/pipeline/event_queue.h"

#include <algorithm>
#include <cstdint>
#include <iterator>
#include <utility>
#include <variant>
#include <vector>

#include "umbra/base/lock.h"
#include "umbra/pipeline/media_events.h"

namespace umbra::pipeline {

void EventQueue::SetNotifyHook(NotifyHook hook) {
  base::AutoLock const lock(lock_);
  hook_ = std::move(hook);
}

void EventQueue::SetDeliveryPaused(bool paused) {
  NotifyHook notify;
  {
    base::AutoLock const lock(lock_);
    if (delivery_paused_ == paused) {
      return;
    }
    delivery_paused_ = paused;
    if (!paused && std::exchange(notify_owed_, false) && !entries_.empty()) {
      notify = hook_;
    }
  }
  if (notify) {
    notify();
  }
}

void EventQueue::Push(QueueEntry entry) {
  NotifyHook notify;
  {
    base::AutoLock const lock(lock_);
    const bool was_empty = entries_.empty();
    entries_.push_back(std::move(entry));
    if (was_empty && delivery_paused_) {
      notify_owed_ = true;
    } else if (was_empty) {
      notify = hook_;
    }
  }
  if (notify) {
    notify();
  }
}

void EventQueue::Wake() {
  NotifyHook notify;
  {
    base::AutoLock const lock(lock_);
    if (!delivery_paused_) {
      notify = hook_;
    }
  }
  if (notify) {
    notify();
  }
}

std::vector<QueueEntry> EventQueue::Drain() {
  base::AutoLock const lock(lock_);
  if (delivery_paused_) {
    notify_owed_ = notify_owed_ || !entries_.empty();
    return {};
  }
  std::vector<QueueEntry> drained(std::make_move_iterator(entries_.begin()),
                                  std::make_move_iterator(entries_.end()));
  entries_.clear();
  return drained;
}

void EventQueue::DropEvents() {
  base::AutoLock const lock(lock_);
  ++drop_count_;
  std::erase_if(entries_, [](const QueueEntry& entry) {
    return std::holds_alternative<MediaEvent>(entry);
  });
}

std::uint64_t EventQueue::DropCount() const {
  base::AutoLock const lock(lock_);
  return drop_count_;
}

bool EventQueue::HasPending(MediaEventType type) const {
  base::AutoLock const lock(lock_);
  return std::ranges::any_of(entries_, [type](const QueueEntry& entry) {
    const auto* event = std::get_if<MediaEvent>(&entry);
    return event != nullptr && event->type == type;
  });
}

bool EventQueue::empty() const {
  base::AutoLock const lock(lock_);
  return entries_.empty();
}

}
