#include "penumbra/web/mse/mp4_fragment_muxer.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/web/mse/fragment_muxer.h"

namespace penumbra::web {
namespace {

constexpr uint32_t kMovieTimescale = 1000;
constexpr uint32_t kFragmentFlagsDefaultBaseIsMoof = 0x020000;
constexpr uint32_t kTrunFlags = 0x000F01;
constexpr uint32_t kKeySampleFlags = 0x02000000;
constexpr uint32_t kDependentSampleFlags = 0x01010000;
constexpr size_t kAdtsHeaderSize = 7;
constexpr size_t kAdtsCrcSize = 2;
constexpr uint32_t kMicrosecondTimescale = 1'000'000;

using Bytes = std::vector<uint8_t>;

class Writer {
 public:
  void U8(uint32_t value) { bytes_.push_back(static_cast<uint8_t>(value)); }
  void U16(uint32_t value) {
    U8(value >> 8);
    U8(value);
  }
  void U24(uint32_t value) {
    U8(value >> 16);
    U16(value);
  }
  void U32(uint32_t value) {
    U16(value >> 16);
    U16(value);
  }
  void U64(uint64_t value) {
    U32(static_cast<uint32_t>(value >> 32));
    U32(static_cast<uint32_t>(value));
  }
  void Fourcc(std::string_view code) {
    for (const char c : code) {
      U8(static_cast<uint8_t>(c));
    }
  }
  void Zeros(size_t count) { bytes_.insert(bytes_.end(), count, 0); }
  void Append(std::span<const uint8_t> data) {
    bytes_.insert(bytes_.end(), data.begin(), data.end());
  }
  void Append(const Writer& other) { Append(other.bytes_); }
  void FullBox(uint32_t version, uint32_t flags) {
    U8(version);
    U24(flags);
  }
  void Patch32(size_t offset, uint32_t value) {
    bytes_[offset] = static_cast<uint8_t>(value >> 24);
    bytes_[offset + 1] = static_cast<uint8_t>(value >> 16);
    bytes_[offset + 2] = static_cast<uint8_t>(value >> 8);
    bytes_[offset + 3] = static_cast<uint8_t>(value);
  }
  [[nodiscard]] size_t size() const { return bytes_.size(); }
  [[nodiscard]] Bytes Take() { return std::move(bytes_); }

