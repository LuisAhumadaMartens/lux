#include "umbra/demux/mp4_sample_entry.h"

#include <bit>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra/interface/stream_info.h"
#include "umbra/base/status.h"
#include "umbra/codec/aac.h"
#include "umbra/codec/ac3.h"
#include "umbra/codec/alac.h"
#include "umbra/codec/av1.h"
#include "umbra/codec/avc.h"
#include "umbra/codec/codec_string.h"
#include "umbra/codec/flac.h"
#include "umbra/codec/hevc.h"
#include "umbra/codec/opus.h"
#include "umbra/codec/pcm.h"
#include "umbra/codec/reader_util.h"
#include "umbra/codec/video_geometry.h"
#include "umbra/codec/vp9.h"
#include "umbra/demux/caption_extractor.h"
#include "umbra/demux/mp4_box.h"
#include "umbra/demux/mp4_protection.h"
#include "umbra/demux/mp4_types.h"
#include "umbra/observability/log.h"

namespace umbra::demux {
namespace {

constexpr size_t kSampleEntryDepth = 7;
constexpr uint32_t kObjectTypeMp3Layer3 = 0x6B;
constexpr uint32_t kObjectTypeMp3Layer2 = 0x69;
constexpr uint8_t kEsDescriptorTag = 0x03;
constexpr uint8_t kDecoderConfigTag = 0x04;
constexpr uint8_t kDecoderSpecificTag = 0x05;
constexpr uint8_t kStreamDependenceFlag = 0x80;
constexpr uint8_t kUrlFlag = 0x40;
constexpr uint8_t kOcrStreamFlag = 0x20;
constexpr size_t kQuickTimeSoundV1Extra = 16;
constexpr double kMaxSoundSampleRate = 768000.0;
constexpr uint32_t kLpcmFlagFloat = 1;
constexpr uint32_t kLpcmFlagBigEndian = 2;
constexpr uint32_t kLpcmFlagSigned = 4;
constexpr uint8_t kPcmConfigLittleEndian = 1;
constexpr uint16_t kLittleEndianMarker = 1;

constexpr uint32_t kAvc1 = FourCc('a', 'v', 'c', '1');
constexpr uint32_t kAvc3 = FourCc('a', 'v', 'c', '3');
constexpr uint32_t kHvc1 = FourCc('h', 'v', 'c', '1');
constexpr uint32_t kHev1 = FourCc('h', 'e', 'v', '1');
constexpr uint32_t kDvh1 = FourCc('d', 'v', 'h', '1');
constexpr uint32_t kDvhe = FourCc('d', 'v', 'h', 'e');
constexpr uint32_t kVp09 = FourCc('v', 'p', '0', '9');
constexpr uint32_t kAv01 = FourCc('a', 'v', '0', '1');
constexpr uint32_t kMp4a = FourCc('m', 'p', '4', 'a');
constexpr uint32_t kQuickTimeMp3 = FourCc('.', 'm', 'p', '3');
constexpr uint32_t kTx3g = FourCc('t', 'x', '3', 'g');
constexpr uint32_t kWvtt = FourCc('w', 'v', 't', 't');
constexpr uint32_t kStpp = FourCc('s', 't', 'p', 'p');
constexpr uint32_t kOpus = FourCc('O', 'p', 'u', 's');
constexpr uint32_t kAc3 = FourCc('a', 'c', '-', '3');
constexpr uint32_t kEc3 = FourCc('e', 'c', '-', '3');
constexpr uint32_t kFlac = FourCc('f', 'L', 'a', 'C');
constexpr uint32_t kAlac = FourCc('a', 'l', 'a', 'c');
constexpr uint32_t kSowt = FourCc('s', 'o', 'w', 't');
constexpr uint32_t kTwos = FourCc('t', 'w', 'o', 's');
constexpr uint32_t kRaw = FourCc('r', 'a', 'w', ' ');
constexpr uint32_t kIn24 = FourCc('i', 'n', '2', '4');
constexpr uint32_t kIn32 = FourCc('i', 'n', '3', '2');
constexpr uint32_t kFl32 = FourCc('f', 'l', '3', '2');
constexpr uint32_t kFl64 = FourCc('f', 'l', '6', '4');
constexpr uint32_t kLpcm = FourCc('l', 'p', 'c', 'm');
constexpr uint32_t kIpcm = FourCc('i', 'p', 'c', 'm');
constexpr uint32_t kFpcm = FourCc('f', 'p', 'c', 'm');
constexpr uint32_t kEnda = FourCc('e', 'n', 'd', 'a');
constexpr uint32_t kPcmC = FourCc('p', 'c', 'm', 'C');
constexpr uint32_t kAvcC = FourCc('a', 'v', 'c', 'C');
constexpr uint32_t kHvcC = FourCc('h', 'v', 'c', 'C');
constexpr uint32_t kVpcC = FourCc('v', 'p', 'c', 'C');
constexpr uint32_t kAv1C = FourCc('a', 'v', '1', 'C');
constexpr uint32_t kEsds = FourCc('e', 's', 'd', 's');
constexpr uint32_t kWave = FourCc('w', 'a', 'v', 'e');
constexpr uint32_t kDOps = FourCc('d', 'O', 'p', 's');
constexpr uint32_t kDac3 = FourCc('d', 'a', 'c', '3');
constexpr uint32_t kDec3 = FourCc('d', 'e', 'c', '3');
constexpr uint32_t kDfLa = FourCc('d', 'f', 'L', 'a');
constexpr uint32_t kPasp = FourCc('p', 'a', 's', 'p');
constexpr uint32_t kColr = FourCc('c', 'o', 'l', 'r');
constexpr uint32_t kNclx = FourCc('n', 'c', 'l', 'x');
constexpr uint32_t kMdcv = FourCc('m', 'd', 'c', 'v');
constexpr uint32_t kClli = FourCc('c', 'l', 'l', 'i');
constexpr uint32_t kDvcC = FourCc('d', 'v', 'c', 'C');
constexpr uint32_t kDvvC = FourCc('d', 'v', 'v', 'C');
constexpr uint32_t kEncv = FourCc('e', 'n', 'c', 'v');
constexpr uint32_t kEnca = FourCc('e', 'n', 'c', 'a');
constexpr uint32_t kSinf = FourCc('s', 'i', 'n', 'f');

std::string FourCcString(uint32_t fourcc) {
  std::string text(4, ' ');
  for (size_t index = 0; index < 4; ++index) {
    text[index] = static_cast<char>((fourcc >> (24 - 8 * index)) & 0xFF);
  }
  return text;
}

struct VisualEntry {
  int32_t width = 0;
  int32_t height = 0;
  std::vector<ChildBox> children;
};

struct AudioEntry {
  int32_t channels = 0;
  int32_t sample_rate = 0;
  uint16_t version = 0;
  uint32_t bits_per_sample = 0;
  uint32_t lpcm_flags = 0;
  uint32_t bytes_per_packet = 0;
  bool extended_fields_valid = true;
  std::vector<ChildBox> children;
};

const ChildBox* FindChild(const std::vector<ChildBox>& children,
                          uint32_t type) {
  for (const ChildBox& child : children) {
    if (child.type == type) {
      return &child;
    }
  }
  return nullptr;
}

absl::StatusOr<VisualEntry> ReadVisualEntry(std::span<const uint8_t> payload) {
  codec::RecordReader reader(payload, "visual sample entry");
  LUX_RETURN_IF_ERROR(reader.Skip(24));
  VisualEntry entry;
  LUX_ASSIGN_OR_RETURN(const uint16_t width, reader.U16());
  LUX_ASSIGN_OR_RETURN(const uint16_t height, reader.U16());
  LUX_RETURN_IF_ERROR(reader.Skip(50));
  entry.width = width;
  entry.height = height;
  LUX_ASSIGN_OR_RETURN(const std::span<const uint8_t> rest,
                       reader.Take(reader.remaining()));
  LUX_ASSIGN_OR_RETURN(entry.children, SplitChildren(rest, kSampleEntryDepth));
  return entry;
}

absl::Status ReadSoundExtras(codec::RecordReader& reader, AudioEntry& entry) {
  if (entry.version == 1) {
    return reader.Skip(kQuickTimeSoundV1Extra);
  }
  if (entry.version != 2) {
    return absl::OkStatus();
  }
  LUX_RETURN_IF_ERROR(reader.Skip(4));
  LUX_ASSIGN_OR_RETURN(const uint64_t rate_bits, reader.Unsigned(8));
  LUX_ASSIGN_OR_RETURN(const uint32_t channels, reader.U32());
  LUX_RETURN_IF_ERROR(reader.Skip(4));
  LUX_ASSIGN_OR_RETURN(entry.bits_per_sample, reader.U32());
  LUX_ASSIGN_OR_RETURN(entry.lpcm_flags, reader.U32());
  LUX_ASSIGN_OR_RETURN(entry.bytes_per_packet, reader.U32());
  LUX_RETURN_IF_ERROR(reader.Skip(4));
  const auto rate = std::bit_cast<double>(rate_bits);
  entry.extended_fields_valid =
      rate >= 1.0 && rate <= kMaxSoundSampleRate && channels >= 1 &&
      channels <= static_cast<uint32_t>(codec::kMaxPcmChannels);
  if (entry.extended_fields_valid) {
    entry.sample_rate = static_cast<int32_t>(rate);
    entry.channels = static_cast<int32_t>(channels);
  }
  return absl::OkStatus();
}

absl::StatusOr<AudioEntry> ReadAudioEntry(std::span<const uint8_t> payload) {
  codec::RecordReader reader(payload, "audio sample entry");
  LUX_RETURN_IF_ERROR(reader.Skip(8));
  AudioEntry entry;
  LUX_ASSIGN_OR_RETURN(entry.version, reader.U16());
  LUX_RETURN_IF_ERROR(reader.Skip(6));
  LUX_ASSIGN_OR_RETURN(const uint16_t channels, reader.U16());
  LUX_ASSIGN_OR_RETURN(const uint16_t bits, reader.U16());
  LUX_RETURN_IF_ERROR(reader.Skip(4));
  LUX_ASSIGN_OR_RETURN(const uint32_t rate, reader.U32());
  entry.channels = channels;
  entry.bits_per_sample = bits;
  entry.sample_rate = static_cast<int32_t>(rate >> 16);
  LUX_RETURN_IF_ERROR(ReadSoundExtras(reader, entry));
  LUX_ASSIGN_OR_RETURN(const std::span<const uint8_t> rest,
                       reader.Take(reader.remaining()));
  LUX_ASSIGN_OR_RETURN(entry.children, SplitChildren(rest, kSampleEntryDepth));
  if (const ChildBox* wave = FindChild(entry.children, kWave);
      wave != nullptr) {
    LUX_ASSIGN_OR_RETURN(const std::vector<ChildBox> nested,
                         SplitChildren(wave->payload, kSampleEntryDepth + 1));
    entry.children.insert(entry.children.end(), nested.begin(), nested.end());
  }
  return entry;
}

penumbra::VideoInfo FallbackVideoInfo(const VisualEntry& entry) {
  return codec::MakeVideoInfo(entry.width, entry.height, entry.width,
                              entry.height, penumbra::Rational::Of(1, 1),
                              penumbra::ColorSpace{});
}

void WarnSourceConflict(std::string_view box) {
  LUX_LOG(kDemux, kWarning).Field("box", box)
      << "container colour metadata disagrees with the bitstream; using the "
         "bitstream";
}

void FillColourCode(uint8_t& target, uint16_t container, bool& conflict) {
  if (container == penumbra::ColorSpace::kUnspecified) {
    return;
  }
  if (target == penumbra::ColorSpace::kUnspecified) {
    target = static_cast<uint8_t>(container);
  } else if (target != container) {
    conflict = true;
  }
}

template <typename T>
void FillHdrValue(std::optional<T>& target, const std::optional<T>& container,
                  std::string_view box) {
  if (!container.has_value()) {
    return;
  }
  if (!target.has_value()) {
    target = container;
  } else if (*target != *container) {
    WarnSourceConflict(box);
  }
}

void ApplyColr(const VisualEntry& entry, penumbra::VideoInfo& info) {
  const ChildBox* colr = FindChild(entry.children, kColr);
  if (colr == nullptr) {
    return;
  }
  codec::RecordReader reader(colr->payload, "colr");
  const absl::StatusOr<uint32_t> type = reader.U32();
  if (!type.ok() || *type != kNclx) {
    return;
  }
  const absl::StatusOr<uint16_t> primaries = reader.U16();
  const absl::StatusOr<uint16_t> transfer = reader.U16();
  const absl::StatusOr<uint16_t> matrix = reader.U16();
  const absl::StatusOr<uint8_t> range = reader.U8();
  if (!primaries.ok() || !transfer.ok() || !matrix.ok() || !range.ok() ||
      *primaries > 255 || *transfer > 255 || *matrix > 255) {
    return;
  }
  bool conflict = false;
  FillColourCode(info.color.primaries, *primaries, conflict);
  FillColourCode(info.color.transfer, *transfer, conflict);
  FillColourCode(info.color.matrix, *matrix, conflict);
  const bool full_range = (*range & 0x80) != 0;
  if (!info.color.range_specified) {
    info.color.full_range = full_range;
    info.color.range_specified = true;
  } else if (info.color.full_range != full_range) {
    conflict = true;
  }
  if (conflict) {
    WarnSourceConflict("colr");
  }
}

void ApplyHdrStaticMetadata(const VisualEntry& entry,
                            penumbra::VideoInfo& info) {
  if (const ChildBox* box = FindChild(entry.children, kMdcv);
      box != nullptr && box->payload.size() == 24) {
    codec::RecordReader reader(box->payload, "mdcv");
    penumbra::MasteringDisplayMetadata metadata;
    bool valid = true;
    for (std::size_t index = 0; index < metadata.display_primaries_x.size();
         ++index) {
      const absl::StatusOr<uint16_t> x = reader.U16();
      const absl::StatusOr<uint16_t> y = reader.U16();
      if (!x.ok() || !y.ok()) {
        valid = false;
        break;
      }
      metadata.display_primaries_x.at(index) = *x;
      metadata.display_primaries_y.at(index) = *y;
    }
    const absl::StatusOr<uint16_t> white_x = reader.U16();
    const absl::StatusOr<uint16_t> white_y = reader.U16();
    const absl::StatusOr<uint32_t> max_luminance = reader.U32();
    const absl::StatusOr<uint32_t> min_luminance = reader.U32();
    if (valid && white_x.ok() && white_y.ok() && max_luminance.ok() &&
        min_luminance.ok()) {
      metadata.white_point_x = *white_x;
      metadata.white_point_y = *white_y;
      metadata.max_luminance = *max_luminance;
      metadata.min_luminance = *min_luminance;
      FillHdrValue(info.hdr_static_metadata.mastering_display,
                   std::optional(metadata), "mdcv");
    }
  }
  if (const ChildBox* box = FindChild(entry.children, kClli);
      box != nullptr && box->payload.size() == 4) {
    codec::RecordReader reader(box->payload, "clli");
    const absl::StatusOr<uint16_t> max_cll = reader.U16();
    const absl::StatusOr<uint16_t> max_fall = reader.U16();
    if (max_cll.ok() && max_fall.ok()) {
      FillHdrValue(info.hdr_static_metadata.max_content_light_level,
                   std::optional(*max_cll), "clli");
      FillHdrValue(info.hdr_static_metadata.max_frame_average_light_level,
                   std::optional(*max_fall), "clli");
    }
  }
}

void ApplyDolbyVisionConfig(const VisualEntry& entry,
                            penumbra::VideoInfo& info) {
  const ChildBox* box = FindChild(entry.children, kDvcC);
  if (box == nullptr) {
    box = FindChild(entry.children, kDvvC);
  }
  if (box == nullptr || box->payload.size() < 5) {
    return;
  }
  const uint8_t profile_level = box->payload[2];
  const uint8_t compatibility = box->payload[3];
  info.dolby_vision = penumbra::DolbyVisionConfig{
      .profile = static_cast<uint8_t>(profile_level >> 1),
      .level = static_cast<uint8_t>(((profile_level & 1U) << 5) |
                                    (compatibility >> 3)),
      .base_layer_compatibility_id =
          static_cast<uint8_t>(box->payload[4] >> 4)};
}

void ApplyPasp(const VisualEntry& entry, penumbra::VideoInfo& info) {
  const ChildBox* pasp = FindChild(entry.children, kPasp);
  if (pasp == nullptr ||
      info.sample_aspect_ratio != penumbra::Rational::Of(1, 1)) {
    return;
  }
  codec::RecordReader reader(pasp->payload, "pasp");
  const absl::StatusOr<uint32_t> horizontal = reader.U32();
  const absl::StatusOr<uint32_t> vertical = reader.U32();
  if (!horizontal.ok() || !vertical.ok() || *horizontal == 0 ||
      *vertical == 0) {
    return;
  }
  const std::optional<penumbra::Rational> ratio =
      penumbra::Rational::Create(*horizontal, *vertical);
  if (!ratio.has_value()) {
    return;
  }
  info.sample_aspect_ratio = *ratio;
  info.display_width = codec::ScaleByAspectRatio(info.display_width, *ratio);
}

void FinishVideoInfo(const VisualEntry& entry, penumbra::VideoInfo& info) {
  ApplyPasp(entry, info);
  ApplyColr(entry, info);
  ApplyHdrStaticMetadata(entry, info);
  ApplyDolbyVisionConfig(entry, info);
}

SampleEntryInfo MakeEntry(
    const SampleEntryContext& context,
    const codec::CodecDescription& description, std::span<const uint8_t> config,
    std::variant<penumbra::VideoInfo, penumbra::AudioInfo> format,
    uint8_t nal_length_size = 0) {
  penumbra::StreamInfo stream;
  stream.track_id = context.track_id;
  stream.codec = codec::CodecIdOf(description);
  stream.codec_string = codec::FormatCodecString(description);
  stream.codec_config = penumbra::SharedBytes::Copy(config);
  stream.nal_length_size = nal_length_size;
  if (stream.codec == penumbra::CodecId::kH264 ||
      stream.codec == penumbra::CodecId::kHevc) {
    stream.nal_unit_framing = penumbra::NalUnitFraming::kLengthPrefixed;
  }
  if (stream.codec == penumbra::CodecId::kAac) {
    stream.aac_framing = penumbra::AacFraming::kRaw;
  }
  stream.time_base = context.time_base;
  stream.language = context.language;
  if (std::holds_alternative<penumbra::VideoInfo>(format)) {
    stream.format = std::get<penumbra::VideoInfo>(format);
  } else {
    stream.format = std::get<penumbra::AudioInfo>(format);
  }
  SampleEntryInfo entry;
  entry.stream = std::move(stream);
  return entry;
}

absl::StatusOr<SampleEntryInfo> BuildAvc(uint32_t fourcc,
                                         const VisualEntry& visual,
                                         const SampleEntryContext& context) {
  const ChildBox* box = FindChild(visual.children, kAvcC);
  if (box == nullptr) {
    return codec::Corrupt("avc sample entry has no avcC box");
  }
  LUX_ASSIGN_OR_RETURN(const codec::AvcConfig config,
                       codec::ParseAvcC(box->payload));
  penumbra::VideoInfo info = FallbackVideoInfo(visual);
  if (!config.sps.empty()) {
    const absl::StatusOr<codec::H264Sps> sps =
        codec::ParseH264Sps(config.sps.front());
    if (sps.ok()) {
      info = codec::ToVideoInfo(*sps);
    }
  }
  FinishVideoInfo(visual, info);
  codec::AvcCodec description = codec::ToCodec(config);
  description.sample_entry = FourCcString(fourcc);
  SampleEntryInfo entry = MakeEntry(context, description, box->payload, info,
                                    config.nal_length_size);
  entry.nal_length_size = config.nal_length_size;
  entry.caption_codec = CaptionCodec::kH264;
  return entry;
}

absl::StatusOr<SampleEntryInfo> BuildHevc(uint32_t fourcc,
                                          const VisualEntry& visual,
                                          const SampleEntryContext& context) {
  const ChildBox* box = FindChild(visual.children, kHvcC);
  if (box == nullptr) {
    return codec::Corrupt("hevc sample entry has no hvcC box");
  }
  LUX_ASSIGN_OR_RETURN(const codec::HevcConfig config,
                       codec::ParseHvcC(box->payload));
  penumbra::VideoInfo info = FallbackVideoInfo(visual);
  for (const codec::HevcNalArray& array : config.arrays) {
    if (array.nal_unit_type != codec::kHevcSpsNalType || array.units.empty()) {
      continue;
    }
    const absl::StatusOr<codec::HevcSps> sps =
        codec::ParseHevcSps(array.units.front());
    if (sps.ok()) {
      info = codec::ToVideoInfo(*sps);
    }
    break;
  }
  info.hdr_static_metadata = codec::HevcStaticMetadata(config);
  FinishVideoInfo(visual, info);
  codec::CodecDescription description =
      codec::ToCodec(config, FourCcString(fourcc));
  if ((fourcc == kDvh1 || fourcc == kDvhe) && info.dolby_vision.has_value()) {
    description = codec::DolbyVisionCodec{.sample_entry = FourCcString(fourcc),
                                          .profile = info.dolby_vision->profile,
                                          .level = info.dolby_vision->level};
  }
  SampleEntryInfo entry = MakeEntry(context, description, box->payload, info,
                                    config.nal_length_size);
  entry.nal_length_size = config.nal_length_size;
  entry.caption_codec = CaptionCodec::kHevc;
  return entry;
}

absl::StatusOr<SampleEntryInfo> BuildVp9(const VisualEntry& visual,
                                         const SampleEntryContext& context) {
  const ChildBox* box = FindChild(visual.children, kVpcC);
  if (box == nullptr) {
    return codec::Corrupt("vp09 sample entry has no vpcC box");
  }
  LUX_ASSIGN_OR_RETURN(const codec::Vp9Config config,
                       codec::ParseVpcC(box->payload));
  penumbra::VideoInfo info = FallbackVideoInfo(visual);
  info.color = codec::ToColorSpace(config);
  FinishVideoInfo(visual, info);
  return MakeEntry(context, codec::ToCodec(config), box->payload, info);
}

absl::StatusOr<SampleEntryInfo> BuildAv1(const VisualEntry& visual,
                                         const SampleEntryContext& context) {
  const ChildBox* box = FindChild(visual.children, kAv1C);
  if (box == nullptr) {
    return codec::Corrupt("av01 sample entry has no av1C box");
  }
  LUX_ASSIGN_OR_RETURN(const codec::Av1Config config,
                       codec::ParseAv1C(box->payload));
  penumbra::VideoInfo info = FallbackVideoInfo(visual);
  if (config.sequence_header.has_value()) {
    const penumbra::VideoInfo from_header =
        codec::ToVideoInfo(*config.sequence_header);
    info.color = from_header.color;
  }
  FinishVideoInfo(visual, info);
  return MakeEntry(context, codec::ToCodec(config), box->payload, info);
}

penumbra::AudioInfo EntryAudioInfo(const AudioEntry& entry) {
  penumbra::AudioInfo info;
  info.sample_rate = entry.sample_rate;
  info.channel_count = entry.channels;
  return info;
}

absl::StatusOr<SampleEntryInfo> BuildMp4a(const AudioEntry& audio,
                                          const SampleEntryContext& context) {
  const ChildBox* box = FindChild(audio.children, kEsds);
  if (box == nullptr) {
    return codec::Corrupt("mp4a sample entry has no esds box");
  }
  LUX_ASSIGN_OR_RETURN(const EsdsInfo esds, ParseEsds(box->payload));
  if (esds.object_type_indication == kObjectTypeMp3Layer3 ||
      esds.object_type_indication == kObjectTypeMp3Layer2) {
    codec::Mp4aCodec description;
    description.object_type_indication = esds.object_type_indication;
    return MakeEntry(context, description, {}, EntryAudioInfo(audio));
  }
  LUX_ASSIGN_OR_RETURN(
      const codec::AacConfig config,
      codec::ParseAudioSpecificConfig(esds.decoder_specific_info));
  codec::Mp4aCodec description = codec::ToCodec(config);
  description.object_type_indication = esds.object_type_indication;
  return MakeEntry(context, description, esds.decoder_specific_info,
                   codec::ToAudioInfo(config));
}

absl::StatusOr<SampleEntryInfo> BuildQuickTimeMp3(
    const AudioEntry& audio, const SampleEntryContext& context) {
  codec::Mp4aCodec description;
  description.object_type_indication = kObjectTypeMp3Layer3;
  return MakeEntry(context, description, {}, EntryAudioInfo(audio));
}

absl::StatusOr<SampleEntryInfo> BuildOpus(const AudioEntry& audio,
                                          const SampleEntryContext& context) {
  const ChildBox* box = FindChild(audio.children, kDOps);
  if (box == nullptr) {
    return codec::Corrupt("Opus sample entry has no dOps box");
  }
  LUX_ASSIGN_OR_RETURN(const codec::OpusConfig config,
                       codec::ParseDOps(box->payload));
  return MakeEntry(context, codec::ToCodec(config), box->payload,
                   codec::ToAudioInfo(config));
}

absl::StatusOr<SampleEntryInfo> BuildAc3(const AudioEntry& audio,
                                         const SampleEntryContext& context) {
  const ChildBox* box = FindChild(audio.children, kDac3);
  if (box == nullptr) {
    return codec::Corrupt("ac-3 sample entry has no dac3 box");
  }
  LUX_ASSIGN_OR_RETURN(const codec::Ac3Config config,
                       codec::ParseDac3(box->payload));
  penumbra::AudioInfo info = codec::ToAudioInfo(config);
  if (info.sample_rate == 0) {
    info.sample_rate = audio.sample_rate;
  }
  return MakeEntry(context, codec::ToCodec(config), box->payload, info);
}

absl::StatusOr<SampleEntryInfo> BuildEac3(const AudioEntry& audio,
                                          const SampleEntryContext& context) {
  const ChildBox* box = FindChild(audio.children, kDec3);
  if (box == nullptr) {
    return codec::Corrupt("ec-3 sample entry has no dec3 box");
  }
  LUX_ASSIGN_OR_RETURN(const codec::Eac3Config config,
                       codec::ParseDec3(box->payload));
  penumbra::AudioInfo info = codec::ToAudioInfo(config);
  if (info.sample_rate == 0) {
    info.sample_rate = audio.sample_rate;
  }
  return MakeEntry(context, codec::ToCodec(config), box->payload, info);
}

absl::StatusOr<SampleEntryInfo> BuildFlac(const AudioEntry& audio,
                                          const SampleEntryContext& context) {
  const ChildBox* box = FindChild(audio.children, kDfLa);
  if (box == nullptr) {
    return codec::Corrupt("fLaC sample entry has no dfLa box");
  }
  LUX_ASSIGN_OR_RETURN(const codec::FlacStreamInfo info,
                       codec::ParseDfLa(box->payload));
  return MakeEntry(context, codec::ToCodec(info), box->payload,
                   codec::ToAudioInfo(info));
}

absl::StatusOr<SampleEntryInfo> BuildAlac(const AudioEntry& audio,
                                          const SampleEntryContext& context) {
  const ChildBox* box = FindChild(audio.children, kAlac);
  if (box == nullptr) {
    return codec::Corrupt("alac sample entry has no alac box");
  }
  LUX_ASSIGN_OR_RETURN(const codec::AlacConfig config,
                       codec::ParseAlacBox(box->payload));
  return MakeEntry(context, codec::ToCodec(config), box->payload,
                   codec::ToAudioInfo(config));
}

bool DeclaresLittleEndian(const AudioEntry& audio) {
  const ChildBox* enda = FindChild(audio.children, kEnda);
  if (enda == nullptr) {
    return false;
  }
  codec::RecordReader reader(enda->payload, "enda");
  const absl::StatusOr<uint16_t> marker = reader.U16();
  return marker.ok() && *marker == kLittleEndianMarker;
}

absl::StatusOr<codec::PcmLayout> IsoPcmLayout(uint32_t fourcc,
                                              const AudioEntry& audio) {
  const ChildBox* box = FindChild(audio.children, kPcmC);
  if (box == nullptr) {
    return codec::Corrupt("PCM sample entry has no pcmC box");
  }
  codec::RecordReader reader(box->payload, "pcmC");
  LUX_RETURN_IF_ERROR(reader.Skip(4));
  LUX_ASSIGN_OR_RETURN(const uint8_t flags, reader.U8());
  LUX_ASSIGN_OR_RETURN(const uint8_t bits, reader.U8());
  return codec::PcmLayout{.bits_per_sample = bits,
                          .big_endian = (flags & kPcmConfigLittleEndian) == 0,
                          .floating_point = fourcc == kFpcm,
                          .is_signed = true};
}

absl::StatusOr<codec::PcmLayout> QuickTimePcmLayout(uint32_t fourcc,
                                                    const AudioEntry& audio) {
  if (audio.bits_per_sample > 64) {
    return codec::Unsupported("PCM sample size");
  }
  const auto bits = static_cast<uint8_t>(audio.bits_per_sample);
  if (fourcc == kLpcm) {
    if (audio.version != 2) {
      return codec::Unsupported("lpcm sample entry version");
    }
    const bool floating = (audio.lpcm_flags & kLpcmFlagFloat) != 0;
    return codec::PcmLayout{
        .bits_per_sample = bits,
        .big_endian = (audio.lpcm_flags & kLpcmFlagBigEndian) != 0,
        .floating_point = floating,
        .is_signed = floating || (audio.lpcm_flags & kLpcmFlagSigned) != 0};
  }
  if (fourcc == kFl32 || fourcc == kFl64) {
    return codec::PcmLayout{
        .bits_per_sample = static_cast<uint8_t>(fourcc == kFl32 ? 32 : 64),
        .big_endian = !DeclaresLittleEndian(audio),
        .floating_point = true,
        .is_signed = true};
  }
  if (fourcc == kIn24 || fourcc == kIn32) {
    return codec::PcmLayout{
        .bits_per_sample = static_cast<uint8_t>(fourcc == kIn24 ? 24 : 32),
        .big_endian = !DeclaresLittleEndian(audio),
        .floating_point = false,
        .is_signed = true};
  }
  if (fourcc == kRaw) {
    return codec::PcmLayout{.bits_per_sample = bits,
                            .big_endian = true,
                            .floating_point = false,
                            .is_signed = bits != 8};
  }
  return codec::PcmLayout{.bits_per_sample = bits,
                          .big_endian = fourcc == kTwos,
                          .floating_point = false,
                          .is_signed = true};
}

int32_t PcmSampleRate(const AudioEntry& audio,
                      const SampleEntryContext& context) {
  if (audio.sample_rate > 0) {
    return audio.sample_rate;
  }
  const int64_t timescale = context.time_base.denominator();
  if (context.time_base.is_positive() && context.time_base.numerator() == 1 &&
      timescale <= static_cast<int64_t>(kMaxSoundSampleRate)) {
    return static_cast<int32_t>(timescale);
  }
  return 0;
}

absl::StatusOr<SampleEntryInfo> BuildPcm(uint32_t fourcc,
                                         const AudioEntry& audio,
                                         const SampleEntryContext& context) {
  LUX_ASSIGN_OR_RETURN(const codec::PcmLayout layout,
                       fourcc == kIpcm || fourcc == kFpcm
                           ? IsoPcmLayout(fourcc, audio)
                           : QuickTimePcmLayout(fourcc, audio));
  LUX_RETURN_IF_ERROR(codec::ValidatePcmLayout(layout));
  const int32_t rate = PcmSampleRate(audio, context);
  if (!audio.extended_fields_valid || audio.channels < 1 ||
      audio.channels > codec::kMaxPcmChannels || rate <= 0) {
    return codec::Unsupported("PCM channel count or sample rate");
  }
  const auto frame_bytes = static_cast<uint32_t>(
      static_cast<size_t>(audio.channels) * codec::PcmBytesPerSample(layout));
  if (audio.version == 2 && audio.bytes_per_packet != 0 &&
      audio.bytes_per_packet != frame_bytes) {
    return codec::Unsupported("PCM samples stored in wider containers");
  }
  SampleEntryInfo entry =
      MakeEntry(context, codec::ToCodec(layout), {},
                codec::ToAudioInfo(layout, rate, audio.channels));
  entry.pcm = PcmEntry{.layout = layout, .frame_bytes = frame_bytes};
  return entry;
}

absl::StatusOr<SampleEntryInfo> ParseVisual(uint32_t fourcc,
                                            std::span<const uint8_t> payload,
                                            const SampleEntryContext& context) {
  LUX_ASSIGN_OR_RETURN(const VisualEntry visual, ReadVisualEntry(payload));
  if (fourcc == kAvc1 || fourcc == kAvc3) {
    return BuildAvc(fourcc, visual, context);
  }
  if (fourcc == kHvc1 || fourcc == kHev1 || fourcc == kDvh1 ||
      fourcc == kDvhe) {
    return BuildHevc(fourcc, visual, context);
  }
  if (fourcc == kVp09) {
    return BuildVp9(visual, context);
  }
  return BuildAv1(visual, context);
}

absl::StatusOr<SampleEntryInfo> ParseAudio(uint32_t fourcc,
                                           std::span<const uint8_t> payload,
                                           const SampleEntryContext& context) {
  LUX_ASSIGN_OR_RETURN(const AudioEntry audio, ReadAudioEntry(payload));
  if (fourcc == kMp4a) {
    return BuildMp4a(audio, context);
  }
  if (fourcc == kQuickTimeMp3) {
    return BuildQuickTimeMp3(audio, context);
  }
  if (fourcc == kOpus) {
    return BuildOpus(audio, context);
  }
  if (fourcc == kAc3) {
    return BuildAc3(audio, context);
  }
  if (fourcc == kEc3) {
    return BuildEac3(audio, context);
  }
  return BuildFlac(audio, context);
}

bool IsPcmFourCc(uint32_t fourcc) {
  return fourcc == kSowt || fourcc == kTwos || fourcc == kRaw ||
         fourcc == kIn24 || fourcc == kIn32 || fourcc == kFl32 ||
         fourcc == kFl64 || fourcc == kLpcm || fourcc == kIpcm ||
         fourcc == kFpcm;
}

absl::Status Unplayable(const absl::Status& status) {
  if (status.code() == absl::StatusCode::kUnimplemented) {
    return status;
  }
  return absl::UnimplementedError(status.message());
}

absl::StatusOr<SampleEntryInfo> ParseLosslessAudio(
    uint32_t fourcc, std::span<const uint8_t> payload,
    const SampleEntryContext& context) {
  const absl::StatusOr<AudioEntry> audio = ReadAudioEntry(payload);
  if (!audio.ok()) {
    return Unplayable(audio.status());
  }
  absl::StatusOr<SampleEntryInfo> entry =
      fourcc == kAlac ? BuildAlac(*audio, context)
                      : BuildPcm(fourcc, *audio, context);
  if (!entry.ok()) {
    return Unplayable(entry.status());
  }
  return entry;
}

bool IsVisualFourCc(uint32_t fourcc) {
  return fourcc == kAvc1 || fourcc == kAvc3 || fourcc == kHvc1 ||
         fourcc == kHev1 || fourcc == kDvh1 || fourcc == kDvhe ||
         fourcc == kVp09 || fourcc == kAv01;
}

bool IsAudioFourCc(uint32_t fourcc) {
  return fourcc == kMp4a || fourcc == kQuickTimeMp3 || fourcc == kOpus ||
         fourcc == kAc3 || fourcc == kEc3 || fourcc == kFlac || fourcc == kAlac;
}

absl::StatusOr<std::vector<ChildBox>> ProtectedEntryChildren(
    uint32_t fourcc, std::span<const uint8_t> payload) {
  if (fourcc == kEncv) {
    LUX_ASSIGN_OR_RETURN(VisualEntry visual, ReadVisualEntry(payload));
    return std::move(visual.children);
  }
  LUX_ASSIGN_OR_RETURN(AudioEntry audio, ReadAudioEntry(payload));
  return std::move(audio.children);
}

absl::StatusOr<SampleEntryInfo> ParseProtected(
    uint32_t fourcc, std::span<const uint8_t> payload,
    const SampleEntryContext& context) {
  LUX_ASSIGN_OR_RETURN(const std::vector<ChildBox> children,
                       ProtectedEntryChildren(fourcc, payload));
  const ChildBox* sinf = FindChild(children, kSinf);
  if (sinf == nullptr) {
    return codec::Corrupt("protected sample entry has no sinf box");
  }
  absl::StatusOr<TrackProtection> protection = ParseSinf(sinf->payload);
  if (!protection.ok()) {
    if (protection.status().code() == absl::StatusCode::kUnimplemented) {
      LUX_LOG(kDemux, kWarning)
              .Field("track", context.track_id)
              .Field("status", protection.status().ToString())
          << "ignoring track with an unsupported protection scheme";
    }
    return protection.status();
  }
  const uint32_t original = protection->original_format;
  if (IsProtectedSampleEntry(original) ||
      (fourcc == kEncv) != IsVisualFourCc(original) ||
      (fourcc == kEnca) != IsAudioFourCc(original)) {
    return absl::UnimplementedError(absl::StrCat(
        "unsupported protected sample entry format ", FourCcString(original)));
  }
  if (original == kAlac) {
    LUX_ASSIGN_OR_RETURN(SampleEntryInfo lossless,
                         ParseLosslessAudio(original, payload, context));
    lossless.protection = std::move(*protection);
    return lossless;
  }
  LUX_ASSIGN_OR_RETURN(SampleEntryInfo entry,
                       fourcc == kEncv
                           ? ParseVisual(original, payload, context)
                           : ParseAudio(original, payload, context));
  entry.protection = std::move(*protection);
  return entry;
}

absl::StatusOr<uint8_t> ReadDescriptorTag(codec::RecordReader& reader,
                                          size_t& size) {
  LUX_ASSIGN_OR_RETURN(const uint8_t tag, reader.U8());
  size = 0;
  for (int index = 0; index < 4; ++index) {
    LUX_ASSIGN_OR_RETURN(const uint8_t byte, reader.U8());
    size = (size << 7) | (byte & 0x7F);
    if ((byte & 0x80) == 0) {
      return tag;
    }
  }
  return codec::Corrupt("descriptor length is too long");
}

absl::Status SkipEsDescriptorFields(codec::RecordReader& reader) {
  LUX_RETURN_IF_ERROR(reader.Skip(2));
  LUX_ASSIGN_OR_RETURN(const uint8_t flags, reader.U8());
  if ((flags & kStreamDependenceFlag) != 0) {
    LUX_RETURN_IF_ERROR(reader.Skip(2));
  }
  if ((flags & kUrlFlag) != 0) {
    LUX_ASSIGN_OR_RETURN(const uint8_t length, reader.U8());
    LUX_RETURN_IF_ERROR(reader.Skip(length));
  }
  if ((flags & kOcrStreamFlag) != 0) {
    LUX_RETURN_IF_ERROR(reader.Skip(2));
  }
  return absl::OkStatus();
}

}

absl::StatusOr<EsdsInfo> ParseEsds(std::span<const uint8_t> payload) {
  codec::RecordReader reader(payload, "esds");
  LUX_RETURN_IF_ERROR(reader.Skip(4));
  size_t size = 0;
  LUX_ASSIGN_OR_RETURN(const uint8_t es_tag, ReadDescriptorTag(reader, size));
  if (es_tag != kEsDescriptorTag) {
    return codec::Corrupt("esds does not start with an ES descriptor");
  }
  LUX_RETURN_IF_ERROR(SkipEsDescriptorFields(reader));
  LUX_ASSIGN_OR_RETURN(const uint8_t config_tag,
                       ReadDescriptorTag(reader, size));
  if (config_tag != kDecoderConfigTag) {
    return codec::Corrupt("esds has no decoder configuration descriptor");
  }
  EsdsInfo info;
  LUX_ASSIGN_OR_RETURN(info.object_type_indication, reader.U8());
  LUX_RETURN_IF_ERROR(reader.Skip(12));
  if (reader.remaining() == 0) {
    return info;
  }
  LUX_ASSIGN_OR_RETURN(const uint8_t specific_tag,
                       ReadDescriptorTag(reader, size));
  if (specific_tag != kDecoderSpecificTag) {
    return info;
  }
  LUX_ASSIGN_OR_RETURN(const std::span<const uint8_t> bytes, reader.Take(size));
  info.decoder_specific_info.assign(bytes.begin(), bytes.end());
  return info;
}

absl::StatusOr<SampleEntryInfo> ParseSampleEntry(
    uint32_t fourcc, std::span<const uint8_t> payload,
    const SampleEntryContext& context) {
  if (fourcc == kTx3g || fourcc == kWvtt || fourcc == kStpp) {
    penumbra::StreamInfo stream;
    stream.track_id = context.track_id;
    stream.codec_string = FourCcString(fourcc);
    stream.time_base = context.time_base;
    stream.language = context.language;
    stream.format = penumbra::TextInfo{};
    SampleEntryInfo entry;
    entry.stream = std::move(stream);
    return entry;
  }
  if (IsProtectedSampleEntry(fourcc)) {
    return ParseProtected(fourcc, payload, context);
  }
  if (IsVisualFourCc(fourcc)) {
    return ParseVisual(fourcc, payload, context);
  }
  if (fourcc == kAlac || IsPcmFourCc(fourcc)) {
    return ParseLosslessAudio(fourcc, payload, context);
  }
  if (IsAudioFourCc(fourcc)) {
    return ParseAudio(fourcc, payload, context);
  }
  return SampleEntryInfo{};
}

}
