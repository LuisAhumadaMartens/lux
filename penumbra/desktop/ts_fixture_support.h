#ifndef PENUMBRA_DESKTOP_TS_FIXTURE_SUPPORT_H_
#define PENUMBRA_DESKTOP_TS_FIXTURE_SUPPORT_H_

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <ios>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "penumbra/desktop/decode_test_util.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/stream_info.h"
#include "test_support.h"
#include "umbra/demux/ts_demuxer.h"

namespace penumbra::desktop::decode_test {

inline constexpr size_t kLadderSegments = 4;
inline constexpr size_t kLadderFramesPerSegment = 50;

inline absl::StatusOr<std::vector<uint8_t>> ReadTsFixture(
    std::string_view name) {
  std::ifstream input(
      std::string(LUX_DEMUX_FIXTURE_DIR) + "/" + std::string(name),
      std::ios::binary);
  if (!input.good()) {
    return absl::NotFoundError(absl::StrCat("missing TS fixture ", name));
  }
  return std::vector<uint8_t>((std::istreambuf_iterator<char>(input)),
                              std::istreambuf_iterator<char>());
}

inline absl::StatusOr<ClipStream> DemuxTsVideo(
    const std::vector<uint8_t>& bytes, CodecId codec) {
  umbra::demux::test::RecordingOutput output;
  umbra::demux::TsDemuxer demuxer(output);
  const auto driven = umbra::demux::test::DriveBytes(demuxer, bytes, 4096);
  if (!driven.status.ok()) {
    return driven.status;
  }
  const auto found = std::ranges::find_if(
      output.streams,
      [codec](const auto& info) { return info.codec == codec; });
  if (found == output.streams.end()) {
    return absl::NotFoundError("TS fixture has no matching video stream");
  }
  ClipStream stream;
  stream.info = *found;
  for (const EncodedSample& sample : output.samples) {
    if (sample.track_id == found->track_id) {
      stream.samples.push_back(sample);
    }
  }
  if (stream.samples.empty()) {
    return absl::NotFoundError("TS fixture has no video samples");
  }
  return stream;
}

inline absl::StatusOr<ClipStream> DemuxTsLadderRung(std::string_view stem) {
  ClipStream rung;
  for (const int segment : {0, 1, 2, 3}) {
    const auto bytes = ReadTsFixture(absl::StrCat(stem, "_", segment, ".ts"));
    if (!bytes.ok()) {
      return bytes.status();
    }
    auto part = DemuxTsVideo(*bytes, CodecId::kH264);
    if (!part.ok()) {
      return part.status();
    }
    if (segment == 0) {
      rung.info = part->info;
    }
    rung.samples.insert(rung.samples.end(), part->samples.begin(),
                        part->samples.end());
  }
  return rung;
}

}

#endif
