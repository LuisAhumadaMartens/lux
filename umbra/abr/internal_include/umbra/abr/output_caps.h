#ifndef UMBRA_ABR_OUTPUT_CAPS_H_
#define UMBRA_ABR_OUTPUT_CAPS_H_

#include <cstdint>
#include <span>

#include "penumbra/interface/port_types.h"
#include "umbra/abr/rendition_filter.h"

namespace umbra::abr {

struct RenditionShape {
  std::int32_t width = 0;
  std::int32_t height = 0;
};

[[nodiscard]] std::int32_t FittedHeight(
    const penumbra::OutputConditions& output, RenditionShape content);

[[nodiscard]] std::int32_t OverloadCap(
    std::int32_t overload_height, std::span<const RenditionShape> renditions);

void ApplyOutputCaps(const penumbra::OutputConditions& output,
                     bool cap_to_display,
                     std::span<const RenditionShape> renditions,
                     FilterPolicy& policy);

}

#endif
