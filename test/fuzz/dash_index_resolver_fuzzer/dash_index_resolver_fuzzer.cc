#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>

#include "penumbra/interface/shared_bytes.h"
#include "umbra/demux/mp4_box.h"
#include "umbra/manifest/segment.h"
#include "umbra/manifest/segment_index.h"
#include "umbra/pipeline/dash_index_resolver.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data,
                                      std::size_t size) {
  if (size >
      static_cast<std::size_t>(std::numeric_limits<std::int64_t>::max())) {
    return 0;
  }
  const std::span<const std::uint8_t> input(data, size);
  const auto resolver = umbra::pipeline::CreateDashIndexResolver();
  umbra::manifest::IndexLocation location;
  location.source = umbra::manifest::IndexLocation::Source::kDashSegmentBase;
  static_cast<void>(resolver->ParseIndex(location,
                                         "https://example.test/video.mp4",
                                         penumbra::SharedBytes::Copy(input)));

  std::size_t offset = 0;
  while (offset < input.size()) {
    const auto remaining = input.subspan(offset);
    const auto header = umbra::demux::ParseBoxHeader(remaining);
    if (!header.ok() || header->total_size == 0 ||
        header->total_size > remaining.size()) {
      break;
    }
    const auto box_size = static_cast<std::size_t>(header->total_size);
    if (header->type == umbra::demux::kBoxSidx) {
      location.source =
          umbra::manifest::IndexLocation::Source::kDashSegmentIndexBox;
      location.byte_range = umbra::manifest::ByteRange{
          .offset = static_cast<std::int64_t>(offset),
          .length = static_cast<std::int64_t>(box_size)};
      location.index_range_exact = true;
      static_cast<void>(resolver->ParseIndex(
          location, "https://example.test/video.mp4",
          penumbra::SharedBytes::Copy(remaining.first(box_size))));
    }
    offset += box_size;
  }
  return 0;
}