 private:
  Bytes bytes_;
};

Writer Box(std::string_view type, const Writer& payload) {
  Writer box;
  box.U32(static_cast<uint32_t>(payload.size() + 8));
  box.Fourcc(type);
  box.Append(payload);
  return box;
}

void WriteMatrix(Writer& writer, VideoRotation rotation = VideoRotation::kNone,
                 int32_t width = 0, int32_t height = 0) {
  constexpr uint32_t kOne = 0x00010000;
  constexpr uint32_t kMinusOne = 0xFFFF0000;
  const auto fixed = [](int32_t value) {
    return static_cast<uint32_t>(std::max(value, 0)) << 16;
  };
  std::array<uint32_t, 9> matrix = {kOne, 0, 0, 0, kOne, 0, 0, 0, 0x40000000};
  switch (rotation) {
    case VideoRotation::kNone:
      break;
    case VideoRotation::k90:
      matrix = {0, kOne, 0, kMinusOne, 0, 0, fixed(height), 0, 0x40000000};
      break;
    case VideoRotation::k180:
      matrix = {kMinusOne,     0,         0, 0, kMinusOne, 0, fixed(width),
                fixed(height), 0x40000000};
      break;
    case VideoRotation::k270:
      matrix = {0, kMinusOne, 0, kOne, 0, 0, 0, fixed(width), 0x40000000};
      break;
  }
  for (const uint32_t value : matrix) {
    writer.U32(value);
  }
}

uint32_t PackedLanguage(const std::string& language) {
  if (language.size() != 3 || !std::ranges::all_of(language, [](char c) {
        return c >= 'a' && c <= 'z';
      })) {
    return 0x55C4;
  }
  uint32_t packed = 0;
  for (const char c : language) {
    packed = (packed << 5) | static_cast<uint32_t>(c - 0x60);
  }
  return packed;
}

void WriteDescriptor(Writer& writer, uint32_t tag, const Writer& body) {
  const auto size = static_cast<uint32_t>(body.size());
  writer.U8(tag);
  writer.U8(0x80 | ((size >> 21) & 0x7F));
  writer.U8(0x80 | ((size >> 14) & 0x7F));
  writer.U8(0x80 | ((size >> 7) & 0x7F));
  writer.U8(size & 0x7F);
  writer.Append(body);
}

Writer EsdsPayload(uint32_t object_type, std::span<const uint8_t> config) {
  Writer decoder;
  decoder.U8(object_type);
  decoder.U8(0x15);
  decoder.U24(0);
  decoder.U32(0);
  decoder.U32(0);
  if (!config.empty()) {
    Writer decoder_specific;
    decoder_specific.Append(config);
    WriteDescriptor(decoder, 0x05, decoder_specific);
  }
  Writer sl;
  sl.U8(0x02);
  Writer descriptor;
  descriptor.U16(0);
  descriptor.U8(0);
  WriteDescriptor(descriptor, 0x04, decoder);
  WriteDescriptor(descriptor, 0x06, sl);
  Writer esds;
  esds.FullBox(0, 0);
  WriteDescriptor(esds, 0x03, descriptor);
  return esds;
}

constexpr uint32_t kMpeg4AudioObjectType = 0x40;
constexpr uint32_t kMpeg2AudioObjectType = 0x69;
constexpr uint32_t kMpeg1AudioObjectType = 0x6B;
constexpr int32_t kLowestMpeg1SampleRate = 32000;

struct CodecEntry {
  std::string_view entry;
  std::string_view config_box;
  bool wrap_esds = false;
  uint32_t object_type = kMpeg4AudioObjectType;
};

std::optional<CodecEntry> EntryFor(const StreamInfo& stream) {
  const bool in_band = stream.codec_string.starts_with("avc3") ||
                       stream.codec_string.starts_with("hev1");
  switch (stream.codec) {
    case CodecId::kH264:
      return CodecEntry{.entry = in_band ? "avc3" : "avc1",
                        .config_box = "avcC",
                        .wrap_esds = false};
    case CodecId::kHevc:
      return CodecEntry{.entry = in_band ? "hev1" : "hvc1",
                        .config_box = "hvcC",
                        .wrap_esds = false};
    case CodecId::kVp9:
      return CodecEntry{
          .entry = "vp09", .config_box = "vpcC", .wrap_esds = false};
    case CodecId::kAv1:
      return CodecEntry{
          .entry = "av01", .config_box = "av1C", .wrap_esds = false};
    case CodecId::kAac:
      return CodecEntry{
          .entry = "mp4a", .config_box = "esds", .wrap_esds = true};
    case CodecId::kOpus:
      return CodecEntry{
          .entry = "Opus", .config_box = "dOps", .wrap_esds = false};
    case CodecId::kAc3:
      return CodecEntry{
          .entry = "ac-3", .config_box = "dac3", .wrap_esds = false};
    case CodecId::kEac3:
      return CodecEntry{
          .entry = "ec-3", .config_box = "dec3", .wrap_esds = false};
    case CodecId::kFlac:
      return CodecEntry{
          .entry = "fLaC", .config_box = "dfLa", .wrap_esds = false};
    case CodecId::kMp3: {
      const auto* audio = std::get_if<AudioInfo>(&stream.format);
      if (audio == nullptr || audio->sample_rate <= 0) {
        return std::nullopt;
      }
      return CodecEntry{
          .entry = "mp4a",
          .config_box = "esds",
          .wrap_esds = true,
          .object_type = audio->sample_rate >= kLowestMpeg1SampleRate
                             ? kMpeg1AudioObjectType
                             : kMpeg2AudioObjectType};
    }
    case CodecId::kUnknown:
    case CodecId::kVp8:
    case CodecId::kVorbis:
    case CodecId::kTheora:
      return std::nullopt;
  }
  return std::nullopt;
}

bool HasColour(const ColorSpace& color) {
  return color.range_specified || color.primaries != ColorSpace::kUnspecified ||
         color.transfer != ColorSpace::kUnspecified ||
         color.matrix != ColorSpace::kUnspecified;
}

Writer VisualSampleEntry(const StreamInfo& stream, const VideoInfo& video,
                         const CodecEntry& codec) {
  const int32_t width =
      video.display_width > 0 ? video.display_width : video.coded_width;
  const int32_t height =
      video.display_height > 0 ? video.display_height : video.coded_height;
  Writer entry;
  entry.Zeros(6);
  entry.U16(1);
  entry.Zeros(16);
  entry.U16(static_cast<uint32_t>(width));
  entry.U16(static_cast<uint32_t>(height));
  entry.U32(0x00480000);
  entry.U32(0x00480000);
  entry.U32(0);
  entry.U16(1);
  entry.Zeros(32);
  entry.U16(0x0018);
  entry.U16(0xFFFF);
  Writer config;
  config.Append(stream.codec_config.span());
  entry.Append(Box(codec.config_box, config));
  const Rational aspect = video.sample_aspect_ratio;
  if (aspect.is_positive() && aspect != Rational::Of(1, 1) &&
      aspect.numerator() <= std::numeric_limits<uint32_t>::max() &&
      aspect.denominator() <= std::numeric_limits<uint32_t>::max()) {
    Writer pasp;
    pasp.U32(static_cast<uint32_t>(aspect.numerator()));
    pasp.U32(static_cast<uint32_t>(aspect.denominator()));
    entry.Append(Box("pasp", pasp));
  }
  if (HasColour(video.color)) {
    Writer colr;
    colr.Fourcc("nclx");
    colr.U16(video.color.primaries);
    colr.U16(video.color.transfer);
    colr.U16(video.color.matrix);
    colr.U8(video.color.full_range ? 0x80 : 0);
    entry.Append(Box("colr", colr));
  }
  return Box(codec.entry, entry);
}

struct EntryConfig {
  std::vector<uint8_t> record;
  int channel_count = 0;
};

uint32_t LittleEndian(std::span<const uint8_t> bytes) {
  uint32_t value = 0;
  for (size_t index = bytes.size(); index > 0; --index) {
    value = (value << 8) | bytes[index - 1];
  }
  return value;
}

absl::StatusOr<EntryConfig> OpusEntryConfig(std::span<const uint8_t> config) {
  constexpr std::string_view kHead = "OpusHead";
  constexpr size_t kFixedHead = 19;
  constexpr size_t kFixedOps = 11;
  EntryConfig result;
  if (config.size() >= kHead.size() &&
      std::equal(kHead.begin(), kHead.end(), config.begin())) {
    if (config.size() < kFixedHead || (config[8] >> 4) != 0) {
      return absl::InvalidArgumentError("the OpusHead record is invalid");
    }
    const size_t channels = config[9];
    const uint32_t family = config[18];
    const size_t table = family == 0 ? 0 : 2 + channels;
    if (channels == 0 || config.size() != kFixedHead + table ||
        (family == 0 && channels > 2)) {
      return absl::InvalidArgumentError("the OpusHead record is invalid");
    }
    Writer ops;
    ops.U8(0);
    ops.U8(static_cast<uint32_t>(channels));
    ops.U16(LittleEndian(config.subspan(10, 2)));
    ops.U32(LittleEndian(config.subspan(12, 4)));
    ops.U16(LittleEndian(config.subspan(16, 2)));
    ops.U8(family);
    ops.Append(config.subspan(kFixedHead));
    result.record = ops.Take();
    result.channel_count = static_cast<int>(channels);
    return result;
  }
  if (config.size() < kFixedOps || config[0] != 0 || config[1] == 0) {
    return absl::InvalidArgumentError("the Opus configuration is invalid");
  }
  result.record.assign(config.begin(), config.end());
  result.channel_count = config[1];
  return result;
}

absl::StatusOr<EntryConfig> FlacEntryConfig(std::span<const uint8_t> config) {
  constexpr std::string_view kMagic = "fLaC";
  EntryConfig result;
  if (config.size() >= kMagic.size() &&
      std::equal(kMagic.begin(), kMagic.end(), config.begin())) {
    if (config.size() == kMagic.size()) {
      return absl::InvalidArgumentError("the FLAC header has no metadata");
    }
    Writer dfla;
    dfla.FullBox(0, 0);
    dfla.Append(config.subspan(kMagic.size()));
    result.record = dfla.Take();
    return result;
  }
  result.record.assign(config.begin(), config.end());
  return result;
}

absl::StatusOr<EntryConfig> EntryConfigFor(const StreamInfo& stream) {
  const std::span<const uint8_t> config = stream.codec_config.span();
  switch (stream.codec) {
    case CodecId::kOpus:
      return OpusEntryConfig(config);
    case CodecId::kFlac:
      return FlacEntryConfig(config);
    default:
      return EntryConfig{.record = {config.begin(), config.end()},
                         .channel_count = 0};
  }
}

Writer AudioSampleEntry(const AudioInfo& audio, const CodecEntry& codec,
                        const EntryConfig& config) {
  Writer entry;
  entry.Zeros(6);
  entry.U16(1);
  entry.Zeros(8);
  entry.U16(static_cast<uint32_t>(std::max(
      config.channel_count > 0 ? config.channel_count : audio.channel_count,
      1)));
  entry.U16(16);
  entry.U16(0);
  entry.U16(0);
  entry.U32(audio.sample_rate > 0 && audio.sample_rate < 65536
                ? static_cast<uint32_t>(audio.sample_rate) << 16
                : 0);
  if (codec.wrap_esds) {
    entry.Append(
        Box(codec.config_box, EsdsPayload(codec.object_type, config.record)));
  } else {
    Writer record;
    record.Append(config.record);
    entry.Append(Box(codec.config_box, record));
  }
  return Box(codec.entry, entry);
}

std::optional<uint32_t> NalLengthSize(const StreamInfo& stream) {
  const std::span<const uint8_t> config = stream.codec_config.span();
  const size_t index = stream.codec == CodecId::kHevc ? 21 : 4;
  if (config.size() <= index) {
    return std::nullopt;
  }
  return static_cast<uint32_t>(config[index] & 0x03) + 1;
}

absl::StatusOr<Bytes> AnnexBToLengthPrefixed(std::span<const uint8_t> data,
                                             uint32_t length_size) {
  std::vector<std::pair<size_t, size_t>> units;
  size_t position = 0;
  std::optional<size_t> begin;
  size_t scan = 0;
  while (scan + 3 <= data.size()) {
    if (data[scan] == 0 && data[scan + 1] == 0 && data[scan + 2] == 1) {
      if (begin.has_value()) {
        size_t end = scan;
        while (end > *begin && data[end - 1] == 0) {
          --end;
        }
        units.emplace_back(*begin, end);
      }
      begin = scan + 3;
      scan += 3;
    } else {
      ++scan;
    }
  }
  if (!begin.has_value()) {
    return absl::InvalidArgumentError("the access unit has no start code");
  }
  size_t last_end = data.size();
  while (last_end > *begin && data[last_end - 1] == 0) {
    --last_end;
  }
  units.emplace_back(*begin, last_end);
  const uint64_t limit = uint64_t{1} << (8 * length_size);
  Bytes output;
  output.reserve(data.size() + (units.size() * length_size));
  for (const auto& [from, to] : units) {
    const size_t size = to - from;
    if (size == 0) {
      continue;
    }
    if (size >= limit) {
      return absl::InvalidArgumentError(
          "a NAL unit does not fit the configured length field");
    }
    for (uint32_t shift = length_size; shift > 0; --shift) {
      output.push_back(static_cast<uint8_t>(size >> (8 * (shift - 1))));
    }
    output.insert(output.end(), data.begin() + static_cast<ptrdiff_t>(from),
                  data.begin() + static_cast<ptrdiff_t>(to));
    position = to;
  }
  if (position == 0) {
    return absl::InvalidArgumentError("the access unit is empty");
  }
  return output;
}

absl::StatusOr<std::span<const uint8_t>> StripAdts(
    std::span<const uint8_t> data) {
  if (data.size() < kAdtsHeaderSize || data[0] != 0xFF ||
      (data[1] & 0xF6) != 0xF0) {
    return absl::InvalidArgumentError("the audio frame has no ADTS header");
  }
  const bool protected_frame = (data[1] & 0x01) == 0;
  const size_t header = kAdtsHeaderSize + (protected_frame ? kAdtsCrcSize : 0);
  const size_t frame = (static_cast<size_t>(data[3] & 0x03) << 11) |
                       (static_cast<size_t>(data[4]) << 3) | (data[5] >> 5);
  if ((data[6] & 0x03) != 0) {
    return absl::InvalidArgumentError(
        "an ADTS frame with several raw data blocks cannot be remuxed");
  }
  if (frame != data.size() || frame <= header) {
    return absl::InvalidArgumentError(
        "the ADTS frame length does not match the sample");
  }
  return data.subspan(header);
}

struct Prepared {
  Bytes payload;
  int64_t dts = 0;
  int64_t cts_offset = 0;
  int64_t duration = 0;
  bool key = false;
  bool discontinuity = false;
};

class Mp4FragmentMuxer final : public FragmentMuxer {
 public:
  Mp4FragmentMuxer(StreamInfo stream, CodecEntry codec,
                   EntryConfig entry_config, uint32_t timescale,
                   Rational time_base, TimeDelta decode_bias, std::string mime)
      : stream_(std::move(stream)),
        codec_(codec),
        entry_config_(std::move(entry_config)),
        timescale_(timescale),
        time_base_(time_base),
        decode_bias_(decode_bias),
        mime_(std::move(mime)) {}

