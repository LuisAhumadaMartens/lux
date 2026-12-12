#include "penumbra/reference_player/time_stretcher.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

#include "penumbra/interface/media_time.h"

namespace penumbra {
namespace {

constexpr int32_t kMinimumWindowFrames = 64;
constexpr int32_t kWindowDivisor = 50;
constexpr int32_t kSearchDivisor = 200;
constexpr int64_t kCoarseCandidateStride = 4;
constexpr double kMicrosecondsPerSecond = 1'000'000.0;
constexpr double kLeadSlewPerFrame = 0.25;
constexpr int32_t kHandOverRampDivisor = 1000;
constexpr int64_t kMaximumLeadSteps = 3;
constexpr double kQuietStartEnergyRatio = 1.0 / 16.0;

double Energy(std::span<const float> samples) {
  double energy = 0.0;
  for (const double sample : samples) {
    energy += sample * sample;
  }
  return energy;
}

bool HasQuietStart(std::span<const float> samples, size_t half) {
  return Energy(samples.first(half)) <=
         kQuietStartEnergyRatio * Energy(samples.last(half));
}

}

TimeStretcher::TimeStretcher(int32_t sample_rate, int32_t channel_count)
    : sample_rate_(std::max(sample_rate, 1)),
      channels_(static_cast<size_t>(std::max(channel_count, 1))),
      window_(std::max(kMinimumWindowFrames,
                       (sample_rate_ / kWindowDivisor) & ~int32_t{1})),
      overlap_(window_ / 2),
      search_(std::max(1, sample_rate_ / kSearchDivisor)) {}

void TimeStretcher::SetRate(double rate) {
  if (!std::isfinite(rate) || rate <= 0.0) {
    return;
  }
  rate_ = std::clamp(rate, kMinimumRate, kMaximumRate);
}

int64_t TimeStretcher::FrameCountOf(const std::vector<float>& samples) const {
  return static_cast<int64_t>(samples.size() / channels_);
}

int64_t TimeStretcher::FrameCount() const {
  return static_cast<int64_t>(input_.size() / channels_);
}

void TimeStretcher::Push(std::span<const float> samples, MediaTime start) {
  const size_t usable = samples.size() - (samples.size() % channels_);
  if (usable == 0) {
    return;
  }
  anchors_.push_back({.frame = Total(), .time = start});
  input_.insert(input_.end(), samples.begin(),
                samples.begin() + static_cast<std::ptrdiff_t>(usable));
}

MediaTime TimeStretcher::TimeAt(double position) const {
  if (anchors_.empty()) {
    return MediaTime::Unknown();
  }
  const auto frame = static_cast<int64_t>(std::floor(position));
  const Anchor* anchor = &anchors_.front();
  for (const Anchor& candidate : anchors_) {
    if (candidate.frame > frame) {
      break;
    }
    anchor = &candidate;
  }
  if (!anchor->time.is_finite()) {
    return MediaTime::Unknown();
  }
  const double offset = (position - static_cast<double>(anchor->frame)) *
                        kMicrosecondsPerSecond /
                        static_cast<double>(sample_rate_);
  return anchor->time + TimeDelta::FromMicroseconds(
                            static_cast<int64_t>(std::llround(offset)));
}

std::ptrdiff_t TimeStretcher::Samples(int64_t frames) const {
  return static_cast<std::ptrdiff_t>(frames) *
         static_cast<std::ptrdiff_t>(channels_);
}

int64_t TimeStretcher::BestCandidate(int64_t lowest, int64_t highest) const {
  const auto score = [this](int64_t candidate) {
    const auto base = static_cast<size_t>(Samples(candidate - origin_));
    double correlation = 0.0;
    double energy = 0.0;
    for (size_t index = 0; index < tail_.size(); ++index) {
      const double sample = input_[base + index];
      correlation += static_cast<double>(tail_[index]) * sample;
      energy += sample * sample;
    }
    return energy > 0.0 ? correlation / std::sqrt(energy) : 0.0;
  };
  int64_t best = (lowest + highest) / 2;
  double best_score = score(best);
  const auto consider = [&score, &best, &best_score](int64_t candidate) {
    const double value = score(candidate);
    if (value > best_score) {
      best_score = value;
      best = candidate;
    }
  };
  for (int64_t candidate = lowest; candidate <= highest;
       candidate += kCoarseCandidateStride) {
    consider(candidate);
  }
  const int64_t coarse = best;
  const int64_t last = std::min(coarse + kCoarseCandidateStride - 1, highest);
  for (int64_t candidate =
           std::max(coarse - kCoarseCandidateStride + 1, lowest);
       candidate <= last; ++candidate) {
    consider(candidate);
  }
  return best;
}

void TimeStretcher::Begin(Cursor& cursor, double position) const {
  cursor.started = true;
  cursor.first_position = position;
  cursor.last_position = position;
  cursor.block->content_start = TimeAt(position);
}

void TimeStretcher::End(Cursor& cursor) const {
  if (!cursor.started) {
    return;
  }
  const MediaTime end = TimeAt(cursor.last_position);
  if (cursor.block->content_start.is_finite() && end.is_finite()) {
    cursor.block->content_duration =
        std::max(end - cursor.block->content_start, TimeDelta::Zero());
    return;
  }
  cursor.block->content_duration =
      TimeDelta::FromMicroseconds(static_cast<int64_t>(std::llround(
          std::max(cursor.last_position - cursor.first_position, 0.0) *
          kMicrosecondsPerSecond / static_cast<double>(sample_rate_))));
}

void TimeStretcher::EmitFirst(Cursor& cursor, int64_t frames) {
  if (!cursor.started) {
    Begin(cursor, static_cast<double>(origin_));
  }
  cursor.block->samples.insert(cursor.block->samples.end(), input_.begin(),
                               input_.begin() + Samples(frames));
  tail_.assign(input_.begin() + Samples(overlap_),
               input_.begin() + Samples(window_));
  content_position_ =
      static_cast<double>(origin_) + (static_cast<double>(frames) * rate_);
  lead_ = 0.0;
  label_position_ = content_position_;
  cursor.last_position = label_position_;
  ideal_ = static_cast<double>(origin_) + (overlap_ * rate_);
  primed_ = true;
}

void TimeStretcher::AppendCrossfade(std::vector<float>& out, int64_t candidate,
                                    int64_t frames, int64_t fade) const {
  const auto base = static_cast<size_t>(Samples(candidate - origin_));
  for (int64_t frame = 0; frame < frames; ++frame) {
    const auto incoming =
        static_cast<float>(frame + 1) / static_cast<float>(fade + 1);
    const float outgoing = 1.0F - incoming;
    for (size_t channel = 0; channel < channels_; ++channel) {
      const size_t offset = (static_cast<size_t>(frame) * channels_) + channel;
      out.push_back((tail_[offset] * outgoing) +
                    (input_[base + offset] * incoming));
    }
  }
}

void TimeStretcher::EmitStep(Cursor& cursor, int64_t frames) {
  const auto expected = static_cast<int64_t>(std::llround(ideal_));
  int64_t search = search_;
  if (rate_ < 1.0 &&
      HasQuietStart(tail_, static_cast<size_t>(overlap_ / 2) * channels_)) {
    search = std::max<int64_t>(
        1, std::llround(static_cast<double>(search_) * rate_));
  }
  const int64_t highest =
      std::min<int64_t>(expected + search, Total() - window_);
  const int64_t lowest =
      std::min<int64_t>(std::max<int64_t>(expected - search, origin_), highest);
  const int64_t candidate = BestCandidate(lowest, highest);
  if (!cursor.started) {
    Begin(cursor, label_position_);
  }
  AppendCrossfade(cursor.block->samples, candidate, frames, overlap_);
  const int64_t offset = candidate - origin_;
  tail_.assign(input_.begin() + Samples(offset + overlap_),
               input_.begin() + Samples(offset + window_));
  content_position_ += static_cast<double>(frames) * rate_;
  lead_ = LeadAfter(frames);
  label_position_ = content_position_ - lead_;
  cursor.last_position = label_position_;
  ideal_ += overlap_ * rate_;
}

double TimeStretcher::LeadAfter(int64_t frames) const {
  const double slew = kLeadSlewPerFrame * static_cast<double>(frames);
  return lead_ + std::clamp(((rate_ - 1.0) * overlap_) - lead_, -slew, slew);
}

int64_t TimeStretcher::FramesToReach(double end_position) const {
  for (int64_t frames = 1; frames < overlap_; ++frames) {
    const double content =
        content_position_ + (static_cast<double>(frames) * rate_);
    if (content >= end_position &&
        content - LeadAfter(frames) >= end_position) {
      return frames;
    }
  }
  return overlap_;
}

bool TimeStretcher::StepReady() const {
  const auto expected = static_cast<int64_t>(std::llround(ideal_));
  const double content_after =
      content_position_ + (static_cast<double>(overlap_) * rate_);
  const double label_after = content_after - LeadAfter(overlap_);
  return Total() >= expected + search_ + window_ &&
         static_cast<double>(Total()) >= std::max(content_after, label_after);
}

void TimeStretcher::Run(Cursor& cursor, double end_position) {
  const bool limited = end_position >= 0.0;
  if (!primed_) {
    const double lookahead =
        std::max<double>(window_, static_cast<double>(overlap_) * rate_);
    if (static_cast<double>(FrameCount()) < lookahead) {
      return;
    }
    int64_t frames = overlap_;
    if (limited) {
      frames = std::min<int64_t>(
          frames, static_cast<int64_t>(std::ceil(
                      (end_position - static_cast<double>(origin_)) / rate_)));
    }
    if (frames <= 0) {
      return;
    }
    EmitFirst(cursor, frames);
    if (frames < overlap_) {
      return;
    }
  }
  for (;;) {
    int64_t frames = overlap_;
    if (limited) {
      if (label_position_ >= end_position &&
          content_position_ >= end_position) {
        return;
      }
      frames = FramesToReach(end_position);
    }
    if (!StepReady()) {
      return;
    }
    EmitStep(cursor, frames);
    if (frames < overlap_) {
      return;
    }
  }
}

void TimeStretcher::Trim() {
  if (!primed_) {
    return;
  }
  const int64_t keep = std::max(
      origin_,
      std::min({static_cast<int64_t>(std::llround(ideal_)) - search_ - 1,
                Total() - overlap_,
                static_cast<int64_t>(std::floor(label_position_))}));
  const int64_t drop = std::min(keep - origin_, FrameCount());
  if (drop > 0) {
    input_.erase(input_.begin(), input_.begin() + Samples(drop));
    origin_ += drop;
  }
  const int64_t anchored = std::min(
      origin_, static_cast<int64_t>(
                   std::floor(std::min(content_position_, label_position_))));
  while (anchors_.size() > 1 && anchors_[1].frame <= anchored) {
    anchors_.pop_front();
  }
}

StretchedBlock TimeStretcher::Pull() {
  StretchedBlock block;
  Cursor cursor{.block = &block};
  Run(cursor, -1.0);
  End(cursor);
  Trim();
  return block;
}

StretchedBlock TimeStretcher::Finish(StretchFinish mode) {
  StretchedBlock block;
  if (!Active()) {
    return block;
  }
  Cursor cursor{.block = &block};
  if (mode == StretchFinish::kZeroPad) {
    const auto real_end = static_cast<double>(Total());
    const auto padding = static_cast<size_t>(
        window_ + search_ + 2 +
        static_cast<int64_t>(std::ceil(static_cast<double>(overlap_) * rate_)) +
        (kMaximumLeadSteps * overlap_));
    input_.resize(input_.size() + (padding * channels_), 0.0F);
    Run(cursor, real_end);
    if (!block.samples.empty()) {
      cursor.last_position = real_end;
    }
  } else if (!primed_) {
    Begin(cursor, static_cast<double>(origin_));
    block.samples = std::move(input_);
    cursor.last_position =
        static_cast<double>(origin_ + FrameCountOf(block.samples));
  } else {
    HandOver(cursor);
  }
  End(cursor);
  Clear();
  return block;
}

void TimeStretcher::HandOver(Cursor& cursor) const {
  const int64_t from = std::clamp(
      static_cast<int64_t>(std::llround(label_position_)), origin_, Total());
  const int64_t fresh = Total() - from;
  const int64_t fade = std::min<int64_t>(
      fresh, std::max<int64_t>(1, sample_rate_ / kHandOverRampDivisor));
  Begin(cursor, label_position_);
  AppendCrossfade(cursor.block->samples, from, fade, fade);
  cursor.block->samples.insert(cursor.block->samples.end(),
                               input_.begin() + Samples(from - origin_ + fade),
                               input_.end());
  cursor.last_position = static_cast<double>(Total());
}

void TimeStretcher::Clear() {
  input_.clear();
  origin_ = 0;
  anchors_.clear();
  tail_.clear();
  primed_ = false;
  ideal_ = 0.0;
  content_position_ = 0.0;
  lead_ = 0.0;
  label_position_ = 0.0;
}

void TimeStretcher::Reset() { Clear(); }

}
