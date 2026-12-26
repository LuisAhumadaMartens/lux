#include "umbra/codec/alac.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/interface/stream_info.h"
#include "umbra/base/status.h"
#include "umbra/codec/codec_string.h"
#include "umbra/codec/reader_util.h"

namespace umbra::codec {
namespace {

constexpr std::uint32_t kMaxFrameLength = 1U << 16U;
constexpr std::uint32_t kMaxSampleRate = 768000;
constexpr std::uint8_t kMaxChannels = 8;
constexpr std::size_t kAtomHeaderSize = 8;
constexpr std::size_t kAtomSize = kAtomHeaderSize + 4 + kAlacSpecificConfigSize;
constexpr std::array<std::uint8_t, 4> kAtomName{'a', 'l', 'a', 'c'};

constexpr std::array<std::uint64_t, 9> kChannelMasks{
    0, 0x4, 0x3, 0x7, 0x107, 0x37, 0x3f, 0x13f, 0xff,
};

bool IsBitDepth(std::uint8_t bits) {
  return bits == 16 || bits == 20 || bits == 24 || bits == 32;
}

absl::Status Validate(const AlacConfig& config) {
  if (config.frame_length == 0 || config.frame_length > kMaxFrameLength ||
      !IsBitDepth(config.bit_depth) || config.channel_count == 0 ||
      config.channel_count > kMaxChannels || config.sample_rate == 0 ||
      config.sample_rate > kMaxSampleRate) {
    return Corrupt("ALAC configuration field is out of range");
  }
  return absl::OkStatus();
}

}

absl::StatusOr<AlacConfig> ParseAlacSpecificConfig(Bytes data) {
  if (data.size() < kAlacSpecificConfigSize) {
    return Corrupt("ALAC configuration is shorter than 24 bytes");
  }
  RecordReader reader(data.first(kAlacSpecificConfigSize),
                      "ALAC configuration");
  AlacConfig config;
  LUX_ASSIGN_OR_RETURN(config.frame_length, reader.U32());
  LUX_ASSIGN_OR_RETURN(const std::uint8_t compatible_version, reader.U8());
  if (compatible_version != 0) {
    return Unsupported("ALAC compatible version");
  }
  LUX_ASSIGN_OR_RETURN(config.bit_depth, reader.U8());
  LUX_RETURN_IF_ERROR(reader.Skip(3));
  LUX_ASSIGN_OR_RETURN(config.channel_count, reader.U8());
  LUX_RETURN_IF_ERROR(reader.Skip(2));
  LUX_ASSIGN_OR_RETURN(config.max_frame_bytes, reader.U32());
  LUX_ASSIGN_OR_RETURN(config.average_bitrate, reader.U32());
  LUX_ASSIGN_OR_RETURN(config.sample_rate, reader.U32());
  LUX_RETURN_IF_ERROR(Validate(config));
  return config;
}

absl::StatusOr<AlacConfig> ParseAlacBox(Bytes full_box_payload) {
  LUX_ASSIGN_OR_RETURN(const Bytes config,
                       FindAlacSpecificConfig(full_box_payload));
  return ParseAlacSpecificConfig(config);
}

absl::StatusOr<Bytes> FindAlacSpecificConfig(Bytes config) {
  Bytes record = config;
  if (config.size() >= kAtomSize &&
      std::ranges::equal(config.subspan(4, kAtomName.size()), kAtomName)) {
    config = config.subspan(kAtomHeaderSize);
  }
  if (config.size() != kAlacSpecificConfigSize) {
    RecordReader reader(config, "alac");
    LUX_ASSIGN_OR_RETURN(const std::uint32_t header, reader.U32());
    if ((header >> 24U) != 0) {
      return Unsupported("alac box version");
    }
    LUX_ASSIGN_OR_RETURN(record, reader.Take(kAlacSpecificConfigSize));
  }
  LUX_RETURN_IF_ERROR(ParseAlacSpecificConfig(record).status());
  return record;
}

AlacCodec ToCodec([[maybe_unused]] const AlacConfig& config) { return {}; }

penumbra::AudioInfo ToAudioInfo(const AlacConfig& config) {
  penumbra::AudioInfo audio;
  audio.sample_rate = static_cast<std::int32_t>(config.sample_rate);
  audio.channel_count = config.channel_count;
  if (config.channel_count < kChannelMasks.size()) {
    audio.channel_mask = kChannelMasks.at(config.channel_count);
  }
  audio.sample_format = config.bit_depth == 16 ? penumbra::SampleFormat::kS16
                                               : penumbra::SampleFormat::kS32;
  return audio;
}

}