  [[nodiscard]] const std::string& MimeType() const override { return mime_; }

  [[nodiscard]] absl::StatusOr<SharedBytes> InitializationSegment() override {
    Writer file;
    Writer ftyp;
    ftyp.Fourcc("iso6");
    ftyp.U32(0);
    ftyp.Fourcc("iso6");
    ftyp.Fourcc("isom");
    file.Append(Box("ftyp", ftyp));
    file.Append(Box("moov", Movie()));
    return SharedBytes::Adopt(file.Take());
  }

  [[nodiscard]] absl::StatusOr<MuxedSegment> MediaSegment(
      std::span<const EncodedSample> samples) override {
    if (samples.empty()) {
      return absl::InvalidArgumentError("a media segment needs samples");
    }
    const std::optional<int64_t> bias =
        Rescale(decode_bias_.InMicroseconds(), kMicrosecondTimeBase, time_base_,
                Rounding::kNearest);
    if (!bias.has_value() || *bias > (int64_t{1} << 61) ||
        *bias < -(int64_t{1} << 61)) {
      return absl::InvalidArgumentError("the decode bias is out of range");
    }
    std::vector<Prepared> prepared;
    prepared.reserve(samples.size());
    for (const EncodedSample& sample : samples) {
      auto item = Prepare(sample);
      if (!item.ok()) {
        return item.status();
      }
      prepared.push_back(*std::move(item));
    }
    if (absl::Status status = ResolveDurations(prepared); !status.ok()) {
      return status;
    }
    MuxedSegment segment;
    segment.start = MediaTime::Infinite();
    segment.end = MediaTime::NegativeInfinite();
    Writer output;
    size_t begin = 0;
    while (begin < prepared.size()) {
      size_t end = begin + 1;
      while (end < prepared.size() && !prepared[end].discontinuity) {
        ++end;
      }
      absl::Status status = WriteFragment(
          std::span<const Prepared>(prepared).subspan(begin, end - begin),
          *bias, output, segment);
      if (!status.ok()) {
        return status;
      }
      begin = end;
    }
    segment.bytes = SharedBytes::Adopt(output.Take());
    return segment;
  }

