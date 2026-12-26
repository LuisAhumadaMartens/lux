#ifndef UMBRA_CODEC_PICTURE_GUARD_H_
#define UMBRA_CODEC_PICTURE_GUARD_H_

#include <cstddef>
#include <cstdint>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/interface/stream_info.h"
#include "umbra/codec/reader_util.h"
#include "umbra/codec/video_geometry.h"

namespace umbra::codec {

struct PictureLimit {
  std::int64_t max_pixels = 0;
  std::int64_t max_dimension = 0;
};

struct GuardedParameterSets {
  std::vector<std::uint8_t> annex_b;
  std::size_t nal_length_size = 0;
};

[[nodiscard]] bool WithinPictureLimit(const CodedPictureSize& size,
                                      const PictureLimit& limit);

[[nodiscard]] absl::StatusOr<std::vector<std::uint8_t>> GuardNalUnits(
    penumbra::CodecId codec, Bytes data, std::size_t nal_length_size,
    const PictureLimit& limit);

[[nodiscard]] absl::StatusOr<GuardedParameterSets> GuardParameterSets(
    penumbra::CodecId codec, Bytes codec_config, const PictureLimit& limit);

[[nodiscard]] absl::Status CheckAv1PictureLimit(Bytes obus,
                                                const PictureLimit& limit);

}

#endif
