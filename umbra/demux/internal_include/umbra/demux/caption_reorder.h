#ifndef UMBRA_DEMUX_CAPTION_REORDER_H_
#define UMBRA_DEMUX_CAPTION_REORDER_H_

#include <cstddef>
#include <deque>
#include <vector>

#include "penumbra/interface/media_time.h"
#include "umbra/demux/demuxer.h"

namespace umbra::demux {

inline constexpr size_t kMaxPendingCaptionItems = 64;

class CaptionReorderQueue {
 public:
  [[nodiscard]] std::vector<TimedMetadataItem> Push(
      std::vector<TimedMetadataItem> items,
      const penumbra::Timestamp& decode_time, bool discontinuity);
  [[nodiscard]] std::vector<TimedMetadataItem> Drain();
  void Clear();
  [[nodiscard]] size_t size() const { return pending_.size(); }

 private:
  std::deque<TimedMetadataItem> pending_;
};

}

#endif