 private:
  [[nodiscard]] static absl::Status ResolveDurations(
      std::vector<Prepared>& prepared) {
    for (size_t i = 0; i < prepared.size(); ++i) {
      const bool has_next =
          i + 1 < prepared.size() && !prepared[i + 1].discontinuity;
      if (has_next) {
        const int64_t delta = prepared[i + 1].dts - prepared[i].dts;
        if (delta < 0) {
          return absl::InvalidArgumentError(
              "decode timestamps go backwards inside a segment");
        }
        prepared[i].duration = delta;
      } else if (prepared[i].duration < 0) {
        if (i == 0 || prepared[i - 1].duration < 0) {
          return absl::InvalidArgumentError("sample durations are unknown");
        }
        prepared[i].duration = prepared[i - 1].duration;
      }
    }
    return absl::OkStatus();
  }

  [[nodiscard]] Writer Movie() const {
    Writer mvhd;
    mvhd.FullBox(0, 0);
    mvhd.U32(0);
    mvhd.U32(0);
    mvhd.U32(kMovieTimescale);
    mvhd.U32(0);
    mvhd.U32(0x00010000);
    mvhd.U16(0x0100);
    mvhd.Zeros(10);
    WriteMatrix(mvhd);
    mvhd.Zeros(24);
    mvhd.U32(TrackId() + 1);
    Writer moov;
    moov.Append(Box("mvhd", mvhd));
    moov.Append(Box("trak", Track()));
    Writer trex;
    trex.FullBox(0, 0);
    trex.U32(TrackId());
    trex.U32(1);
    trex.U32(0);
    trex.U32(0);
    trex.U32(0);
    Writer mvex;
    mvex.Append(Box("trex", trex));
    moov.Append(Box("mvex", mvex));
    return moov;
  }

