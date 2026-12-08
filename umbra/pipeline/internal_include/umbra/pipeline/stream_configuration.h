#ifndef UMBRA_PIPELINE_STREAM_CONFIGURATION_H_
#define UMBRA_PIPELINE_STREAM_CONFIGURATION_H_

#include "penumbra/interface/stream_info.h"

namespace umbra::pipeline {

[[nodiscard]] bool SameStreamConfiguration(const penumbra::StreamInfo& a,
                                           const penumbra::StreamInfo& b);
[[nodiscard]] bool ContinuousStreamConfiguration(const penumbra::StreamInfo& a,
                                                 const penumbra::StreamInfo& b);

}

#endif
