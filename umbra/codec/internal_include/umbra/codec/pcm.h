#ifndef UMBRA_CODEC_PCM_H_
#define UMBRA_CODEC_PCM_H_

#include <cstddef>
#include <cstdint>
#include <vector>

#include "absl/status/status.h"
#include "penumbra/interface/stream_info.h"
#include "umbra/codec/codec_string.h"
#include "umbra/codec/reader_util.h"

namespace umbra::codec {

inline constexpr int kMaxPcmChannels = 8;

struct PcmLayout {
  std::uint8_t bits_per_sample = 16;
  bool big_endian = false;
  bool floating_point = false;
  bool is_signed = true;

  friend bool operator==(const PcmLayout&, const PcmLayout&) = default;
};

[[nodiscard]] absl::Status ValidatePcmLayout(const PcmLayout& layout);

[[nodiscard]] std::size_t PcmBytesPerSample(const PcmLayout& layout);

[[nodiscard]] penumbra::SampleFormat CanonicalPcmFormat(
    const PcmLayout& layout);

[[nodiscard]] bool IsCanonicalPcm(const PcmLayout& layout);

[[nodiscard]] std::vector<std::uint8_t> ToCanonicalPcm(const PcmLayout& layout,
                                                       Bytes data);

[[nodiscard]] PcmCodec ToCodec(const PcmLayout& layout);

[[nodiscard]] penumbra::AudioInfo ToAudioInfo(const PcmLayout& layout,
                                              std::int32_t sample_rate,
                                              std::int32_t channel_count);

}

#endif
