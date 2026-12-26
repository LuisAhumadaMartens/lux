#ifndef UMBRA_CODEC_ALAC_H_
#define UMBRA_CODEC_ALAC_H_

#include <cstddef>
#include <cstdint>

#include "absl/status/statusor.h"
#include "penumbra/interface/stream_info.h"
#include "umbra/codec/codec_string.h"
#include "umbra/codec/reader_util.h"

namespace umbra::codec {

inline constexpr std::size_t kAlacSpecificConfigSize = 24;

struct AlacConfig {
  std::uint32_t frame_length = 0;
  std::uint8_t bit_depth = 0;
  std::uint8_t channel_count = 0;
  std::uint32_t max_frame_bytes = 0;
  std::uint32_t average_bitrate = 0;
  std::uint32_t sample_rate = 0;

  friend bool operator==(const AlacConfig&, const AlacConfig&) = default;
};

[[nodiscard]] absl::StatusOr<AlacConfig> ParseAlacSpecificConfig(Bytes data);

[[nodiscard]] absl::StatusOr<AlacConfig> ParseAlacBox(Bytes full_box_payload);

[[nodiscard]] absl::StatusOr<Bytes> FindAlacSpecificConfig(Bytes config);

[[nodiscard]] AlacCodec ToCodec(const AlacConfig& config);

[[nodiscard]] penumbra::AudioInfo ToAudioInfo(const AlacConfig& config);

}

#endif
