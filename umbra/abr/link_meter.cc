#include "umbra/abr/link_meter.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>
#include <vector>

#include "absl/time/time.h"

namespace umbra::abr {

namespace {

std::uint64_t SaturatingAdd(std::uint64_t left, std::uint64_t right) {
  if (right > std::numeric_limits<std::uint64_t>::max() - left) {
    return std::numeric_limits<std::uint64_t>::max();
  }
  return left + right;
}

}

LinkMeter::LinkMeter(std::uint64_t min_sample_bytes)
    : min_sample_bytes_(std::max<std::uint64_t>(min_sample_bytes, 1)) {}

absl::Duration LinkMeter::Clip(absl::Duration at) const {
  return floor_.has_value() ? std::max(at, *floor_) : at;
}

void LinkMeter::OnBytes(std::uint64_t transfer, std::uint64_t bytes,
                        absl::Duration arrival) {
  auto [found, inserted] =
      active_.try_emplace(transfer, Active{.busy_from = Clip(arrival)});
  if (!inserted) {
    found->second.busy_from = std::min(found->second.busy_from, Clip(arrival));
  }
  found->second.window_bytes = SaturatingAdd(found->second.window_bytes, bytes);
  window_bytes_ = SaturatingAdd(window_bytes_, bytes);
}

std::optional<LinkSample> LinkMeter::OnComplete(
    std::uint64_t transfer, const LinkTransferTiming& timing) {
  const absl::Duration now = Clip(timing.completion);
  const auto found = active_.find(transfer);
  if (timing.cache_hit) {
    if (found != active_.end()) {
      window_bytes_ -= std::min(window_bytes_, found->second.window_bytes);
      active_.erase(found);
    }
    return std::nullopt;
  }
  absl::Duration begin = Clip(timing.response_start);
  if (found != active_.end()) {
    if (timing.response_start > timing.completion) {
      begin = found->second.busy_from;
    } else {
      begin = std::min(begin, found->second.busy_from);
    }
    active_.erase(found);
  } else if (timing.response_start > timing.completion) {
    begin = now;
  }
  finished_.push_back(Interval{.begin = begin, .end = now});
  if (window_bytes_ < min_sample_bytes_) {
    return std::nullopt;
  }
  const absl::Duration busy = BusyTime(now);
  if (busy <= absl::ZeroDuration()) {
    return std::nullopt;
  }
  const LinkSample sample{
      .bytes = window_bytes_,
      .busy_time = busy,
      .time_to_first_byte = std::max(
          timing.response_start - timing.request_start, absl::ZeroDuration())};
  CloseWindow(now);
  return sample;
}

void LinkMeter::OnAbandoned(std::uint64_t transfer, absl::Duration at) {
  const auto found = active_.find(transfer);
  if (found == active_.end()) {
    return;
  }
  finished_.push_back(
      Interval{.begin = found->second.busy_from, .end = Clip(at)});
  active_.erase(found);
}

void LinkMeter::Reset() {
  floor_.reset();
  window_bytes_ = 0;
  active_.clear();
  finished_.clear();
}

absl::Duration LinkMeter::BusyTime(absl::Duration now) const {
  std::vector<Interval> intervals;
  intervals.reserve(finished_.size() + active_.size());
  for (const Interval& interval : finished_) {
    if (interval.end > interval.begin) {
      intervals.push_back(interval);
    }
  }
  for (const auto& [transfer, active] : active_) {
    const absl::Duration begin = Clip(active.busy_from);
    if (now > begin) {
      intervals.push_back(Interval{.begin = begin, .end = now});
    }
  }
  std::ranges::sort(intervals, {}, &Interval::begin);
  absl::Duration total = absl::ZeroDuration();
  std::optional<Interval> open;
  for (const Interval& interval : intervals) {
    if (open.has_value() && interval.begin <= open->end) {
      open->end = std::max(open->end, interval.end);
      continue;
    }
    if (open.has_value()) {
      total += open->end - open->begin;
    }
    open = interval;
  }
  if (open.has_value()) {
    total += open->end - open->begin;
  }
  return total;
}

void LinkMeter::CloseWindow(absl::Duration at) {
  floor_ = at;
  window_bytes_ = 0;
  finished_.clear();
  for (auto& [transfer, active] : active_) {
    active.busy_from = std::max(active.busy_from, at);
    active.window_bytes = 0;
  }
}

}
