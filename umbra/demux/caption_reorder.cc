#include "umbra/demux/caption_reorder.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <iterator>
#include <utility>
#include <vector>

#include "penumbra/interface/media_time.h"
#include "umbra/demux/demuxer.h"

namespace umbra::demux {
namespace {

int64_t PresentationTicks(const TimedMetadataItem& item) {
  return item.time.value;
}

}

std::vector<TimedMetadataItem> CaptionReorderQueue::Drain() {
  std::vector<TimedMetadataItem> released(
      std::make_move_iterator(pending_.begin()),
      std::make_move_iterator(pending_.end()));
  pending_.clear();
  return released;
}

void CaptionReorderQueue::Clear() { pending_.clear(); }

std::vector<TimedMetadataItem> CaptionReorderQueue::Push(
    std::vector<TimedMetadataItem> items,
    const penumbra::Timestamp& decode_time, bool discontinuity) {
  std::vector<TimedMetadataItem> released;
  if (discontinuity) {
    released = Drain();
  }
  for (TimedMetadataItem& item : items) {
    if (!item.time.is_known()) {
      item.time = decode_time;
    }
    const auto position =
        std::ranges::upper_bound(pending_, PresentationTicks(item),
                                 std::ranges::less{}, PresentationTicks);
    pending_.insert(position, std::move(item));
  }
  while (!pending_.empty() &&
         (!decode_time.is_known() ||
          PresentationTicks(pending_.front()) <= decode_time.value ||
          pending_.size() > kMaxPendingCaptionItems)) {
    released.push_back(std::move(pending_.front()));
    pending_.pop_front();
  }
  return released;
}

}
