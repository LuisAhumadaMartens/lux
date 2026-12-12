#ifndef UMBRA_PIPELINE_SAMPLE_RENDITION_H_
#define UMBRA_PIPELINE_SAMPLE_RENDITION_H_

#include <cstdint>
#include <memory>
#include <span>
#include <string>

#include "penumbra/interface/media_time.h"

namespace umbra::pipeline {

struct SampleRendition {
  std::string id;
  std::int64_t index = 0;
  std::int64_t bitrate = 0;

  bool operator==(const SampleRendition&) const = default;
};

using SampleRenditions =
    std::span<const std::shared_ptr<const SampleRendition>>;

struct SampleRenditionChange {
  penumbra::MediaTime time;
  std::int64_t index = 0;
  std::int64_t bitrate = 0;
};

}

#endif
