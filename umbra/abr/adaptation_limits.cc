#include "umbra/abr/adaptation_limits.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <span>

#include "penumbra/interface/port_types.h"
#include "umbra/abr/rendition_filter.h"

namespace umbra::abr {
namespace {

RenditionShape TallestShape(std::span<const RenditionShape> renditions) {
  RenditionShape tallest;
  for (const RenditionShape& rendition : renditions) {
    if (rendition.width > 0 && rendition.height > tallest.height) {
      tallest = rendition;
    }
  }
  return tallest;
}

}

std::int32_t FittedHeight(const penumbra::OutputConditions& output,
                          RenditionShape content) {
  if (output.display_width <= 0 || output.display_height <= 0) {
    return 0;
  }
  if (content.width <= 0 || content.height <= 0) {
    return output.display_height;
  }
  const std::int64_t scaled =
      static_cast<std::int64_t>(output.display_width) * content.height;
  const std::int64_t by_width = (scaled + content.width - 1) / content.width;
  return static_cast<std::int32_t>(std::min<std::int64_t>(
      output.display_height, std::max<std::int64_t>(by_width, 1)));
}

std::int32_t OverloadCap(std::int32_t overload_height,
                         std::span<const RenditionShape> renditions) {
  if (overload_height <= 0) {
    return 0;
  }
  std::int32_t below = 0;
  std::int32_t lowest = std::numeric_limits<std::int32_t>::max();
  for (const RenditionShape& rendition : renditions) {
    if (rendition.height <= 0) {
      continue;
    }
    lowest = std::min(lowest, rendition.height);
    if (rendition.height < overload_height) {
      below = std::max(below, rendition.height);
    }
  }
  if (below > 0) {
    return below;
  }
  return lowest == std::numeric_limits<std::int32_t>::max() ? 0 : lowest;
}

void ApplyAdaptationLimits(const AdaptationLimits& limits,
                           std::span<const RenditionShape> renditions,
                           FilterPolicy& policy) {
  policy.cap_to_viewport = limits.cap_to_display;
  policy.viewport_height_pixels =
      limits.cap_to_display
          ? FittedHeight(limits.output, TallestShape(renditions))
          : 0;
  policy.decode_drop_max_height =
      OverloadCap(limits.output.overload_height, renditions);
}

}
