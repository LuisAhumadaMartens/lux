#ifndef PENUMBRA_APPLE_SAMPLE_BUFFER_VIDEO_FEED_H_
#define PENUMBRA_APPLE_SAMPLE_BUFFER_VIDEO_FEED_H_

#include <CoreMedia/CoreMedia.h>

#include <cstddef>
#include <cstdint>
#include <vector>

#include "absl/status/status.h"
#include "penumbra/apple/core_media_convert.h"
#include "penumbra/interface/media_time.h"

namespace penumbra::apple {

class SampleBufferVideoRenderer {
 public:
  SampleBufferVideoRenderer() = default;
  SampleBufferVideoRenderer(const SampleBufferVideoRenderer&) = delete;
  SampleBufferVideoRenderer& operator=(const SampleBufferVideoRenderer&) =
      delete;
  virtual ~SampleBufferVideoRenderer() = default;

  virtual void Enqueue(CMSampleBufferRef buffer) = 0;
  [[nodiscard]] virtual bool ReadyForMoreMediaData() const = 0;
  [[nodiscard]] virtual absl::Status Status() const = 0;
  [[nodiscard]] virtual bool RequiresFlushToResumeDecoding() const = 0;
  [[nodiscard]] virtual bool CanResumeDecoding() const = 0;
  virtual void Flush() = 0;
};

[[nodiscard]] MediaTime PresentationEndOf(CMSampleBufferRef buffer);

struct SampleBufferVideoFeedConfig {
  size_t max_recovery_bytes = size_t{64} * 1024 * 1024;
};

struct SampleBufferVideoFeedStats {
  uint64_t enqueued = 0;
  uint64_t late = 0;
  uint64_t stale = 0;
  uint64_t recoveries = 0;
  uint64_t refed = 0;
  uint64_t unrecoverable = 0;
};

class SampleBufferVideoFeed {
 public:
  explicit SampleBufferVideoFeed(SampleBufferVideoRenderer& renderer,
                                 SampleBufferVideoFeedConfig config = {});
  SampleBufferVideoFeed(const SampleBufferVideoFeed&) = delete;
  SampleBufferVideoFeed& operator=(const SampleBufferVideoFeed&) = delete;
  ~SampleBufferVideoFeed() = default;

  uint64_t Flush();
  [[nodiscard]] uint64_t Ticket() const { return ticket_; }

  absl::Status Enqueue(uint64_t ticket, CMSampleBufferRef buffer,
                       MediaTime now);
  absl::Status Pump(MediaTime now);
  [[nodiscard]] absl::Status Status() const;

  [[nodiscard]] bool NeedsKeyFrame() const { return needs_key_frame_; }
  [[nodiscard]] bool Recovering() const { return cursor_ < journal_.size(); }
  [[nodiscard]] bool Suspended() const;
  [[nodiscard]] size_t JournalSize() const { return journal_.size(); }
  [[nodiscard]] size_t JournalBytes() const { return journal_bytes_; }
  [[nodiscard]] const SampleBufferVideoFeedStats& Stats() const {
    return stats_;
  }

 private:
  struct Entry {
    SampleBuffer buffer;
    size_t bytes = 0;
    bool key_frame = false;
    bool submitted = false;
  };

  absl::Status BeginRecovery();
  absl::Status Advance(MediaTime now);
  void Refeed(Entry& entry, MediaTime now);
  bool Record(CMSampleBufferRef buffer, bool key_frame);
  void DropBefore(size_t index);
  void DropPassed(MediaTime now);

  SampleBufferVideoRenderer& renderer_;
  SampleBufferVideoFeedConfig config_;
  uint64_t ticket_ = 0;
  bool needs_key_frame_ = true;
  bool journal_overflowed_ = false;
  size_t cursor_ = 0;
  size_t journal_bytes_ = 0;
  std::vector<Entry> journal_;
  SampleBufferVideoFeedStats stats_;
};

}

#endif
