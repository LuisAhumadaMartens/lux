#include "umbra/demux/mkv_seek_map.h"

#include <algorithm>
#include <functional>
#include <optional>

#include "penumbra/interface/media_time.h"
#include "umbra/demux/demuxer.h"

namespace umbra::demux {

std::optional<SeekPoint> MatroskaSeekMap::SeekPointFor(
    penumbra::MediaTime target) const {
  if (points_.empty() || !target.is_finite()) {
    return std::nullopt;
  }
  const penumbra::MediaTime adjusted =
      pre_roll_.is_finite() ? target - pre_roll_ : target;
  const auto found = std::ranges::upper_bound(points_, adjusted, std::less<>(),
                                              &SeekPoint::time);
  if (found == points_.begin()) {
    return points_.front();
  }
  return *(found - 1);
}

std::optional<penumbra::MediaTime> MatroskaSeekMap::VerifiedAccessPointFor(
    penumbra::MediaTime target, bool nearest) const {
  if (!verified_ || points_.empty() || !target.is_finite()) {
    return std::nullopt;
  }
  const auto after = std::ranges::lower_bound(points_, target, std::less<>(),
                                              &SeekPoint::time);
  const auto upper = std::ranges::upper_bound(points_, target, std::less<>(),
                                              &SeekPoint::time);
  std::optional<penumbra::MediaTime> earlier;
  if (upper != points_.begin()) {
    earlier = (upper - 1)->time;
  }
  std::optional<penumbra::MediaTime> later;
  if (after != points_.end()) {
    later = after->time;
  }
  return ChooseAccessPoint(target, earlier, later, nearest, duration_);
}

}