  [[nodiscard]] uint32_t TrackId() const {
    return stream_.track_id == 0 ? 1 : stream_.track_id;
  }

  [[nodiscard]] Writer Track() const {
    const bool video = stream_.type() == StreamType::kVideo;
    Writer tkhd;
    tkhd.FullBox(0, 3);
    tkhd.U32(0);
    tkhd.U32(0);
    tkhd.U32(TrackId());
    tkhd.U32(0);
    tkhd.U32(0);
    tkhd.Zeros(8);
    tkhd.U16(0);
    tkhd.U16(0);
    tkhd.U16(video ? 0 : 0x0100);
    tkhd.U16(0);
    if (const auto* info = std::get_if<VideoInfo>(&stream_.format)) {
      const int32_t width =
          info->display_width > 0 ? info->display_width : info->coded_width;
      const int32_t height =
          info->display_height > 0 ? info->display_height : info->coded_height;
      WriteMatrix(tkhd, info->rotation, width, height);
      tkhd.U32(static_cast<uint32_t>(width) << 16);
      tkhd.U32(static_cast<uint32_t>(height) << 16);
    } else {
      WriteMatrix(tkhd);
      tkhd.U32(0);
      tkhd.U32(0);
    }
    Writer mdhd;
    mdhd.FullBox(0, 0);
    mdhd.U32(0);
    mdhd.U32(0);
    mdhd.U32(timescale_);
    mdhd.U32(0);
    mdhd.U16(PackedLanguage(stream_.language));
    mdhd.U16(0);
    Writer hdlr;
    hdlr.FullBox(0, 0);
    hdlr.U32(0);
    hdlr.Fourcc(video ? "vide" : "soun");
    hdlr.Zeros(12);
    hdlr.U8(0);
    Writer media_header;
    if (video) {
      media_header.FullBox(0, 1);
      media_header.U16(0);
      media_header.Zeros(6);
    } else {
      media_header.FullBox(0, 0);
      media_header.U16(0);
      media_header.U16(0);
    }
    Writer url;
    url.FullBox(0, 1);
    Writer dref;
    dref.FullBox(0, 0);
    dref.U32(1);
    dref.Append(Box("url ", url));
    Writer dinf;
    dinf.Append(Box("dref", dref));
    Writer stsd;
    stsd.FullBox(0, 0);
    stsd.U32(1);
    if (const auto* info = std::get_if<VideoInfo>(&stream_.format)) {
      stsd.Append(VisualSampleEntry(stream_, *info, codec_));
    } else {
      stsd.Append(AudioSampleEntry(std::get<AudioInfo>(stream_.format), codec_,
                                   entry_config_));
    }
    Writer stts;
    stts.FullBox(0, 0);
    stts.U32(0);
    const Writer stsc = stts;
    Writer stsz;
    stsz.FullBox(0, 0);
    stsz.U32(0);
    stsz.U32(0);
    const Writer stco = stts;
    Writer stbl;
    stbl.Append(Box("stsd", stsd));
    stbl.Append(Box("stts", stts));
    stbl.Append(Box("stsc", stsc));
    stbl.Append(Box("stsz", stsz));
    stbl.Append(Box("stco", stco));
    Writer minf;
    minf.Append(Box(video ? "vmhd" : "smhd", media_header));
    minf.Append(Box("dinf", dinf));
    minf.Append(Box("stbl", stbl));
    Writer mdia;
    mdia.Append(Box("mdhd", mdhd));
    mdia.Append(Box("hdlr", hdlr));
    mdia.Append(Box("minf", minf));
    Writer trak;
    trak.Append(Box("tkhd", tkhd));
    trak.Append(Box("mdia", mdia));
    return trak;
  }

