#include "umbra/abr/output_caps.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <optional>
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

std::int32_t TallestHeight(std::span<const RenditionShape> renditions) {
  std::int32_t tallest = 0;
  for (const RenditionShape& rendition : renditions) {
    tallest = std::max(tallest, rendition.height);
  }
  return tallest;
}

std::int32_t LowestHeight(std::span<const RenditionShape> renditions) {
  std::int32_t lowest = 0;
  for (const RenditionShape& rendition : renditions) {
    if (rendition.height > 0 && (lowest == 0 || rendition.height < lowest)) {
      lowest = rendition.height;
    }
  }
  return lowest;
}

std::int32_t DisplayCapHeight(std::int32_t viewport_height,
                              std::span<const RenditionShape> renditions) {
  std::int32_t smallest_sufficient = 0;
  for (const RenditionShape& rendition : renditions) {
    if (rendition.height >= viewport_height && rendition.height > 0 &&
        (smallest_sufficient == 0 || rendition.height < smallest_sufficient)) {
      smallest_sufficient = rendition.height;
    }
  }
  return smallest_sufficient;
}

std::int32_t SettingCapHeight(std::int32_t max_height,
                              std::span<const RenditionShape> renditions) {
  std::int32_t below = 0;
  for (const RenditionShape& rendition : renditions) {
    if (rendition.height <= max_height) {
      below = std::max(below, rendition.height);
    }
  }
  return below > 0 ? below : LowestHeight(renditions);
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

std::optional<HeightCap> LowestHeightCap(
    const FilterPolicy& policy, std::span<const RenditionShape> renditions) {
  const std::int32_t tallest = TallestHeight(renditions);
  std::optional<HeightCap> lowest;
  const auto consider = [&](std::int32_t height, FilterReason reason) {
    if (height > 0 && height < tallest &&
        (!lowest.has_value() || height < lowest->height)) {
      lowest = HeightCap{.height = height, .reason = reason};
    }
  };
  if (policy.cap_to_viewport && policy.viewport_height_pixels > 0) {
    consider(DisplayCapHeight(policy.viewport_height_pixels, renditions),
             FilterReason::kViewport);
  }
  if (policy.decode_drop_max_height > 0) {
    consider(policy.decode_drop_max_height, FilterReason::kDecodeDropCap);
  }
  if (policy.max_height > 0) {
    consider(SettingCapHeight(policy.max_height, renditions),
             FilterReason::kMaximumHeight);
  }
  return lowest;
}

void ApplyOutputCaps(const penumbra::OutputConditions& output,
                     bool cap_to_display,
                     std::span<const RenditionShape> renditions,
                     FilterPolicy& policy) {
  policy.cap_to_viewport = cap_to_display;
  policy.viewport_height_pixels =
      cap_to_display ? FittedHeight(output, TallestShape(renditions)) : 0;
  policy.decode_drop_max_height =
      OverloadCap(output.overload_height, renditions);
}

}
