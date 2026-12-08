#ifndef UMBRA_ABR_ADAPTATION_LIMITS_H_
#define UMBRA_ABR_ADAPTATION_LIMITS_H_

#include <cstdint>
#include <span>

#include "penumbra/interface/port_types.h"
#include "umbra/abr/rendition_filter.h"

namespace umbra::abr {

struct AdaptationLimits {
  bool automatic = true;
  bool cap_to_display = true;
  penumbra::OutputConditions output;

  friend constexpr bool operator==(const AdaptationLimits&,
                                   const AdaptationLimits&) = default;
};

struct RenditionShape {
  std::int32_t width = 0;
  std::int32_t height = 0;
};

[[nodiscard]] std::int32_t FittedHeight(
    const penumbra::OutputConditions& output, RenditionShape content);

[[nodiscard]] std::int32_t OverloadCap(
    std::int32_t overload_height, std::span<const RenditionShape> renditions);

void ApplyAdaptationLimits(const AdaptationLimits& limits,
                           std::span<const RenditionShape> renditions,
                           FilterPolicy& policy);

}

#endif
