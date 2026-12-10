#include "penumbra/reference_player/audio_ring.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <limits>
#include <span>
#include <utility>
#include <vector>

#include "penumbra/interface/evidence.h"
#include "penumbra/interface/evidence_records.h"
#include "penumbra/interface/media_time.h"

namespace penumbra {
namespace {

constexpr int64_t kUnknownSegmentTime = std::numeric_limits<int64_t>::min();
constexpr int32_t kFadeMilliseconds = 5;

static_assert(std::atomic<int64_t>::is_always_lock_free);
static_assert(std::atomic<uint64_t>::is_always_lock_free);
static_assert(std::atomic<double>::is_always_lock_free);
static_assert(std::atomic<bool>::is_always_lock_free);

}

AudioRing::AudioRing(size_t channels, size_t capacity_frames,
                     int32_t sample_rate, bool paused,
                     std::function<int64_t()> monotonic_micros,
                     AudioRecording recording)
    : channels_(std::max<size_t>(channels, 1)),
      sample_rate_(std::max(sample_rate, 0)),
      capacity_frames_(std::max<size_t>(capacity_frames, 1)),
      fade_frames_(std::max<size_t>(
          1, static_cast<size_t>(std::max(sample_rate, 0)) *
                 static_cast<size_t>(kFadeMilliseconds) / 1000)),
      monotonic_micros_(std::move(monotonic_micros)),
      samples_(channels_ * capacity_frames_),
      segments_(kSegmentSlots),
      recording_(std::move(recording)),
      paused_(paused),
      gain_(paused ? 0.0F : 1.0F) {}

size_t AudioRing::Push(std::span<const float> samples, MediaTime start,
                       double media_microseconds_per_frame, uint64_t ticket,
                       bool silence) noexcept {
  const size_t frames = samples.size() / channels_;
  const uint64_t head = head_.load(std::memory_order_relaxed);
  const uint64_t tail = tail_.load(std::memory_order_acquire);
  const size_t free_frames =
      capacity_frames_ - static_cast<size_t>(head - tail);
  const size_t accepted = std::min(frames, free_frames);
  if (accepted < frames) {
    dropped_frames_.fetch_add(frames - accepted, std::memory_order_relaxed);
  }
  if (accepted == 0) {
    return 0;
  }
  const uint64_t index = segment_head_.load(std::memory_order_relaxed);
  Segment& segment = segments_[index % kSegmentSlots];
  segment.start_frame.store(static_cast<int64_t>(head),
                            std::memory_order_relaxed);
  segment.media_us.store(
      start.is_finite() ? start.InMicroseconds() : kUnknownSegmentTime,
      std::memory_order_relaxed);
  segment.microseconds_per_frame.store(
      std::isfinite(media_microseconds_per_frame) ? media_microseconds_per_frame
                                                  : 0.0,
      std::memory_order_relaxed);
  segment.ticket.store(ticket, std::memory_order_relaxed);
  segment.silence.store(silence, std::memory_order_relaxed);
  segment_head_.store(index + 1, std::memory_order_release);
  for (size_t frame = 0; frame < accepted; ++frame) {
    const auto slot = static_cast<size_t>((head + frame) % capacity_frames_);
    std::memcpy(&samples_[slot * channels_], &samples[frame * channels_],
                channels_ * sizeof(float));
  }
  head_.store(head + accepted, std::memory_order_release);
  return accepted;
}

int64_t AudioRing::NowMicros() const noexcept {
  if (!monotonic_micros_) {
    return 0;
  }
  try {
    return monotonic_micros_();
  } catch (...) {
    return 0;
  }
}

AudioRing::Located AudioRing::Locate(int64_t frame) noexcept {
  Located located;
  const uint64_t segment_head = segment_head_.load(std::memory_order_acquire);
  if (segment_head == 0) {
    return located;
  }
  const uint64_t oldest =
      segment_head > kSegmentSlots ? segment_head - kSegmentSlots + 1 : 0;
  uint64_t index = std::max(segment_hint_, oldest);
  while (index + 1 < segment_head &&
         segments_[(index + 1) % kSegmentSlots].start_frame.load(
             std::memory_order_relaxed) <= frame) {
    ++index;
  }
  segment_hint_ = index;
  const Segment& segment = segments_[index % kSegmentSlots];
  located.index = index;
  located.start_frame = segment.start_frame.load(std::memory_order_relaxed);
  located.media_us = segment.media_us.load(std::memory_order_relaxed);
  located.microseconds_per_frame =
      segment.microseconds_per_frame.load(std::memory_order_relaxed);
  located.ticket = segment.ticket.load(std::memory_order_relaxed);
  located.silence = segment.silence.load(std::memory_order_relaxed);
  const uint64_t after = segment_head_.load(std::memory_order_acquire);
  located.valid = after - index < kSegmentSlots && located.start_frame <= frame;
  return located;
}

MediaTime AudioRing::TimeIn(const Located& located, int64_t frame) noexcept {
  if (!located.valid || located.media_us == kUnknownSegmentTime) {
    return MediaTime::Unknown();
  }
  const double offset =
      std::round(static_cast<double>(frame - located.start_frame) *
                 located.microseconds_per_frame);
  if (!std::isfinite(offset) || std::fabs(offset) > 1e15) {
    return MediaTime::Unknown();
  }
  return MediaTime::FromMicroseconds(located.media_us +
                                     static_cast<int64_t>(offset));
}

MediaTime AudioRing::MediaTimeAt(int64_t frame) noexcept {
  return TimeIn(Locate(frame), frame);
}

double AudioRing::MediaRateAt(int64_t frame) noexcept {
  const Located located = Locate(frame);
  if (!located.valid || sample_rate_ <= 0) {
    return 0.0;
  }
  const double rate = located.microseconds_per_frame *
                      static_cast<double>(sample_rate_) / 1'000'000.0;
  return std::isfinite(rate) && rate > 0.0 ? rate : 0.0;
}

void AudioRing::RecordRead(int64_t first_frame, size_t count, size_t wanted,
                           bool paused) noexcept {
  if (segment_head_.load(std::memory_order_acquire) == 0) {
    return;
  }
  const int64_t end = first_frame + static_cast<int64_t>(count);
  int64_t frame = first_frame;
  while (frame < end) {
    const Located located = Locate(frame);
    int64_t part_end = end;
    if (located.index + 1 < segment_head_.load(std::memory_order_acquire)) {
      const int64_t next =
          segments_[(located.index + 1) % kSegmentSlots].start_frame.load(
              std::memory_order_relaxed);
      if (next > frame && next < end) {
        part_end = next;
      }
    }
    const int64_t frames = part_end - frame;
    const MediaTime start = TimeIn(located, frame);
    if (located.silence) {
      recording_.recorder->Record(AudioSilenceEvidence(
          located.ticket, recording_.track_id, AudioSilenceReason::kGap, start,
          frames, sample_rate_));
    } else {
      const double span = std::round(static_cast<double>(frames) *
                                     located.microseconds_per_frame);
      const TimeDelta duration =
          std::isfinite(span) && span > 0.0 && span < 1e15
              ? TimeDelta::FromMicroseconds(static_cast<int64_t>(span))
              : TimeDelta::Unknown();
      recording_.recorder->Record(
          AudioRenderedEvidence(located.ticket, recording_.track_id, start,
                                duration, frames, sample_rate_));
    }
    frame = part_end;
  }
  if (paused || count >= wanted ||
      !records_underruns_.load(std::memory_order_acquire)) {
    return;
  }
  const Located due = Locate(end);
  recording_.recorder->Record(AudioSilenceEvidence(
      due.ticket, recording_.track_id, AudioSilenceReason::kUnderrun,
      TimeIn(due, end), static_cast<int64_t>(wanted - count), sample_rate_));
}

void AudioRing::Publish(MediaTime media_time, int64_t frames,
                        int64_t observed_at_us, double media_rate) noexcept {
  const uint64_t sequence = record_sequence_.load(std::memory_order_relaxed);
  record_sequence_.store(sequence + 1, std::memory_order_release);
  record_media_us_.store(media_time.is_finite() ? media_time.InMicroseconds()
                                                : kUnknownSegmentTime,
                         std::memory_order_release);
  record_frames_.store(frames, std::memory_order_release);
  record_observed_us_.store(observed_at_us, std::memory_order_release);
  record_media_rate_.store(media_rate, std::memory_order_release);
  record_sequence_.store(sequence + 2, std::memory_order_release);
}

size_t AudioRing::Read(std::span<uint8_t> destination) noexcept {
  read_calls_.fetch_add(1, std::memory_order_relaxed);
  const size_t frame_bytes = channels_ * sizeof(float);
  const size_t wanted = destination.size() / frame_bytes;
  const bool paused = paused_.load(std::memory_order_acquire);
  const float target = paused ? 0.0F : 1.0F;
  if (wanted == 0 || (paused && gain_ == 0.0F)) {
    return 0;
  }
  const int64_t observed_at_us = NowMicros();
  const uint64_t tail = tail_.load(std::memory_order_relaxed);
  const uint64_t head = head_.load(std::memory_order_acquire);
  const auto available = static_cast<size_t>(head - tail);
  size_t count = std::min(wanted, available);
  const float step = 1.0F / static_cast<float>(fade_frames_);
  float gain = gain_;
  for (size_t frame = 0; frame < count; ++frame) {
    if (gain < target) {
      gain = std::min(gain + step, target);
    } else if (gain > target) {
      gain = std::max(gain - step, target);
    }
    const auto slot = static_cast<size_t>((tail + frame) % capacity_frames_);
    for (size_t channel = 0; channel < channels_; ++channel) {
      const float sample = samples_[(slot * channels_) + channel] * gain;
      std::memcpy(
          destination
              .subspan((frame * frame_bytes) + (channel * sizeof(float)),
                       sizeof(float))
              .data(),
          &sample, sizeof(float));
    }
    if (paused && gain == 0.0F) {
      count = frame + 1;
      break;
    }
  }
  const MediaTime media_time = count > 0
                                   ? MediaTimeAt(static_cast<int64_t>(tail))
                                   : MediaTime::Unknown();
  const double media_rate =
      count > 0 ? MediaRateAt(static_cast<int64_t>(tail)) : 0.0;
  uint64_t expected = tail;
  if (!tail_.compare_exchange_strong(expected, tail + count,
                                     std::memory_order_acq_rel,
                                     std::memory_order_relaxed)) {
    return 0;
  }
  gain_ = gain;
  if (count > 0) {
    Publish(media_time, static_cast<int64_t>(count), observed_at_us,
            media_rate);
  }
  if (recording_.recorder != nullptr) {
    RecordRead(static_cast<int64_t>(tail), count, wanted, paused);
  }
  starved_.store(!paused && count < wanted, std::memory_order_release);
  return count * frame_bytes;
}

void AudioRing::Clear() noexcept {
  tail_.store(head_.load(std::memory_order_acquire), std::memory_order_release);
}

void AudioRing::SetPaused(bool paused) noexcept {
  paused_.store(paused, std::memory_order_release);
  if (paused) {
    starved_.store(false, std::memory_order_release);
  }
}

void AudioRing::SetRecordsUnderruns(bool records) noexcept {
  records_underruns_.store(records, std::memory_order_release);
}

AudioReadRecord AudioRing::LatestRead() const noexcept {
  for (;;) {
    const uint64_t before = record_sequence_.load(std::memory_order_acquire);
    if ((before & 1U) != 0U) {
      continue;
    }
    AudioReadRecord record;
    record.sequence = before / 2;
    const int64_t media_us = record_media_us_.load(std::memory_order_acquire);
    record.media_time = media_us == kUnknownSegmentTime
                            ? MediaTime::Unknown()
                            : MediaTime::FromMicroseconds(media_us);
    record.frames = record_frames_.load(std::memory_order_acquire);
    record.observed_at_us = record_observed_us_.load(std::memory_order_acquire);
    record.media_rate = record_media_rate_.load(std::memory_order_acquire);
    if (before == record_sequence_.load(std::memory_order_acquire)) {
      return record;
    }
  }
}

size_t AudioRing::BufferedFrames() const noexcept {
  const uint64_t tail = tail_.load(std::memory_order_acquire);
  const uint64_t head = head_.load(std::memory_order_acquire);
  return head > tail ? static_cast<size_t>(head - tail) : 0;
}

bool AudioRing::Starved() const noexcept {
  return starved_.load(std::memory_order_acquire);
}

bool AudioRing::Paused() const noexcept {
  return paused_.load(std::memory_order_acquire);
}

uint64_t AudioRing::ReadCalls() const noexcept {
  return read_calls_.load(std::memory_order_relaxed);
}

uint64_t AudioRing::DroppedFrames() const noexcept {
  return dropped_frames_.load(std::memory_order_relaxed);
}

}
