#include "umbra/pipeline/dash_index_resolver.h"

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/shared_bytes.h"
#include "umbra/demux/mp4_box.h"
#include "umbra/demux/mp4_fragment.h"
#include "umbra/fetch/fetch_types.h"
#include "umbra/manifest/segment.h"
#include "umbra/manifest/segment_index.h"

namespace umbra::pipeline {
namespace {

constexpr std::uint64_t kMaxOffset =
    static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
constexpr std::uint64_t kMaxMicros =
    static_cast<std::uint64_t>(penumbra::internal::kMaxFiniteMicros);

struct ScaledTime {
  std::int64_t micros;
  std::uint64_t remainder;
};

std::optional<ScaledTime> ToMicros(std::uint64_t ticks,
                                   std::uint32_t timescale) {
  const std::uint64_t seconds = ticks / timescale;
  const std::uint64_t scaled_remainder = ticks % timescale * 1'000'000;
  const std::uint64_t fraction = scaled_remainder / timescale;
  if (seconds > (kMaxMicros - fraction) / 1'000'000) {
    return std::nullopt;
  }
  return ScaledTime{
      .micros = static_cast<std::int64_t>((seconds * 1'000'000) + fraction),
      .remainder = scaled_remainder % timescale};
}

std::optional<std::int64_t> PresentationMicros(
    std::uint64_t ticks, std::uint32_t timescale,
    const manifest::IndexLocation& location, const ScaledTime& offset) {
  const auto time = ToMicros(ticks, timescale);
  if (!time.has_value()) {
    return std::nullopt;
  }
  std::int64_t mapped = time->micros - offset.micros;
  if (time->remainder * location.timescale < offset.remainder * timescale) {
    --mapped;
  }
  if (__builtin_add_overflow(mapped, location.period_start.InMicroseconds(),
                             &mapped) ||
      mapped < penumbra::internal::kMinFiniteMicros ||
      mapped > penumbra::internal::kMaxFiniteMicros) {
    return std::nullopt;
  }
  return mapped;
}

absl::StatusOr<std::uint64_t> ValidateInput(
    const manifest::IndexLocation& location, const std::string& url,
    const penumbra::SharedBytes& bytes) {
  using Source = manifest::IndexLocation::Source;
  if (location.source != Source::kDashSegmentBase &&
      location.source != Source::kDashSegmentIndexBox) {
    return absl::UnimplementedError("index location is not DASH SegmentBase");
  }
  if (url.empty()) {
    return absl::InvalidArgumentError("index URL is empty");
  }
  if (!location.period_start.is_finite() || location.timescale == 0) {
    return absl::InvalidArgumentError("invalid DASH timeline mapping");
  }
  if ((location.source == Source::kDashSegmentIndexBox ||
       location.index_range_exact) &&
      !location.byte_range.has_value()) {
    return absl::InvalidArgumentError("DASH index range is missing");
  }
  std::uint64_t base = 0;
  if (location.byte_range.has_value()) {
    const auto& range = *location.byte_range;
    if (range.offset < 0 || range.length <= 0 ||
        range.offset >
            std::numeric_limits<std::int64_t>::max() - range.length ||
        std::cmp_not_equal(range.length, bytes.size())) {
      return absl::InvalidArgumentError("invalid or incomplete index range");
    }
    base = static_cast<std::uint64_t>(range.offset);
  }
  if (bytes.size() > kMaxOffset - base) {
    return absl::InvalidArgumentError("index response offset overflows");
  }
  return base;
}

struct LocatedSidx {
  demux::Sidx sidx;
  std::uint64_t box_end;
  std::optional<manifest::ByteRange> inferred_init;
};

absl::StatusOr<demux::Sidx> ParseSidxBox(
    std::span<const std::uint8_t> remaining, const demux::BoxHeader& header) {
  const auto payload = remaining.subspan(
      header.header_size,
      static_cast<std::size_t>(header.total_size) - header.header_size);
  if (payload.empty() || payload[0] > 1) {
    return absl::UnimplementedError("unsupported sidx version");
  }
  return demux::ParseSidx(payload);
}

absl::StatusOr<LocatedSidx> FindSidx(const manifest::IndexLocation& location,
                                     const penumbra::SharedBytes& bytes,
                                     std::uint64_t base) {
  std::span<const std::uint8_t> remaining = bytes.span();
  std::optional<LocatedSidx> result;
  bool prefix_ftyp = false;
  std::optional<manifest::ByteRange> prefix_init;
  while (!remaining.empty()) {
    const auto header = demux::ParseBoxHeader(remaining);
    if (!header.ok()) {
      return header.status();
    }
    const std::uint64_t total = header->total_size;
    if (total == 0 || total > remaining.size()) {
      return absl::DataLossError("incomplete or unbounded index box");
    }
    if (location.index_range_exact &&
        (header->type != demux::kBoxSidx || total != remaining.size())) {
      return absl::DataLossError("exact index range is not one sidx box");
    }
    const std::uint64_t position = base + bytes.size() - remaining.size();
    if (position == 0 && header->type == demux::kBoxFtyp) {
      prefix_ftyp = true;
    } else if (prefix_ftyp && !prefix_init.has_value() &&
               header->type == demux::kBoxMoov) {
      prefix_init = manifest::ByteRange{
          .offset = 0, .length = static_cast<std::int64_t>(position + total)};
      prefix_ftyp = false;
    } else {
      prefix_ftyp = false;
    }
    if (header->type == demux::kBoxSidx) {
      if (result.has_value()) {
        return absl::UnimplementedError("multiple sidx boxes are unsupported");
      }
      auto parsed = ParseSidxBox(remaining, *header);
      if (!parsed.ok()) {
        return parsed.status();
      }
      result = LocatedSidx{.sidx = std::move(*parsed),
                           .box_end = position + total,
                           .inferred_init = prefix_init};
    }
    remaining = remaining.subspan(static_cast<std::size_t>(total));
  }
  if (!result.has_value()) {
    return absl::DataLossError("no sidx box in index response");
  }
  return std::move(*result);
}

absl::StatusOr<std::shared_ptr<const manifest::SegmentIndex>> BuildIndex(
    const manifest::IndexLocation& location, const std::string& url,
    const LocatedSidx& located) {
  const demux::Sidx& sidx = located.sidx;
  if (sidx.timescale == 0 || sidx.references.empty()) {
    return absl::DataLossError("sidx has no timescale or references");
  }
  if (sidx.first_offset > kMaxOffset - located.box_end) {
    return absl::DataLossError("sidx first offset overflows");
  }
  std::uint64_t offset = located.box_end + sidx.first_offset;
  std::uint64_t ticks = sidx.earliest_presentation_time;
  const auto presentation_offset =
      ToMicros(location.presentation_time_offset, location.timescale);
  if (!presentation_offset.has_value()) {
    return absl::DataLossError("DASH presentation offset overflows");
  }
  auto start =
      PresentationMicros(ticks, sidx.timescale, location, *presentation_offset);
  if (!start.has_value()) {
    return absl::DataLossError("sidx presentation time overflows");
  }
  manifest::ExplicitSegmentIndexParameters parameters;
  parameters.first_sequence_number = 1;
  if (location.init_section.has_value()) {
    parameters.init_sections.push_back(*location.init_section);
  } else if (located.inferred_init.has_value()) {
    parameters.init_sections.push_back(
        manifest::InitSection{.uri = url,
                              .byte_range = located.inferred_init,
                              .key_index = std::nullopt});
  }
  parameters.segments.reserve(sidx.references.size());
  for (const auto& reference : sidx.references) {
    if (reference.hierarchical) {
      return absl::UnimplementedError("hierarchical sidx is unsupported");
    }
    if (reference.size == 0 || reference.duration == 0 ||
        reference.size > kMaxOffset - offset ||
        reference.duration >
            std::numeric_limits<std::uint64_t>::max() - ticks) {
      return absl::DataLossError("invalid sidx reference");
    }
    ticks += reference.duration;
    auto end = PresentationMicros(ticks, sidx.timescale, location,
                                  *presentation_offset);
    std::int64_t duration = 0;
    if (!end.has_value() || *end <= *start ||
        __builtin_sub_overflow(*end, *start, &duration) ||
        duration > penumbra::internal::kMaxFiniteMicros) {
      return absl::DataLossError("sidx duration is unrepresentable");
    }
    manifest::Segment segment;
    segment.sequence_number =
        1 + static_cast<std::int64_t>(parameters.segments.size());
    segment.start = penumbra::MediaTime::FromMicroseconds(*start);
    segment.duration = penumbra::TimeDelta::FromMicroseconds(duration);
    segment.uri = url;
    segment.byte_range = manifest::ByteRange{
        .offset = static_cast<std::int64_t>(offset),
        .length = static_cast<std::int64_t>(reference.size)};
    if (!parameters.init_sections.empty()) {
      segment.init_index = 0;
    }
    parameters.segments.push_back(std::move(segment));
    offset += reference.size;
    start = end;
  }
  auto index = manifest::ExplicitSegmentIndex::Create(std::move(parameters));
  if (!index.ok()) {
    return index.status();
  }
  return std::shared_ptr<const manifest::SegmentIndex>(std::move(*index));
}

class DashIndexResolver final : public fetch::IndexResolver {
 public:
  absl::StatusOr<std::shared_ptr<const manifest::SegmentIndex>> ParseIndex(
      const manifest::IndexLocation& location, const std::string& url,
      const penumbra::SharedBytes& bytes) override {
    const auto base = ValidateInput(location, url, bytes);
    if (!base.ok()) {
      return base.status();
    }
    const auto sidx = FindSidx(location, bytes, *base);
    if (!sidx.ok()) {
      return sidx.status();
    }
    return BuildIndex(location, url, *sidx);
  }
};

}

std::shared_ptr<fetch::IndexResolver> CreateDashIndexResolver() {
  return std::make_shared<DashIndexResolver>();
}

}
