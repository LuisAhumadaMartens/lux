#ifndef PENUMBRA_DESKTOP_DECODER_TABLE_H_
#define PENUMBRA_DESKTOP_DECODER_TABLE_H_

#include <cstdint>
#include <span>
#include <string_view>

#include "penumbra/interface/decoder_types.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/reference_player/codec_string.h"

namespace penumbra::desktop {

inline constexpr std::string_view kFfmpegDecoderPrefix = "ffmpeg.";
inline constexpr std::string_view kDav1dDecoderName = "dav1d";
inline constexpr std::string_view kVideoToolboxDecoderPrefix = "videotoolbox.";

struct DecoderEntry {
  CodecId codec;
  std::string_view settings_name;
  std::string_view decoder_name;
  int64_t smooth_luma_samples_per_second;
  bool (*accepts)(const reference_player::ParsedCodec& parsed);
};

std::span<const DecoderEntry> SoftwareDecoderTable();

const DecoderEntry* FindDecoderEntry(CodecId codec);

[[nodiscard]] std::string_view SoftwareDecoderName(const DecoderEntry& entry,
                                                   const StreamInfo& info);

[[nodiscard]] DecoderCandidate SoftwareCandidate(const DecoderEntry& entry);

[[nodiscard]] bool HasVideoToolboxCandidate(CodecId codec);

[[nodiscard]] DecoderCandidate VideoToolboxCandidate(const DecoderEntry& entry);

}

#endif
