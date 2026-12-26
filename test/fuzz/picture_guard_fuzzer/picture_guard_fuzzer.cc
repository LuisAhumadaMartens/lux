#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <span>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "fuzz_target.h"
#include "penumbra/interface/stream_info.h"
#include "umbra/codec/av1.h"
#include "umbra/codec/avc.h"
#include "umbra/codec/hevc.h"
#include "umbra/codec/nal_unit.h"
#include "umbra/codec/picture_guard.h"
#include "umbra/codec/reader_util.h"
#include "umbra/codec/video_geometry.h"

namespace {

using Bytes = umbra::codec::Bytes;
using penumbra::CodecId;

constexpr umbra::codec::PictureLimit kLimit{.max_pixels = 2097152,
                                            .max_dimension = 4096};
constexpr unsigned kModeCount = 8;
constexpr std::uint8_t kH264NalTypeMask = 0x1f;
constexpr std::size_t kMaxNalLengthSize = 4;

void Check(bool condition) {
  if (!condition) {
    std::abort();
  }
}

void CheckError(const absl::Status& status) {
  Check(status.code() == absl::StatusCode::kDataLoss ||
        status.code() == absl::StatusCode::kUnimplemented);
}

bool HoldsStartCode(Bytes unit) {
  for (std::size_t i = 0; i + 2 < unit.size(); ++i) {
    if (unit[i] == 0 && unit[i + 1] == 0 &&
        (unit[i + 2] == 1 || unit[i + 2] == 2)) {
      return true;
    }
  }
  return false;
}

void CheckSize(const absl::StatusOr<umbra::codec::CodedPictureSize>& size) {
  Check(size.ok());
  Check(umbra::codec::WithinPictureLimit(*size, kLimit));
}

void CheckUnit(CodecId codec, Bytes unit) {
  Check(!unit.empty());
  Check(unit.back() != 0);
  Check(!HoldsStartCode(unit));
  if (codec == CodecId::kH264) {
    if ((unit.front() & kH264NalTypeMask) == umbra::codec::kH264SpsNalType) {
      CheckSize(umbra::codec::H264SpsCodedPictureSize(unit));
    }
    return;
  }
  Check(unit.size() >= 2);
  Check((((unit[0] & 1U) << 5U) | (unit[1] >> 3U)) == 0);
  if (((unit[0] >> 1U) & 0x3fU) == umbra::codec::kHevcSpsNalType) {
    CheckSize(umbra::codec::HevcSpsCodedPictureSize(unit));
  }
}

void CheckGuarded(CodecId codec, Bytes guarded) {
  if (guarded.empty()) {
    return;
  }
  const absl::StatusOr<std::vector<Bytes>> units =
      umbra::codec::SplitAnnexB(guarded);
  Check(units.ok());
  for (const Bytes unit : *units) {
    CheckUnit(codec, unit);
  }
  const absl::StatusOr<std::vector<std::uint8_t>> again =
      umbra::codec::GuardNalUnits(codec, guarded, 0, kLimit);
  Check(again.ok());
  Check(std::span<const std::uint8_t>(*again).size() == guarded.size());
  for (std::size_t i = 0; i < guarded.size(); ++i) {
    Check(again->at(i) == guarded[i]);
  }
}

void FuzzNalUnits(CodecId codec, Bytes data, std::size_t nal_length_size) {
  const absl::StatusOr<std::vector<std::uint8_t>> guarded =
      umbra::codec::GuardNalUnits(codec, data, nal_length_size, kLimit);
  if (!guarded.ok()) {
    CheckError(guarded.status());
    return;
  }
  CheckGuarded(codec, *guarded);
}

void FuzzParameterSets(CodecId codec, Bytes data) {
  const absl::StatusOr<umbra::codec::GuardedParameterSets> sets =
      umbra::codec::GuardParameterSets(codec, data, kLimit);
  if (!sets.ok()) {
    CheckError(sets.status());
    return;
  }
  Check(sets->nal_length_size <= kMaxNalLengthSize);
  CheckGuarded(codec, sets->annex_b);
}

void FuzzAv1(Bytes data) {
  const absl::Status status = umbra::codec::CheckAv1PictureLimit(data, kLimit);
  Check(status.ok() || status.code() == absl::StatusCode::kUnimplemented);
  bool every_header_fits = true;
  Bytes rest = data;
  while (const std::optional<umbra::codec::Av1SequenceHeader> header =
             umbra::codec::NextAv1SequenceHeader(rest)) {
    every_header_fits =
        every_header_fits &&
        umbra::codec::WithinPictureLimit({.width = header->max_frame_width,
                                          .height = header->max_frame_height},
                                         kLimit);
  }
  Check(status.ok() == every_header_fits);
}

}

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
  if (size == 0) {
    return 0;
  }
  const Bytes input(data, size);
  const CodecId codec =
      (input.front() & 1U) != 0 ? CodecId::kHevc : CodecId::kH264;
  const unsigned mode = (input.front() >> 1U) % kModeCount;
  const Bytes body = input.subspan(1);
  switch (mode) {
    case 0:
      FuzzNalUnits(codec, body, 0);
      break;
    case 1:
      FuzzNalUnits(codec, body, 1);
      break;
    case 2:
      FuzzNalUnits(codec, body, 2);
      break;
    case 3:
      FuzzNalUnits(codec, body, 3);
      break;
    case 4:
      FuzzNalUnits(codec, body, 4);
      break;
    case 5:
      FuzzParameterSets(codec, body);
      break;
    case 6:
      FuzzAv1(body);
      break;
    default:
      if (!body.empty()) {
        FuzzNalUnits(codec, body.subspan(1), body.front());
      }
      break;
  }
  return 0;
}
