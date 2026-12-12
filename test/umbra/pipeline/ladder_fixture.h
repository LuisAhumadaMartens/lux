#ifndef TEST_UMBRA_PIPELINE_LADDER_FIXTURE_H_
#define TEST_UMBRA_PIPELINE_LADDER_FIXTURE_H_

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <ios>
#include <iterator>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/time/time.h"
#include "fake_network.h"
#include "gtest/gtest.h"
#include "penumbra/interface/http_transport.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/shared_bytes.h"
#include "umbra/codec/codec_string.h"
#include "umbra/manifest/ids.h"
#include "umbra/manifest/presentation.h"
#include "umbra/manifest/segment.h"
#include "umbra/manifest/segment_index.h"

namespace umbra::pipeline::test {

inline constexpr int64_t kLadderSegmentCount = 24;

struct LadderStep {
  const char* id;
  std::int32_t width;
  std::int32_t height;
  std::int64_t bandwidth_bps;
};

inline constexpr std::array<LadderStep, 4> kLadder = {
    {{.id = "p360", .width = 640, .height = 360, .bandwidth_bps = 800'000},
     {.id = "p720", .width = 1280, .height = 720, .bandwidth_bps = 2'500'000},
     {.id = "p1080", .width = 1920, .height = 1080, .bandwidth_bps = 5'000'000},
     {.id = "p2160",
      .width = 3840,
      .height = 2160,
      .bandwidth_bps = 12'000'000}}};

inline std::vector<uint8_t> ReadLadderSegmentFixture() {
  std::ifstream input(
      std::string(LUX_ADAPTIVE_FIXTURE_DIR) + "/fragmented_sidx.mp4",
      std::ios::binary);
  return {std::istreambuf_iterator<char>(input),
          std::istreambuf_iterator<char>()};
}

struct LadderBox {
  std::size_t offset;
  std::size_t end;
  std::string type;
};

inline std::uint64_t ReadBigEndian(const std::vector<uint8_t>& bytes,
                                   std::size_t offset, std::size_t width) {
  std::uint64_t value = 0;
  for (std::size_t index = 0; index < width; ++index) {
    value = (value << 8) | bytes.at(offset + index);
  }
  return value;
}

inline void WriteBigEndian(std::vector<uint8_t>& bytes, std::size_t offset,
                           std::size_t width, std::uint64_t value) {
  for (std::size_t index = 0; index < width; ++index) {
    bytes.at(offset + index) =
        static_cast<uint8_t>(value >> (8 * (width - 1 - index)));
  }
}

inline std::vector<LadderBox> LadderBoxes(const std::vector<uint8_t>& bytes,
                                          std::size_t begin, std::size_t end) {
  std::vector<LadderBox> boxes;
  while (begin + 8 <= end) {
    const auto size = static_cast<std::size_t>(ReadBigEndian(bytes, begin, 4));
    if (size < 8 || begin + size > end) {
      break;
    }
    const auto type = std::span(bytes).subspan(begin + 4, 4);
    boxes.push_back({.offset = begin,
                     .end = begin + size,
                     .type = std::string(type.begin(), type.end())});
    begin += size;
  }
  return boxes;
}

inline const LadderBox* FindLadderBox(const std::vector<LadderBox>& boxes,
                                      const std::string& type) {
  const auto found = std::ranges::find(boxes, type, &LadderBox::type);
  return found == boxes.end() ? nullptr : &*found;
}

inline std::map<std::uint64_t, std::uint64_t> LadderTimescales(
    const std::vector<uint8_t>& bytes) {
  std::map<std::uint64_t, std::uint64_t> timescales;
  const auto top = LadderBoxes(bytes, 0, bytes.size());
  const LadderBox* moov = FindLadderBox(top, "moov");
  if (moov == nullptr) {
    return timescales;
  }
  for (const LadderBox& trak :
       LadderBoxes(bytes, moov->offset + 8, moov->end)) {
    if (trak.type != "trak") {
      continue;
    }
    const auto children = LadderBoxes(bytes, trak.offset + 8, trak.end);
    const LadderBox* tkhd = FindLadderBox(children, "tkhd");
    const LadderBox* mdia = FindLadderBox(children, "mdia");
    if (tkhd == nullptr || mdia == nullptr) {
      continue;
    }
    const auto media = LadderBoxes(bytes, mdia->offset + 8, mdia->end);
    const LadderBox* mdhd = FindLadderBox(media, "mdhd");
    if (mdhd != nullptr) {
      timescales[ReadBigEndian(bytes, tkhd->offset + 20, 4)] =
          ReadBigEndian(bytes, mdhd->offset + 20, 4);
    }
  }
  return timescales;
}

inline std::vector<uint8_t> ShiftLadderSegment(std::vector<uint8_t> bytes,
                                               std::int64_t seconds) {
  const auto timescales = LadderTimescales(bytes);
  for (const LadderBox& moof : LadderBoxes(bytes, 0, bytes.size())) {
    if (moof.type != "moof") {
      continue;
    }
    for (const LadderBox& traf :
         LadderBoxes(bytes, moof.offset + 8, moof.end)) {
      if (traf.type != "traf") {
        continue;
      }
      const auto children = LadderBoxes(bytes, traf.offset + 8, traf.end);
      const LadderBox* tfhd = FindLadderBox(children, "tfhd");
      const LadderBox* tfdt = FindLadderBox(children, "tfdt");
      if (tfhd == nullptr || tfdt == nullptr) {
        continue;
      }
      const auto timescale =
          timescales.find(ReadBigEndian(bytes, tfhd->offset + 12, 4));
      if (timescale == timescales.end()) {
        continue;
      }
      const std::size_t width = bytes.at(tfdt->offset + 8) == 1 ? 8 : 4;
      const std::size_t at = tfdt->offset + 12;
      WriteBigEndian(
          bytes, at, width,
          ReadBigEndian(bytes, at, width) +
              (static_cast<std::uint64_t>(seconds) * timescale->second));
    }
  }
  return bytes;
}

inline std::shared_ptr<const manifest::Track> MakeLadderTrack(
    const LadderStep& step, const std::string& codec = {}) {
  manifest::ExplicitSegmentIndexParameters parameters;
  parameters.first_sequence_number = 0;
  for (int64_t sequence = 0; sequence < kLadderSegmentCount; ++sequence) {
    manifest::Segment segment;
    segment.sequence_number = sequence;
    segment.start = penumbra::MediaTime::FromSeconds(sequence * 4);
    segment.duration = penumbra::TimeDelta::FromSeconds(4);
    segment.uri = std::string("https://cdn.example/") + step.id + "/" +
                  std::to_string(sequence) + ".m4s";
    parameters.segments.push_back(std::move(segment));
  }
  auto index = manifest::ExplicitSegmentIndex::Create(std::move(parameters));
  EXPECT_TRUE(index.ok());
  manifest::Track track;
  track.id = manifest::TrackId(step.id);
  track.bandwidth_bps = step.bandwidth_bps;
  manifest::VideoTrackFormat format;
  format.width = step.width;
  format.height = step.height;
  format.frame_rate = penumbra::Rational::Of(30, 1);
  track.format = format;
  if (!codec.empty()) {
    auto parsed = codec::ParseCodecString(codec);
    EXPECT_TRUE(parsed.ok());
    if (parsed.ok()) {
      track.codecs.push_back(*parsed);
    }
  }
  track.segments = manifest::SegmentIndexProvider::Resolved(*index);
  return manifest::Freeze(std::move(track));
}

inline std::shared_ptr<const manifest::Presentation> MakeLadderPresentation(
    bool top_first = false,
    const std::map<std::string, std::string>& codecs = {}) {
  manifest::Presentation presentation;
  presentation.protocol = manifest::Protocol::kDash;
  presentation.type = manifest::PresentationType::kStatic;
  presentation.duration =
      penumbra::TimeDelta::FromSeconds(kLadderSegmentCount * 4);
  manifest::SwitchingSet set;
  set.id = manifest::SwitchingSetId("video");
  set.type = penumbra::StreamType::kVideo;
  for (const LadderStep& step : kLadder) {
    const auto codec = codecs.find(step.id);
    set.tracks.push_back(MakeLadderTrack(
        step, codec == codecs.end() ? "avc1.64001f" : codec->second));
  }
  if (top_first) {
    std::ranges::reverse(set.tracks);
  }
  manifest::Period period;
  period.id = manifest::PeriodId("period");
  period.start = penumbra::MediaTime::Zero();
  period.duration = presentation.duration;
  period.switching_sets.push_back(manifest::Freeze(std::move(set)));
  presentation.periods.push_back(manifest::Freeze(std::move(period)));
  return std::make_shared<const manifest::Presentation>(
      std::move(presentation));
}

class LadderTransport final : public penumbra::HttpTransport {
 public:
  explicit LadderTransport(std::vector<uint8_t> body,
                           std::int64_t seconds_per_segment = 0)
      : body_(std::move(body)), seconds_per_segment_(seconds_per_segment) {}

  absl::StatusOr<std::unique_ptr<penumbra::HttpRequestHandle>> Start(
      penumbra::HttpRequest request,
      std::shared_ptr<penumbra::HttpTransportCallbacks> callbacks) override {
    urls_.push_back(request.url);
    penumbra::test::HttpScript script;
    script.request_start = timeline_end_;
    script.response_start = timeline_end_ + absl::Milliseconds(1);
    script.completion = timeline_end_ + absl::Milliseconds(2);
    script.chunks.push_back(
        {.data = penumbra::SharedBytes::Copy(BodyFor(request.url)),
         .arrival_time = script.completion});
    timeline_end_ = script.completion;
    auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
    absl::Status status = transport->SetScript(std::move(script));
    if (!status.ok()) {
      return status;
    }
    transports_.push_back(transport);
    return transport->Start(std::move(request), std::move(callbacks));
  }

  absl::Status Stop() override { return absl::OkStatus(); }

  void Pump() {
    const auto snapshot = transports_;
    for (const auto& transport : snapshot) {
      transport->Pump();
    }
  }

  [[nodiscard]] const std::vector<std::string>& Urls() const { return urls_; }

 private:
  [[nodiscard]] std::vector<uint8_t> BodyFor(const std::string& url) const {
    if (seconds_per_segment_ == 0) {
      return body_;
    }
    const std::size_t slash = url.rfind('/');
    if (slash == std::string::npos) {
      return body_;
    }
    const auto filename = std::string_view(url).substr(slash + 1);
    std::int64_t sequence = 0;
    if (!absl::SimpleAtoi(filename.substr(0, filename.find('.')), &sequence)) {
      return body_;
    }
    return ShiftLadderSegment(body_, sequence * seconds_per_segment_);
  }

  std::vector<uint8_t> body_;
  std::int64_t seconds_per_segment_;
  std::vector<std::string> urls_;
  absl::Duration timeline_end_ = absl::ZeroDuration();
  std::vector<std::shared_ptr<penumbra::test::FakeHttpTransport>> transports_;
};

inline std::vector<std::string> LadderRenditions(
    const std::vector<std::string>& urls) {
  std::vector<std::string> renditions;
  const std::string prefix = "https://cdn.example/";
  for (const std::string& url : urls) {
    const std::size_t end = url.find('/', prefix.size());
    renditions.push_back(url.substr(prefix.size(), end - prefix.size()));
  }
  return renditions;
}

}

#endif
