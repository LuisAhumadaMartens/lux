#include "penumbra/desktop/decoder_table.h"

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include "penumbra/interface/decoder_types.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/reference_player/codec_string.h"

namespace penumbra::desktop {
namespace {

constexpr int64_t kUhd60 = int64_t{3840} * 2160 * 60;

bool AcceptsAvc(const reference_player::ParsedCodec& parsed) {
  switch (parsed.profile) {
    case -1:
    case 66:
    case 77:
    case 88:
    case 100:
    case 110:
      return true;
    default:
      return false;
  }
}

bool AcceptsHevc(const reference_player::ParsedCodec& parsed) {
  return parsed.profile == -1 || (parsed.profile >= 1 && parsed.profile <= 3);
}

bool AcceptsVp9(const reference_player::ParsedCodec& parsed) {
  if (parsed.profile == -1) {
    return true;
  }
  if (parsed.profile == 0) {
    return parsed.bit_depth == 8;
  }
  return parsed.profile == 2 && parsed.bit_depth == 10;
}

bool AcceptsAv1(const reference_player::ParsedCodec& parsed) {
  if (parsed.profile == -1) {
    return true;
  }
  return parsed.profile == 0 &&
         (parsed.bit_depth == 8 || parsed.bit_depth == 10);
}

bool AcceptsAny(const reference_player::ParsedCodec& parsed) {
  return parsed.profile >= -1;
}

constexpr std::array<DecoderEntry, 15> kTable = {{
    {.codec = CodecId::kH264,
     .settings_name = "h264",
     .decoder_name = "h264",
     .smooth_luma_samples_per_second = kUhd60,
     .accepts = AcceptsAvc},
    {.codec = CodecId::kHevc,
     .settings_name = "hevc",
     .decoder_name = "hevc",
     .smooth_luma_samples_per_second = kUhd60 / 2,
     .accepts = AcceptsHevc},
    {.codec = CodecId::kVp9,
     .settings_name = "vp9",
     .decoder_name = "vp9",
     .smooth_luma_samples_per_second = kUhd60 / 2,
     .accepts = AcceptsVp9},
    {.codec = CodecId::kVp8,
     .settings_name = "vp8",
     .decoder_name = "vp8",
     .smooth_luma_samples_per_second = kUhd60 / 2,
     .accepts = AcceptsAny},
    {.codec = CodecId::kTheora,
     .settings_name = "theora",
     .decoder_name = "theora",
     .smooth_luma_samples_per_second = kUhd60 / 2,
     .accepts = AcceptsAny},
    {.codec = CodecId::kAv1,
     .settings_name = "av1",
     .decoder_name = "dav1d",
     .smooth_luma_samples_per_second = kUhd60 / 4,
     .accepts = AcceptsAv1},
    {.codec = CodecId::kAac,
     .settings_name = "aac",
     .decoder_name = "aac",
     .smooth_luma_samples_per_second = 0,
     .accepts = AcceptsAny},
    {.codec = CodecId::kOpus,
     .settings_name = "opus",
     .decoder_name = "opus",
     .smooth_luma_samples_per_second = 0,
     .accepts = AcceptsAny},
    {.codec = CodecId::kVorbis,
     .settings_name = "vorbis",
     .decoder_name = "vorbis",
     .smooth_luma_samples_per_second = 0,
     .accepts = AcceptsAny},
    {.codec = CodecId::kAc3,
     .settings_name = "ac3",
     .decoder_name = "ac3",
     .smooth_luma_samples_per_second = 0,
     .accepts = AcceptsAny},
    {.codec = CodecId::kEac3,
     .settings_name = "eac3",
     .decoder_name = "eac3",
     .smooth_luma_samples_per_second = 0,
     .accepts = AcceptsAny},
    {.codec = CodecId::kFlac,
     .settings_name = "flac",
     .decoder_name = "flac",
     .smooth_luma_samples_per_second = 0,
     .accepts = AcceptsAny},
    {.codec = CodecId::kMp3,
     .settings_name = "mp3",
     .decoder_name = "mp3float",
     .smooth_luma_samples_per_second = 0,
     .accepts = AcceptsAny},
    {.codec = CodecId::kPcm,
     .settings_name = "pcm",
     .decoder_name = "pcm_s16le",
     .smooth_luma_samples_per_second = 0,
     .accepts = AcceptsAny},
    {.codec = CodecId::kAlac,
     .settings_name = "alac",
     .decoder_name = "alac",
     .smooth_luma_samples_per_second = 0,
     .accepts = AcceptsAny},
}};

}

std::span<const DecoderEntry> SoftwareDecoderTable() { return kTable; }

const DecoderEntry* FindDecoderEntry(CodecId codec) {
  for (const DecoderEntry& entry : kTable) {
    if (entry.codec == codec) {
      return &entry;
    }
  }
  return nullptr;
}

std::string_view SoftwareDecoderName(const DecoderEntry& entry,
                                     const StreamInfo& info) {
  if (entry.codec != CodecId::kPcm) {
    return entry.decoder_name;
  }
  const auto* audio = std::get_if<AudioInfo>(&info.format);
  if (audio == nullptr) {
    return {};
  }
  switch (audio->sample_format) {
    case SampleFormat::kU8:
      return "pcm_u8";
    case SampleFormat::kS16:
      return "pcm_s16le";
    case SampleFormat::kS32:
      return "pcm_s32le";
    case SampleFormat::kF32:
      return "pcm_f32le";
    case SampleFormat::kUnknown:
    case SampleFormat::kU8Planar:
    case SampleFormat::kS16Planar:
    case SampleFormat::kS32Planar:
    case SampleFormat::kF32Planar:
      break;
  }
  return {};
}

DecoderCandidate SoftwareCandidate(const DecoderEntry& entry) {
  std::string name;
  if (entry.codec == CodecId::kAv1) {
    name = kDav1dDecoderName;
  } else if (entry.codec == CodecId::kPcm) {
    name = std::string(kFfmpegDecoderPrefix) + std::string(entry.settings_name);
  } else {
    name = std::string(kFfmpegDecoderPrefix) + std::string(entry.decoder_name);
  }
  return DecoderCandidate{.name = std::move(name),
                          .kind = DecoderKind::kBundledSoftware,
                          .output = DecoderOutput::kCpuBuffer,
                          .secure = false,
                          .codecs = {entry.codec},
                          .max_width = 0,
                          .max_height = 0,
                          .quirks = {}};
}

bool HasVideoToolboxCandidate(CodecId codec) {
  return codec == CodecId::kH264 || codec == CodecId::kHevc ||
         codec == CodecId::kAv1;
}

DecoderCandidate VideoToolboxCandidate(const DecoderEntry& entry) {
  return DecoderCandidate{.name = std::string(kVideoToolboxDecoderPrefix) +
                                  std::string(entry.settings_name),
                          .kind = DecoderKind::kHardware,
                          .output = DecoderOutput::kGpuSurface,
                          .secure = false,
                          .codecs = {entry.codec},
                          .max_width = 0,
                          .max_height = 0,
                          .quirks = {}};
}

}