  [[nodiscard]] absl::StatusOr<int64_t> ToTrackTime(Timestamp timestamp) const {
    const std::optional<Timestamp> scaled =
        Rescale(timestamp, time_base_, Rounding::kNearest);
    if (!scaled.has_value() || !scaled->is_known()) {
      return absl::InvalidArgumentError("a sample timestamp is out of range");
    }
    constexpr int64_t kLimit = int64_t{1} << 61;
    if (scaled->value > kLimit || scaled->value < -kLimit) {
      return absl::InvalidArgumentError("a sample timestamp is out of range");
    }
    return scaled->value;
  }

  [[nodiscard]] absl::StatusOr<Prepared> Prepare(
      const EncodedSample& sample) const {
    Prepared item;
    item.key = stream_.type() == StreamType::kAudio || sample.key_frame;
    item.discontinuity = sample.discontinuity;
    if (sample.encryption.has_value()) {
      return absl::UnimplementedError("encrypted samples cannot be remuxed");
    }
    if (sample.data.empty()) {
      return absl::InvalidArgumentError("a sample has no data");
    }
    if (!sample.pts.is_known() && !sample.dts.is_known()) {
      return absl::InvalidArgumentError("a sample has no timestamps");
    }
    const Timestamp pts = sample.pts.is_known() ? sample.pts : sample.dts;
    const Timestamp dts = sample.dts.is_known() ? sample.dts : sample.pts;
    auto pts_value = ToTrackTime(pts);
    auto dts_value = ToTrackTime(dts);
    if (!pts_value.ok()) {
      return pts_value.status();
    }
    if (!dts_value.ok()) {
      return dts_value.status();
    }
    item.dts = *dts_value;
    item.cts_offset = *pts_value - *dts_value;
    item.duration = -1;
    if (sample.duration.is_known()) {
      auto duration = ToTrackTime(sample.duration);
      if (!duration.ok()) {
        return duration.status();
      }
      item.duration = std::max<int64_t>(*duration, 0);
    }
    if (item.cts_offset < std::numeric_limits<int32_t>::min() ||
        item.cts_offset > std::numeric_limits<int32_t>::max()) {
      return absl::InvalidArgumentError(
          "the composition offset does not fit the fragment");
    }
    return PreparePayload(sample, std::move(item));
  }

