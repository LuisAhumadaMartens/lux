#include "umbra/codec/pcm.h"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "absl/status/status.h"
#include "penumbra/interface/stream_info.h"
#include "umbra/codec/codec_string.h"
#include "umbra/codec/reader_util.h"

namespace umbra::codec {
namespace {

constexpr std::array<std::uint64_t, 9> kChannelMasks{
    0, 0x4, 0x3, 0x7, 0x33, 0x37, 0x3f, 0x70f, 0x63f,
};

std::uint64_t ReadSample(Bytes sample, bool big_endian) {
  std::uint64_t value = 0;
  for (std::size_t index = 0; index < sample.size(); ++index) {
    const std::size_t position = big_endian ? index : sample.size() - 1 - index;
    value = (value << 8U) | sample[position];
  }
  return value;
}

void AppendLittleEndian(std::vector<std::uint8_t>& out, std::uint32_t value,
                        std::size_t bytes) {
  for (std::size_t index = 0; index < bytes; ++index) {
    out.push_back(static_cast<std::uint8_t>(value >> (8 * index)));
  }
}

std::uint32_t CanonicalValue(const PcmLayout& layout, std::uint64_t value) {
  if (layout.bits_per_sample == 8) {
    return static_cast<std::uint32_t>(layout.is_signed ? value ^ 0x80U : value);
  }
  if (layout.bits_per_sample == 24) {
    return static_cast<std::uint32_t>(value << 8U);
  }
  if (layout.bits_per_sample == 64) {
    return std::bit_cast<std::uint32_t>(
        static_cast<float>(std::bit_cast<double>(value)));
  }
  return static_cast<std::uint32_t>(value);
}

std::size_t CanonicalBytes(const PcmLayout& layout) {
  if (layout.bits_per_sample == 8) {
    return 1;
  }
  return layout.bits_per_sample == 16 ? 2 : 4;
}

}

absl::Status ValidatePcmLayout(const PcmLayout& layout) {
  const std::uint8_t bits = layout.bits_per_sample;
  if (layout.floating_point) {
    if (bits != 32 && bits != 64) {
      return Unsupported("floating-point PCM sample size");
    }
    return absl::OkStatus();
  }
  if (bits != 8 && bits != 16 && bits != 24 && bits != 32) {
    return Unsupported("integer PCM sample size");
  }
  if (!layout.is_signed && bits != 8) {
    return Unsupported("unsigned PCM wider than 8 bits");
  }
  return absl::OkStatus();
}

std::size_t PcmBytesPerSample(const PcmLayout& layout) {
  return layout.bits_per_sample / 8U;
}

penumbra::SampleFormat CanonicalPcmFormat(const PcmLayout& layout) {
  if (layout.floating_point) {
    return penumbra::SampleFormat::kF32;
  }
  if (layout.bits_per_sample == 8) {
    return penumbra::SampleFormat::kU8;
  }
  return layout.bits_per_sample == 16 ? penumbra::SampleFormat::kS16
                                      : penumbra::SampleFormat::kS32;
}

bool IsCanonicalPcm(const PcmLayout& layout) {
  if (layout.bits_per_sample == 8) {
    return !layout.is_signed && !layout.floating_point;
  }
  return !layout.big_endian &&
         (layout.bits_per_sample == 16 || layout.bits_per_sample == 32);
}

std::vector<std::uint8_t> ToCanonicalPcm(const PcmLayout& layout, Bytes data) {
  std::vector<std::uint8_t> out;
  const std::size_t width = PcmBytesPerSample(layout);
  if (width == 0 || !ValidatePcmLayout(layout).ok()) {
    return out;
  }
  const std::size_t count = data.size() / width;
  const std::size_t canonical = CanonicalBytes(layout);
  out.reserve(count * canonical);
  for (std::size_t index = 0; index < count; ++index) {
    const std::uint64_t value =
        ReadSample(data.subspan(index * width, width), layout.big_endian);
    AppendLittleEndian(out, CanonicalValue(layout, value), canonical);
  }
  return out;
}

PcmCodec ToCodec(const PcmLayout& layout) {
  return PcmCodec{.format = CanonicalPcmFormat(layout)};
}

penumbra::AudioInfo ToAudioInfo(const PcmLayout& layout,
                                std::int32_t sample_rate,
                                std::int32_t channel_count) {
  penumbra::AudioInfo audio;
  audio.sample_rate = sample_rate;
  audio.channel_count = channel_count;
  if (channel_count > 0 &&
      static_cast<std::size_t>(channel_count) < kChannelMasks.size()) {
    audio.channel_mask =
        kChannelMasks.at(static_cast<std::size_t>(channel_count));
  }
  audio.sample_format = CanonicalPcmFormat(layout);
  return audio;
}

}
