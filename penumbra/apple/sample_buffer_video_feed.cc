#include "penumbra/apple/sample_buffer_video_feed.h"

#include <CoreFoundation/CFArray.h>
#include <CoreFoundation/CFBase.h>
#include <CoreFoundation/CFDictionary.h>
#include <CoreFoundation/CFNumber.h>
#include <CoreMedia/CMSampleBuffer.h>
#include <CoreMedia/CMTime.h>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>

#include "absl/status/status.h"
#include "penumbra/apple/core_media_convert.h"
#include "penumbra/interface/media_time.h"

namespace penumbra::apple {
namespace {

CFMutableDictionaryRef AttachmentsOf(CMSampleBufferRef buffer, bool create) {
  CFArrayRef array =
      CMSampleBufferGetSampleAttachmentsArray(buffer, create ? 1 : 0);
  if (array == nullptr || CFArrayGetCount(array) == 0) {
    return nullptr;
  }
  return std::bit_cast<CFMutableDictionaryRef>(
      std::bit_cast<uintptr_t>(CFArrayGetValueAtIndex(array, 0)));
}

bool HasFlag(CMSampleBufferRef buffer, CFStringRef key) {
  CFMutableDictionaryRef attachments = AttachmentsOf(buffer, false);
  return attachments != nullptr &&
         CFDictionaryGetValue(attachments, key) == kCFBooleanTrue;
}

bool IsKeyFrame(CMSampleBufferRef buffer) {
  return !HasFlag(buffer, kCMSampleAttachmentKey_NotSync);
}

CMTime PresentationEnd(CMSampleBufferRef buffer) {
  const CMTime start = CMSampleBufferGetOutputPresentationTimeStamp(buffer);
  const CMTime duration = CMSampleBufferGetOutputDuration(buffer);
  if (!CMTIME_IS_NUMERIC(start)) {
    return kCMTimeInvalid;
  }
  if (!CMTIME_IS_NUMERIC(duration)) {
    return start;
  }
  return CMTimeAdd(start, duration);
}

bool MarkIfLate(CMSampleBufferRef buffer, MediaTime now) {
  if (!now.is_finite()) {
    return false;
  }
  const MediaTime end = PresentationEndOf(buffer);
  if (!end.is_finite() || end > now) {
    return false;
  }
  if (HasFlag(buffer, kCMSampleAttachmentKey_DoNotDisplay)) {
    return false;
  }
  CFMutableDictionaryRef attachments = AttachmentsOf(buffer, true);
  if (attachments == nullptr) {
    return false;
  }
  CFDictionarySetValue(attachments, kCMSampleAttachmentKey_DoNotDisplay,
                       kCFBooleanTrue);
  return true;
}

}

MediaTime PresentationEndOf(CMSampleBufferRef buffer) {
  return FromCoreMediaTime(PresentationEnd(buffer));
}

SampleBufferVideoFeed::SampleBufferVideoFeed(
    SampleBufferVideoRenderer& renderer, SampleBufferVideoFeedConfig config)
    : renderer_(renderer), config_(config) {}

uint64_t SampleBufferVideoFeed::Flush() {
  renderer_.Flush();
  journal_.clear();
  journal_bytes_ = 0;
  journal_overflowed_ = false;
  needs_key_frame_ = true;
  cursor_ = 0;
  return ++ticket_;
}

absl::Status SampleBufferVideoFeed::Status() const {
  absl::Status status = renderer_.Status();
  if (renderer_.RequiresFlushToResumeDecoding()) {
    return absl::OkStatus();
  }
  return status;
}

bool SampleBufferVideoFeed::Suspended() const {
  return renderer_.RequiresFlushToResumeDecoding() &&
         !renderer_.CanResumeDecoding();
}

absl::Status SampleBufferVideoFeed::BeginRecovery() {
  ++stats_.recoveries;
  renderer_.Flush();
  cursor_ = 0;
  if (journal_overflowed_) {
    ++stats_.unrecoverable;
    journal_.clear();
    journal_bytes_ = 0;
    journal_overflowed_ = false;
    needs_key_frame_ = true;
    ++ticket_;
    return absl::DataLossError(
        "The decoder session was lost and the frames since the last key frame "
        "are gone; restart "
        "from a key frame");
  }
  return absl::OkStatus();
}

void SampleBufferVideoFeed::Refeed(Entry& entry, MediaTime now) {
  CMSampleBufferRef buffer = entry.buffer.get();
  MarkIfLate(buffer, now);
  renderer_.Enqueue(buffer);
  if (entry.submitted) {
    ++stats_.refed;
  } else {
    ++stats_.enqueued;
    entry.submitted = true;
  }
}

absl::Status SampleBufferVideoFeed::Advance(MediaTime now) {
  DropPassed(now);
  if (renderer_.RequiresFlushToResumeDecoding()) {
    if (!renderer_.CanResumeDecoding()) {
      return absl::OkStatus();
    }
    if (absl::Status lost = BeginRecovery(); !lost.ok()) {
      return lost;
    }
  }
  while (cursor_ < journal_.size() && renderer_.ReadyForMoreMediaData()) {
    Refeed(journal_[cursor_], now);
    ++cursor_;
  }
  if (cursor_ < journal_.size()) {
    return absl::ResourceExhaustedError(
        "The renderer is not ready for the frames being re-fed");
  }
  return absl::OkStatus();
}

void SampleBufferVideoFeed::DropBefore(size_t index) {
  const auto end = journal_.begin() + static_cast<std::ptrdiff_t>(index);
  for (auto entry = journal_.begin(); entry != end; ++entry) {
    journal_bytes_ -= entry->bytes;
  }
  journal_.erase(journal_.begin(), end);
  cursor_ -= std::min(cursor_, index);
}

void SampleBufferVideoFeed::DropPassed(MediaTime now) {
  if (!now.is_finite()) {
    return;
  }
  const CMTime playhead = ToCoreMediaTime(now);
  size_t first_needed = 0;
  for (size_t index = 1; index < journal_.size(); ++index) {
    const CMTime start = CMSampleBufferGetOutputPresentationTimeStamp(
        journal_[index].buffer.get());
    if (journal_[index].key_frame && CMTIME_IS_NUMERIC(start) &&
        CMTimeCompare(start, playhead) <= 0) {
      first_needed = index;
    }
  }
  DropBefore(first_needed);
}

bool SampleBufferVideoFeed::Record(CMSampleBufferRef buffer, bool key_frame) {
  if (key_frame) {
    journal_overflowed_ = false;
    needs_key_frame_ = false;
  }
  if (journal_overflowed_) {
    return false;
  }
  const size_t bytes = CMSampleBufferGetTotalSampleSize(buffer);
  while (journal_bytes_ + bytes > config_.max_recovery_bytes &&
         !journal_.empty()) {
    size_t next_group = key_frame ? journal_.size() : 1;
    while (next_group < journal_.size() && !journal_[next_group].key_frame) {
      ++next_group;
    }
    if (!key_frame && next_group == journal_.size()) {
      break;
    }
    DropBefore(next_group);
  }
  if (journal_bytes_ + bytes > config_.max_recovery_bytes) {
    journal_overflowed_ = true;
    journal_.clear();
    journal_bytes_ = 0;
    cursor_ = 0;
    return false;
  }
  CFRetain(buffer);
  journal_.push_back(Entry{.buffer = SampleBuffer(buffer),
                           .bytes = bytes,
                           .key_frame = key_frame,
                           .submitted = false});
  journal_bytes_ += bytes;
  return true;
}

absl::Status SampleBufferVideoFeed::Pump(MediaTime now) {
  if (absl::Status failure = Status(); !failure.ok()) {
    return failure;
  }
  return Advance(now);
}

absl::Status SampleBufferVideoFeed::Enqueue(uint64_t ticket,
                                            CMSampleBufferRef buffer,
                                            MediaTime now) {
  if (ticket != ticket_) {
    ++stats_.stale;
    return absl::AbortedError("The sample belongs to a flushed ticket");
  }
  if (buffer == nullptr) {
    return absl::InvalidArgumentError("A sample buffer is required");
  }
  if (absl::Status failure = Status(); !failure.ok()) {
    return failure;
  }
  const bool key_frame = IsKeyFrame(buffer);
  if (needs_key_frame_ && !key_frame) {
    return absl::FailedPreconditionError(
        "The first sample after a flush must be a key frame");
  }
  if (absl::Status pending = Advance(now); !pending.ok()) {
    return pending;
  }
  const bool suspended = Suspended();
  if (!suspended && !renderer_.ReadyForMoreMediaData()) {
    return absl::ResourceExhaustedError(
        "The renderer is not ready for more media data");
  }
  const bool recorded = Record(buffer, key_frame);
  if (!suspended) {
    if (MarkIfLate(buffer, now)) {
      ++stats_.late;
    }
    renderer_.Enqueue(buffer);
    ++stats_.enqueued;
    if (recorded) {
      journal_.back().submitted = true;
      cursor_ = journal_.size();
    }
  }
  DropPassed(now);
  return absl::OkStatus();
}

}