  [[nodiscard]] absl::StatusOr<Prepared> PreparePayload(
      const EncodedSample& sample, Prepared item) const {
    const std::span<const uint8_t> data = sample.data.span();
    if (stream_.codec == CodecId::kH264 || stream_.codec == CodecId::kHevc) {
      if (stream_.nal_unit_framing == NalUnitFraming::kAnnexB) {
        const std::optional<uint32_t> length_size = NalLengthSize(stream_);
        if (!length_size.has_value()) {
          return absl::InvalidArgumentError(
              "the codec configuration is too short");
        }
        auto converted = AnnexBToLengthPrefixed(data, *length_size);
        if (!converted.ok()) {
          return converted.status();
        }
        item.payload = *std::move(converted);
        return item;
      }
    } else if (stream_.codec == CodecId::kAac &&
               stream_.aac_framing == AacFraming::kAdts) {
      auto raw = StripAdts(data);
      if (!raw.ok()) {
        return raw.status();
      }
      item.payload.assign(raw->begin(), raw->end());
      return item;
    }
    item.payload.assign(data.begin(), data.end());
    return item;
  }

  [[nodiscard]] absl::Status WriteFragment(std::span<const Prepared> run,
                                           int64_t bias, Writer& output,
                                           MuxedSegment& segment) {
    const int64_t base = run.front().dts + bias;
    if (base < 0) {
      return absl::InvalidArgumentError(
          "the decode timestamp precedes the decode bias");
    }
    uint64_t payload_size = 0;
    for (const Prepared& item : run) {
      payload_size += item.payload.size();
      if (std::cmp_greater(item.duration,
                           std::numeric_limits<uint32_t>::max()) ||
          item.payload.size() > std::numeric_limits<uint32_t>::max()) {
        return absl::InvalidArgumentError(
            "a sample is too large for a fragment");
      }
    }
    if (payload_size > std::numeric_limits<uint32_t>::max() - 8) {
      return absl::InvalidArgumentError("the fragment is too large");
    }
    Writer mfhd;
    mfhd.FullBox(0, 0);
    mfhd.U32(++sequence_);
    Writer tfhd;
    tfhd.FullBox(0, kFragmentFlagsDefaultBaseIsMoof);
    tfhd.U32(TrackId());
    Writer tfdt;
    tfdt.FullBox(1, 0);
    tfdt.U64(static_cast<uint64_t>(base));
    Writer trun;
    trun.FullBox(1, kTrunFlags);
    trun.U32(static_cast<uint32_t>(run.size()));
    const size_t offset_position = trun.size();
    trun.U32(0);
    for (const Prepared& item : run) {
      trun.U32(static_cast<uint32_t>(item.duration));
      trun.U32(static_cast<uint32_t>(item.payload.size()));
      trun.U32(item.key ? kKeySampleFlags : kDependentSampleFlags);
      trun.U32(static_cast<uint32_t>(static_cast<int32_t>(item.cts_offset)));
    }
    const size_t moof_size =
        8 + (8 + mfhd.size()) +
        (8 + 8 + tfhd.size() + 8 + tfdt.size() + 8 + trun.size());
    trun.Patch32(offset_position, static_cast<uint32_t>(moof_size + 8));
    Writer traf;
    traf.Append(Box("tfhd", tfhd));
    traf.Append(Box("tfdt", tfdt));
    traf.Append(Box("trun", trun));
    Writer moof;
    moof.Append(Box("mfhd", mfhd));
    moof.Append(Box("traf", traf));
    output.Append(Box("moof", moof));
    output.U32(static_cast<uint32_t>(payload_size + 8));
    output.Fourcc("mdat");
    for (const Prepared& item : run) {
      output.Append(item.payload);
    }
    for (const Prepared& item : run) {
      const int64_t pts_value = item.dts + item.cts_offset;
      const std::optional<MediaTime> pts = ToMediaTime(
          {.value = pts_value, .time_base = time_base_}, Rounding::kNearest);
      const std::optional<MediaTime> end = ToMediaTime(
          {.value = pts_value + item.duration, .time_base = time_base_},
          Rounding::kNearest);
      if (!pts.has_value() || !pts->is_finite() || !end.has_value() ||
          !end->is_finite()) {
        return absl::InvalidArgumentError("sample timing is out of range");
      }
      segment.start = std::min(segment.start, *pts);
      segment.end = std::max(segment.end, *end);
      if (item.key) {
        segment.random_access_points.push_back(*pts);
      }
    }
    return absl::OkStatus();
  }

