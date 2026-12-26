#ifndef PENUMBRA_DESKTOP_DECODER_CONFIG_H_
#define PENUMBRA_DESKTOP_DECODER_CONFIG_H_

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/interface/stream_info.h"

namespace penumbra::desktop {

struct FfmpegStreamConfig {
  std::vector<uint8_t> extradata;
  size_t nal_length_size = 0;
};

[[nodiscard]] bool CarriesNalUnits(CodecId codec);

[[nodiscard]] absl::StatusOr<FfmpegStreamConfig> FfmpegConfig(
    const StreamInfo& info, int64_t max_pixels);

[[nodiscard]] absl::StatusOr<std::vector<uint8_t>> GuardedAccessUnit(
    CodecId codec, std::span<const uint8_t> sample, size_t nal_length_size,
    int64_t max_pixels);

[[nodiscard]] absl::Status CheckAv1PixelLimit(std::span<const uint8_t> obus,
                                              int64_t max_pixels);

[[nodiscard]] absl::StatusOr<std::vector<uint8_t>> Av1ConfigObus(
    const StreamInfo& info);

[[nodiscard]] int64_t MaxVideoDimension(int64_t max_pixels);

[[nodiscard]] bool WithinVideoPictureLimit(int64_t width, int64_t height,
                                           int64_t max_pixels);

[[nodiscard]] absl::Status CheckVideoPixelLimit(const StreamInfo& info,
                                                int64_t max_pixels);

}

#endif
