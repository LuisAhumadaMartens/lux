#include "penumbra/web/webcodecs/codec_configuration.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/web/webcodecs/frame_output.h"

namespace penumbra::web {
namespace {

constexpr std::string_view kOpusHead = "OpusHead";
constexpr std::string_view kFlacMarker = "fLaC";
constexpr size_t kOpusHeadFixedSize = 19;
constexpr size_t kOpusOpsFixedSize = 11;
constexpr size_t kFlacStreamInfoSize = 34;
constexpr size_t kAvcConfigFixedSize = 4;
constexpr size_t kHevcConfigFixedSize = 13;
constexpr size_t kVp9ConfigFixedSize = 7;
constexpr size_t kAv1ConfigFixedSize = 4;
constexpr std::string_view kDefaultVp9 = "vp09.00.10.08";
constexpr std::string_view kDefaultAv1 = "av01.0.08M.08";
constexpr std::string_view kDefaultAac = "mp4a.40.2";

bool IsPlainCodecString(std::string_view text) {
  return !text.empty() && text.size() <= 64 &&
         std::ranges::all_of(text, [](char value) noexcept {
           return absl::ascii_isalnum(static_cast<unsigned char>(value)) ||
                  value == '.' || value == '-' || value == '_';
         });
}

bool HasPrefix(const StreamInfo& info,
               std::initializer_list<std::string_view> prefixes) {
  if (!IsPlainCodecString(info.codec_string)) {
    return false;
  }
  return std::ranges::any_of(prefixes, [&](std::string_view prefix) noexcept {
    return absl::StartsWith(info.codec_string, prefix);
  });
}

std::string Hex2(uint8_t value) {
  return absl::StrCat(absl::Hex(value, absl::kZeroPad2));
}

uint32_t ReverseBits(uint32_t value) {
  uint32_t result = 0;
  for (int bit = 0; bit < 32; ++bit) {
    result = (result << 1) | ((value >> bit) & 1U);
  }
  return result;
}

std::optional<std::string> DeriveAvc(std::span<const uint8_t> config) {
  if (config.size() < kAvcConfigFixedSize || config[0] != 1) {
    return std::nullopt;
  }
  return absl::StrCat("avc1.", Hex2(config[1]), Hex2(config[2]),
                      Hex2(config[3]));
}

std::optional<std::string> DeriveHevc(std::span<const uint8_t> config) {
  if (config.size() < kHevcConfigFixedSize || config[0] != 1) {
    return std::nullopt;
  }
  constexpr std::array<char, 4> kSpace = {'\0', 'A', 'B', 'C'};
  const uint8_t space = config[1] >> 6;
  const bool high_tier = (config[1] & 0x20) != 0;
  const uint32_t profile = config[1] & 0x1F;
  const uint32_t compatibility = (static_cast<uint32_t>(config[2]) << 24) |
                                 (static_cast<uint32_t>(config[3]) << 16) |
                                 (static_cast<uint32_t>(config[4]) << 8) |
                                 config[5];
  size_t constraint_bytes = 6;
  while (constraint_bytes > 0 && config[5 + constraint_bytes] == 0) {
    --constraint_bytes;
  }
  std::string text = "hvc1.";
  if (space != 0) {
    text.push_back(kSpace.at(space));
  }
  absl::StrAppend(&text, profile, ".", absl::Hex(ReverseBits(compatibility)),
                  ".", high_tier ? "H" : "L",
                  static_cast<uint32_t>(config[12]));
  for (size_t index = 0; index < constraint_bytes; ++index) {
    absl::StrAppend(
        &text, ".",
        absl::AsciiStrToUpper(absl::StrCat(absl::Hex(config[6 + index]))));
  }
  return text;
}

std::optional<std::string> DeriveVp9(std::span<const uint8_t> config) {
  if (config.size() < kVp9ConfigFixedSize || config[0] != 1) {
    return std::nullopt;
  }
  const uint32_t depth = config[6] >> 4;
  if (depth < 8 || depth > 12) {
    return std::nullopt;
  }
  return absl::StrCat("vp09.", absl::Dec(config[4], absl::kZeroPad2), ".",
                      absl::Dec(config[5], absl::kZeroPad2), ".",
                      absl::Dec(depth, absl::kZeroPad2));
}

std::optional<std::string> DeriveAv1(std::span<const uint8_t> config) {
  if (config.size() < kAv1ConfigFixedSize || config[0] != 0x81) {
    return std::nullopt;
  }
  const uint32_t profile = config[1] >> 5;
  const uint32_t level = config[1] & 0x1F;
  const bool high_tier = (config[2] & 0x80) != 0;
  const bool high_depth = (config[2] & 0x40) != 0;
  const bool twelve_bit = (config[2] & 0x20) != 0;
  uint32_t depth = 8;
  if (high_depth) {
    depth = twelve_bit ? 12 : 10;
  }
  return absl::StrCat("av01.", profile, ".", absl::Dec(level, absl::kZeroPad2),
                      high_tier ? "H" : "M", ".",
                      absl::Dec(depth, absl::kZeroPad2));
}

std::string DeriveAac(std::span<const uint8_t> config) {
  if (config.empty()) {
    return std::string(kDefaultAac);
  }
  uint32_t object = config[0] >> 3;
  if (object == 31) {
    if (config.size() < 2) {
      return std::string(kDefaultAac);
    }
    object = 32 + (((config[0] & 0x07U) << 3) | (config[1] >> 5));
  }
  if (object == 0) {
    return std::string(kDefaultAac);
  }
  return absl::StrCat("mp4a.40.", object);
}

std::optional<std::string> PcmString(const StreamInfo& info) {
  const auto* audio = std::get_if<AudioInfo>(&info.format);
  if (audio == nullptr) {
    return std::nullopt;
  }
  constexpr std::array<std::string_view, 5> kNames = {
      "pcm-u8", "pcm-s16", "pcm-s24", "pcm-s32", "pcm-f32"};
  if (std::ranges::find(kNames, info.codec_string) != kNames.end()) {
    return info.codec_string;
  }
  if (info.codec_string != "pcm") {
    return std::nullopt;
  }
  switch (audio->sample_format) {
    case SampleFormat::kU8:
      return "pcm-u8";
    case SampleFormat::kS16:
      return "pcm-s16";
    case SampleFormat::kS32:
      return "pcm-s32";
    case SampleFormat::kF32:
      return "pcm-f32";
    default:
      return std::nullopt;
  }
}

absl::StatusOr<std::vector<uint8_t>> OpusDescription(
    std::span<const uint8_t> config) {
  if (config.empty()) {
    return std::vector<uint8_t>();
  }
  if (config.size() >= kOpusHead.size() &&
      std::equal(kOpusHead.begin(), kOpusHead.end(), config.begin())) {
    if (config.size() < kOpusHeadFixedSize) {
      return absl::InvalidArgumentError("the OpusHead record is truncated");
    }
    return std::vector<uint8_t>(config.begin(), config.end());
  }
  if (config.size() < kOpusOpsFixedSize || config[0] != 0 || config[1] == 0) {
    return absl::InvalidArgumentError("the Opus configuration is invalid");
  }
  const size_t channels = config[1];
  const uint8_t family = config[10];
  const size_t table = family == 0 ? 0 : 2 + channels;
  if (config.size() != kOpusOpsFixedSize + table) {
    return absl::InvalidArgumentError("the dOps record has the wrong size");
  }
  std::vector<uint8_t> head(kOpusHead.begin(), kOpusHead.end());
  head.push_back(1);
  head.push_back(config[1]);
  head.push_back(config[3]);
  head.push_back(config[2]);
  head.push_back(config[7]);
  head.push_back(config[6]);
  head.push_back(config[5]);
  head.push_back(config[4]);
  head.push_back(config[9]);
  head.push_back(config[8]);
  head.push_back(family);
  head.insert(head.end(), config.begin() + kOpusOpsFixedSize, config.end());
  return head;
}

absl::StatusOr<std::vector<uint8_t>> FlacDescription(
    std::span<const uint8_t> config) {
  std::vector<uint8_t> description(kFlacMarker.begin(), kFlacMarker.end());
  if (config.size() >= kFlacMarker.size() &&
      std::equal(kFlacMarker.begin(), kFlacMarker.end(), config.begin())) {
    if (config.size() == kFlacMarker.size()) {
      return absl::InvalidArgumentError("the FLAC header has no metadata");
    }
    return std::vector<uint8_t>(config.begin(), config.end());
  }
  if (config.size() == kFlacStreamInfoSize) {
    description.insert(description.end(), {0x80, 0x00, 0x00, 0x22});
    description.insert(description.end(), config.begin(), config.end());
    return description;
  }
  if (config.size() > 4 && config[0] == 0 && config[1] == 0 && config[2] == 0 &&
      config[3] == 0) {
    description.insert(description.end(), config.begin() + 4, config.end());
    return description;
  }
  return absl::InvalidArgumentError("the FLAC configuration is invalid");
}

absl::StatusOr<std::vector<uint8_t>> DescriptionFor(
    const StreamInfo& info, std::span<const uint8_t> config) {
  switch (info.codec) {
    case CodecId::kH264:
    case CodecId::kHevc:
      if (info.nal_unit_framing == NalUnitFraming::kAnnexB) {
        return std::vector<uint8_t>();
      }
      if (info.nal_unit_framing == NalUnitFraming::kLengthPrefixed &&
          config.empty()) {
        return absl::InvalidArgumentError(
            "length-prefixed video needs its codec configuration record");
      }
      return std::vector<uint8_t>(config.begin(), config.end());
    case CodecId::kAac:
      if (info.aac_framing == AacFraming::kAdts) {
        return std::vector<uint8_t>();
      }
      if (info.aac_framing == AacFraming::kRaw && config.empty()) {
        return absl::InvalidArgumentError(
            "raw AAC needs its AudioSpecificConfig");
      }
      return std::vector<uint8_t>(config.begin(), config.end());
    case CodecId::kOpus:
      return OpusDescription(config);
    case CodecId::kFlac:
      return FlacDescription(config);
    case CodecId::kVorbis:
      if (config.empty()) {
        return absl::InvalidArgumentError("Vorbis needs its header packets");
      }
      return std::vector<uint8_t>(config.begin(), config.end());
    default:
      return std::vector<uint8_t>();
  }
}

}

std::optional<std::string> WebCodecsCodecString(const StreamInfo& info) {
  const std::span<const uint8_t> config = info.codec_config.span();
  switch (info.codec) {
    case CodecId::kH264:
      if (HasPrefix(info, {"avc1.", "avc3."})) {
        return info.codec_string;
      }
      return DeriveAvc(config);
    case CodecId::kHevc:
      if (HasPrefix(info, {"hvc1.", "hev1."})) {
        return info.codec_string;
      }
      return DeriveHevc(config);
    case CodecId::kVp8:
      return "vp8";
    case CodecId::kVp9:
      if (HasPrefix(info, {"vp09."})) {
        return info.codec_string;
      }
      if (auto derived = DeriveVp9(config)) {
        return derived;
      }
      return std::string(kDefaultVp9);
    case CodecId::kAv1:
      if (HasPrefix(info, {"av01."})) {
        return info.codec_string;
      }
      if (auto derived = DeriveAv1(config)) {
        return derived;
      }
      return std::string(kDefaultAv1);
    case CodecId::kAac:
      if (HasPrefix(info, {"mp4a.40."})) {
        return info.codec_string;
      }
      return DeriveAac(config);
    case CodecId::kMp3:
      return "mp3";
    case CodecId::kOpus:
      return "opus";
    case CodecId::kVorbis:
      return "vorbis";
    case CodecId::kFlac:
      return "flac";
    case CodecId::kUnknown:
      return PcmString(info);
    case CodecId::kAc3:
    case CodecId::kEac3:
    case CodecId::kTheora:
    case CodecId::kPcm:
    case CodecId::kAlac:
      return std::nullopt;
  }
  return std::nullopt;
}

absl::StatusOr<CodecConfiguration> MakeCodecConfiguration(
    const StreamInfo& info, HardwareAcceleration acceleration) {
  if (info.type() == StreamType::kText) {
    return absl::InvalidArgumentError("a text stream has no decoder");
  }
  auto codec = WebCodecsCodecString(info);
  if (!codec.has_value()) {
    return absl::UnimplementedError(
        absl::StrCat("WebCodecs has no codec string for ", info.codec));
  }
  auto description = DescriptionFor(info, info.codec_config.span());
  if (!description.ok()) {
    return description.status();
  }
  CodecConfiguration configuration;
  configuration.type = info.type();
  configuration.codec = *std::move(codec);
  configuration.description = *std::move(description);
  if (const auto* video = std::get_if<VideoInfo>(&info.format)) {
    configuration.coded_width =
        video->coded_width > 0 ? video->coded_width : video->display_width;
    configuration.coded_height =
        video->coded_height > 0 ? video->coded_height : video->display_height;
    configuration.display_width =
        video->display_width > 0 ? video->display_width : video->coded_width;
    configuration.display_height =
        video->display_height > 0 ? video->display_height : video->coded_height;
    configuration.hardware_acceleration = acceleration;
    return configuration;
  }
  const auto& audio = std::get<AudioInfo>(info.format);
  if (audio.sample_rate <= 0 || audio.channel_count <= 0) {
    return absl::InvalidArgumentError(
        "an audio stream needs a sample rate and a channel count");
  }
  configuration.sample_rate = audio.sample_rate;
  configuration.channel_count = audio.channel_count;
  return configuration;
}

}
