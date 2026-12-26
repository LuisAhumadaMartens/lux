#include "umbra/codec/picture_guard.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "penumbra/interface/stream_info.h"
#include "umbra/base/status.h"
#include "umbra/codec/av1.h"
#include "umbra/codec/avc.h"
#include "umbra/codec/hevc.h"
#include "umbra/codec/nal_unit.h"
#include "umbra/codec/reader_util.h"
#include "umbra/codec/video_geometry.h"

namespace umbra::codec {
namespace {

constexpr std::array<std::uint8_t, 4> kStartCode = {0, 0, 0, 1};
constexpr std::uint8_t kH264NalTypeMask = 0x1f;
constexpr std::size_t kHevcNalHeaderBytes = 2;
constexpr std::size_t kShortStartCodeBytes = 3;

struct GuardOutput {
  std::vector<std::uint8_t> annex_b;
  bool dropped_enhancement_layer = false;
};

bool IsNalCodec(penumbra::CodecId codec) {
  return codec == penumbra::CodecId::kH264 || codec == penumbra::CodecId::kHevc;
}

std::size_t FirstStartCode(Bytes unit) {
  for (std::size_t i = 0; i + 2 < unit.size(); ++i) {
    if (unit[i] == 0 && unit[i + 1] == 0 && unit[i + 2] == 1) {
      return i;
    }
  }
  return unit.size();
}

bool HoldsTruncatingCode(Bytes unit) {
  for (std::size_t i = 0; i + 2 < unit.size(); ++i) {
    if (unit[i] == 0 && unit[i + 1] == 0 && unit[i + 2] == 2) {
      return true;
    }
  }
  return false;
}

bool BeginsWithStartCode(Bytes data) {
  std::size_t zeros = 0;
  while (zeros < data.size() && data[zeros] == 0) {
    ++zeros;
  }
  return zeros >= 2 && zeros < data.size() && data[zeros] == 1;
}

absl::Status CheckPicture(const CodedPictureSize& size,
                          const PictureLimit& limit, std::string_view source) {
  if (WithinPictureLimit(size, limit)) {
    return absl::OkStatus();
  }
  return Unsupported(absl::StrCat(
      "the ", source, " declares a ", size.width, " by ", size.height,
      " picture; the decoder accepts at most ", limit.max_pixels,
      " luma samples and ", limit.max_dimension, " in either dimension"));
}

absl::StatusOr<bool> AdmitH264Unit(Bytes unit, const PictureLimit& limit) {
  if ((unit.front() & kH264NalTypeMask) != kH264SpsNalType) {
    return true;
  }
  LUX_ASSIGN_OR_RETURN(const CodedPictureSize size,
                       H264SpsCodedPictureSize(unit));
  LUX_RETURN_IF_ERROR(CheckPicture(size, limit, "H.264 SPS"));
  return true;
}

absl::StatusOr<bool> AdmitHevcUnit(Bytes unit, const PictureLimit& limit,
                                   GuardOutput& output) {
  if (unit.size() < kHevcNalHeaderBytes) {
    return false;
  }
  const unsigned layer = ((unit[0] & 1U) << 5U) | (unit[1] >> 3U);
  if (layer != 0) {
    output.dropped_enhancement_layer = true;
    return false;
  }
  if (((unit[0] >> 1U) & 0x3fU) != kHevcSpsNalType) {
    return true;
  }
  LUX_ASSIGN_OR_RETURN(const CodedPictureSize size,
                       HevcSpsCodedPictureSize(unit));
  LUX_RETURN_IF_ERROR(CheckPicture(size, limit, "HEVC SPS"));
  return true;
}

absl::Status AppendAdmitted(penumbra::CodecId codec, Bytes unit,
                            const PictureLimit& limit, GuardOutput& output) {
  while (!unit.empty() && unit.back() == 0) {
    unit = unit.first(unit.size() - 1);
  }
  if (unit.empty()) {
    return absl::OkStatus();
  }
  if (HoldsTruncatingCode(unit)) {
    return Corrupt("a NAL unit holds the forbidden bytes 00 00 02");
  }
  LUX_ASSIGN_OR_RETURN(const bool admitted,
                       codec == penumbra::CodecId::kH264
                           ? AdmitH264Unit(unit, limit)
                           : AdmitHevcUnit(unit, limit, output));
  if (admitted) {
    output.annex_b.insert(output.annex_b.end(), kStartCode.begin(),
                          kStartCode.end());
    output.annex_b.insert(output.annex_b.end(), unit.begin(), unit.end());
  }
  return absl::OkStatus();
}

absl::Status AppendEveryUnitIn(penumbra::CodecId codec, Bytes unit,
                               const PictureLimit& limit, GuardOutput& output) {
  while (true) {
    const std::size_t code = FirstStartCode(unit);
    LUX_RETURN_IF_ERROR(AppendAdmitted(codec, unit.first(code), limit, output));
    if (code == unit.size()) {
      return absl::OkStatus();
    }
    unit = unit.subspan(code + kShortStartCodeBytes);
  }
}

absl::StatusOr<std::vector<Bytes>> SplitUnits(Bytes data,
                                              std::size_t nal_length_size) {
  if (nal_length_size == 0) {
    return SplitAnnexB(data);
  }
  absl::StatusOr<std::vector<Bytes>> units =
      SplitLengthPrefixed(data, nal_length_size);
  if (!units.ok() && BeginsWithStartCode(data)) {
    return SplitAnnexB(data);
  }
  if (!units.ok() && units.status().code() != absl::StatusCode::kDataLoss) {
    return Corrupt(units.status().message());
  }
  return units;
}

absl::StatusOr<GuardedParameterSets> GuardAvcC(Bytes record,
                                               const PictureLimit& limit) {
  LUX_ASSIGN_OR_RETURN(const AvcConfig config, ParseAvcC(record));
  GuardOutput output;
  for (const auto* list : {&config.sps, &config.pps}) {
    for (const std::vector<std::uint8_t>& unit : *list) {
      LUX_RETURN_IF_ERROR(
          AppendEveryUnitIn(penumbra::CodecId::kH264, unit, limit, output));
    }
  }
  return GuardedParameterSets{.annex_b = std::move(output.annex_b),
                              .nal_length_size = config.nal_length_size};
}

absl::StatusOr<GuardedParameterSets> GuardHvcC(Bytes record,
                                               const PictureLimit& limit) {
  LUX_ASSIGN_OR_RETURN(const HevcConfig config, ParseHvcC(record));
  GuardOutput output;
  for (const HevcNalArray& array : config.arrays) {
    for (const std::vector<std::uint8_t>& unit : array.units) {
      LUX_RETURN_IF_ERROR(
          AppendEveryUnitIn(penumbra::CodecId::kHevc, unit, limit, output));
    }
  }
  return GuardedParameterSets{.annex_b = std::move(output.annex_b),
                              .nal_length_size = config.nal_length_size};
}

}

bool WithinPictureLimit(const CodedPictureSize& size,
                        const PictureLimit& limit) {
  return size.width >= 1 && size.height >= 1 &&
         size.width <= limit.max_dimension &&
         size.height <= limit.max_dimension &&
         size.width <= limit.max_pixels / size.height;
}

absl::StatusOr<std::vector<std::uint8_t>> GuardNalUnits(
    penumbra::CodecId codec, Bytes data, std::size_t nal_length_size,
    const PictureLimit& limit) {
  if (!IsNalCodec(codec)) {
    return absl::InvalidArgumentError("not an H.264 or HEVC stream");
  }
  LUX_ASSIGN_OR_RETURN(const std::vector<Bytes> units,
                       SplitUnits(data, nal_length_size));
  GuardOutput output;
  output.annex_b.reserve(data.size() + (units.size() * kStartCode.size()));
  for (const Bytes unit : units) {
    LUX_RETURN_IF_ERROR(AppendEveryUnitIn(codec, unit, limit, output));
  }
  if (output.annex_b.empty() && !output.dropped_enhancement_layer) {
    return Corrupt("a sample contains no usable NAL units");
  }
  return std::move(output.annex_b);
}

absl::StatusOr<GuardedParameterSets> GuardParameterSets(
    penumbra::CodecId codec, Bytes codec_config, const PictureLimit& limit) {
  if (!IsNalCodec(codec)) {
    return absl::InvalidArgumentError("not an H.264 or HEVC stream");
  }
  if (codec_config.empty()) {
    return GuardedParameterSets{};
  }
  if (BeginsWithStartCode(codec_config)) {
    GuardedParameterSets sets;
    LUX_ASSIGN_OR_RETURN(sets.annex_b,
                         GuardNalUnits(codec, codec_config, 0, limit));
    return sets;
  }
  return codec == penumbra::CodecId::kH264 ? GuardAvcC(codec_config, limit)
                                           : GuardHvcC(codec_config, limit);
}

absl::Status CheckAv1PictureLimit(Bytes obus, const PictureLimit& limit) {
  while (const std::optional<Av1SequenceHeader> header =
             NextAv1SequenceHeader(obus)) {
    LUX_RETURN_IF_ERROR(CheckPicture(
        {.width = header->max_frame_width, .height = header->max_frame_height},
        limit, "AV1 sequence header"));
  }
  return absl::OkStatus();
}

}