  StreamInfo stream_;
  CodecEntry codec_;
  EntryConfig entry_config_;
  uint32_t timescale_;
  Rational time_base_;
  TimeDelta decode_bias_;
  std::string mime_;
  uint32_t sequence_ = 0;
};

class Mp4FragmentMuxerFactory final : public FragmentMuxerFactory {
 public:
  [[nodiscard]] absl::StatusOr<std::unique_ptr<FragmentMuxer>> Create(
      const FragmentMuxerConfig& config) override {
    const StreamInfo& stream = config.stream;
    const std::optional<CodecEntry> codec = EntryFor(stream);
    if (!codec.has_value()) {
      return absl::UnimplementedError(
          "the codec cannot be carried in fragmented MP4");
    }
    if (stream.type() == StreamType::kText) {
      return absl::UnimplementedError("text tracks do not use a source buffer");
    }
    if (stream.codec_string.empty()) {
      return absl::InvalidArgumentError("the stream has no codec string");
    }
    if (stream.codec_config.empty() && stream.codec != CodecId::kMp3) {
      return absl::InvalidArgumentError(
          "the stream has no codec configuration record");
    }
    if (!config.decode_bias.is_finite()) {
      return absl::InvalidArgumentError("the decode bias must be finite");
    }
    const bool video = stream.type() == StreamType::kVideo;
    if (video !=
        (stream.codec == CodecId::kH264 || stream.codec == CodecId::kHevc ||
         stream.codec == CodecId::kVp9 || stream.codec == CodecId::kAv1)) {
      return absl::InvalidArgumentError(
          "the codec does not match the stream type");
    }
    uint32_t timescale = kMicrosecondTimescale;
    if (stream.time_base.numerator() == 1 &&
        stream.time_base.denominator() > 0 &&
        stream.time_base.denominator() <= std::numeric_limits<int32_t>::max()) {
      timescale = static_cast<uint32_t>(stream.time_base.denominator());
    }
    std::string mime = Mp4MimeType(stream);
    const std::optional<Rational> time_base = Rational::Create(1, timescale);
    if (!time_base.has_value()) {
      return absl::InternalError("the track timescale is not a rational");
    }
    absl::StatusOr<EntryConfig> entry_config = EntryConfigFor(stream);
    if (!entry_config.ok()) {
      return entry_config.status();
    }
    return std::make_unique<Mp4FragmentMuxer>(
        stream, *codec, *std::move(entry_config), timescale, *time_base,
        config.decode_bias, std::move(mime));
  }
};

}

std::string Mp4MimeType(const StreamInfo& stream) {
  std::string mime =
      stream.type() == StreamType::kVideo ? "video/mp4" : "audio/mp4";
  std::string codec = stream.codec_string;
  if (stream.codec == CodecId::kMp3) {
    const std::optional<CodecEntry> entry = EntryFor(stream);
    if (entry.has_value()) {
      codec =
          entry->object_type == kMpeg1AudioObjectType ? "mp4a.6B" : "mp4a.69";
    }
  }
  if (codec.empty()) {
    return mime;
  }
  return mime + "; codecs=\"" + codec + "\"";
}

std::shared_ptr<FragmentMuxerFactory> CreateMp4FragmentMuxerFactory() {
  return std::make_shared<Mp4FragmentMuxerFactory>();
}

}
