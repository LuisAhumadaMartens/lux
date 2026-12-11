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
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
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

inline constexpr int64_t kLadderSegmentCount = 12;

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
  explicit LadderTransport(std::vector<uint8_t> body)
      : body_(std::move(body)) {}

  absl::StatusOr<std::unique_ptr<penumbra::HttpRequestHandle>> Start(
      penumbra::HttpRequest request,
      std::shared_ptr<penumbra::HttpTransportCallbacks> callbacks) override {
    urls_.push_back(request.url);
    penumbra::test::HttpScript script;
    script.request_start = timeline_end_;
    script.response_start = timeline_end_ + absl::Milliseconds(1);
    script.completion = timeline_end_ + absl::Milliseconds(2);
    script.chunks.push_back({.data = penumbra::SharedBytes::Copy(body_),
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
  std::vector<uint8_t> body_;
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
