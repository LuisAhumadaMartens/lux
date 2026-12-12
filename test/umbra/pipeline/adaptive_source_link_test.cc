#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/time/time.h"
#include "fake_network.h"
#include "gtest/gtest.h"
#include "ladder_fixture.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/http_transport.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/shared_bytes.h"
#include "umbra/abr/bandwidth_estimator.h"
#include "umbra/base/error_detail.h"
#include "umbra/base/task_runner.h"
#include "umbra/base/test_support/test_task_environment.h"
#include "umbra/base/tick_clock.h"
#include "umbra/fetch/backoff.h"
#include "umbra/pipeline/adaptive_source.h"
#include "umbra/pipeline/cmcd_options.h"
#include "umbra/pipeline/sample_source.h"

namespace umbra::pipeline::test {
namespace {

constexpr std::int64_t kLinkBitsPerSecond = 20'000'000;
constexpr std::int64_t kStartupEstimateBitsPerSecond = 100'000'000;
constexpr std::int64_t kFirstMeasuredStep = 5;
constexpr std::size_t kSingleFragmentBytes = 14558;

class SharedLinkTransport final : public penumbra::HttpTransport {
 public:
  SharedLinkTransport(std::vector<uint8_t> body, std::int64_t bits_per_second,
                      const base::TickClock* clock)
      : body_(std::move(body)),
        bits_per_second_(bits_per_second),
        clock_(clock) {}

  absl::StatusOr<std::unique_ptr<penumbra::HttpRequestHandle>> Start(
      penumbra::HttpRequest request,
      std::shared_ptr<penumbra::HttpTransportCallbacks> callbacks) override {
    const absl::Duration now = clock_->NowTicks().SinceOrigin();
    const absl::Duration begin = std::max(now, link_free_);
    const absl::Duration busy =
        absl::Seconds(static_cast<double>(body_.size()) * 8.0 /
                      static_cast<double>(bits_per_second_));
    penumbra::test::HttpScript script;
    script.request_start = now;
    script.response_start = begin;
    script.completion = begin + busy;
    script.chunks.push_back({.data = penumbra::SharedBytes::Copy(body_),
                             .arrival_time = script.completion});
    link_free_ = script.completion;
    auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
    absl::Status status = transport->SetScript(std::move(script));
    if (!status.ok()) {
      return status;
    }
    transports_.push_back(transport);
    requests_.push_back(request);
    return transport->Start(std::move(request), std::move(callbacks));
  }

  absl::Status Stop() override { return absl::OkStatus(); }

  void Pump() {
    const auto snapshot = transports_;
    for (const auto& transport : snapshot) {
      transport->Pump();
    }
  }

  [[nodiscard]] const std::vector<penumbra::HttpRequest>& Requests() const {
    return requests_;
  }

 private:
  std::vector<uint8_t> body_;
  std::int64_t bits_per_second_;
  const base::TickClock* clock_;
  absl::Duration link_free_ = absl::ZeroDuration();
  std::vector<std::shared_ptr<penumbra::test::FakeHttpTransport>> transports_;
  std::vector<penumbra::HttpRequest> requests_;
};

class DiscardingSink final : public SampleSink {
 public:
  [[nodiscard]] std::optional<penumbra::MediaTime> PlaybackPosition(
      penumbra::SeekTicket ticket) const override {
    return ticket == kTicket ? std::make_optional(penumbra::MediaTime::Zero())
                             : std::nullopt;
  }

  void OnOpened(SourceDescription description) override {
    static_cast<void>(description);
  }
  void OnOpenFailed(base::ErrorDetail detail) override {
    error = std::move(detail);
  }
  void OnDurationChanged(penumbra::MediaTime duration) override {
    static_cast<void>(duration);
  }
  void OnSamples(penumbra::SeekTicket ticket, uint32_t track_id,
                 std::vector<penumbra::EncodedSample> samples) override {
    static_cast<void>(ticket);
    static_cast<void>(track_id);
    static_cast<void>(samples);
  }
  void OnEndOfStream(penumbra::SeekTicket ticket, uint32_t track_id) override {
    static_cast<void>(ticket);
    static_cast<void>(track_id);
  }
  void OnSourceError(base::ErrorDetail detail) override {
    error = std::move(detail);
  }

  static constexpr penumbra::SeekTicket kTicket = 3;

  std::optional<base::ErrorDetail> error;
};

std::optional<std::int64_t> MeasuredThroughputKbps(
    const penumbra::HttpRequest& request) {
  const std::string key = "mtp%3D";
  const std::size_t at = request.url.find(key);
  if (at == std::string::npos) {
    return std::nullopt;
  }
  const std::size_t begin = at + key.size();
  const std::size_t end = request.url.find_first_not_of("0123456789", begin);
  std::int64_t value = 0;
  if (!absl::SimpleAtoi(request.url.substr(begin, end - begin), &value)) {
    return std::nullopt;
  }
  return value;
}

struct LinkRun {
  bool top_first = true;
  std::int64_t bits_per_second = kLinkBitsPerSecond;
  std::vector<uint8_t> body = ReadLadderSegmentFixture();
  std::uint64_t min_sample_bytes = 16384;
  int max_media_requests_per_stream = 1;
};

std::vector<penumbra::HttpRequest> RequestsOf(const LinkRun& run) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config;
  config.presentation = MakeLadderPresentation(run.top_first);
  config.manifest_url = "https://cdn.example/manifest.mpd";
  const auto transport = std::make_shared<SharedLinkTransport>(
      run.body, run.bits_per_second, &environment.clock());
  config.transport = transport;
  const auto runner =
      environment.CreateSequencedTaskRunner(base::TaskPriority::kControl);
  config.runner = runner;
  config.clock = &environment.clock();
  config.jitter = std::make_shared<fetch::SeededJitter>(1);
  config.fetch.max_concurrent_requests = 4;
  config.fetch.max_media_requests = 4;
  config.fetch.max_media_requests_per_stream =
      run.max_media_requests_per_stream;
  config.fetch.link_min_sample_bytes = run.min_sample_bytes;
  config.bandwidth_estimator = abr::CreateBandwidthEstimator(
      {.default_bandwidth_bps = kStartupEstimateBitsPerSecond,
       .fast_half_life_ms = 2000,
       .slow_half_life_ms = 5000,
       .min_sample_bytes = run.min_sample_bytes});
  config.cmcd = CmcdOptions{.enabled = true, .query = true, .content_id = {}};
  auto created = AdaptiveSource::Create(std::move(config));
  EXPECT_TRUE(created.ok()) << created.status();
  if (!created.ok()) {
    return {};
  }
  const std::unique_ptr<AdaptiveSource> source = std::move(*created);
  const auto sink = std::make_shared<DiscardingSink>();
  const auto request = [&] {
    runner->PostTask([&] {
      source->RequestSamples(DiscardingSink::kTicket, 1,
                             std::numeric_limits<std::size_t>::max());
    });
    environment.RunUntilIdle();
  };
  runner->PostTask([&] { source->Open(sink); });
  environment.RunUntilIdle();
  request();
  for (std::int64_t step = 0; step < kFirstMeasuredStep; ++step) {
    transport->Pump();
    environment.RunUntilIdle();
    environment.FastForwardBy(absl::Seconds(1));
    request();
  }
  runner->PostTask([&] { source->Close(); });
  environment.RunUntilIdle();
  EXPECT_FALSE(sink->error.has_value());
  return transport->Requests();
}

std::int64_t LastMeasuredKbps(const LinkRun& run) {
  std::int64_t measured = -1;
  for (const penumbra::HttpRequest& sent : RequestsOf(run)) {
    measured = MeasuredThroughputKbps(sent).value_or(measured);
  }
  return measured;
}

std::vector<std::string> LadderUrls(
    const std::vector<penumbra::HttpRequest>& requests) {
  std::vector<std::string> urls;
  urls.reserve(requests.size());
  for (const penumbra::HttpRequest& request : requests) {
    urls.push_back(request.url);
  }
  return urls;
}

void ExpectWithinTenPercentOfTheLink(std::int64_t measured_kbps) {
  const std::int64_t link_kbps = kLinkBitsPerSecond / 1000;
  EXPECT_GE(measured_kbps, link_kbps * 90 / 100);
  EXPECT_LE(measured_kbps, link_kbps * 110 / 100);
}

TEST(AdaptiveSourceLinkTest, OneRequestPerStreamMeasuresTheLink) {
  ExpectWithinTenPercentOfTheLink(LastMeasuredKbps(LinkRun{}));
}

TEST(AdaptiveSourceLinkTest, OverlappingRequestsStillMeasureTheWholeLink) {
  LinkRun run;
  run.max_media_requests_per_stream = 4;
  ExpectWithinTenPercentOfTheLink(LastMeasuredKbps(run));
}

TEST(AdaptiveSourceLinkTest,
     ASampleBelowTheDefaultMinimumIsEstimatedWhenConfigured) {
  LinkRun run;
  run.body = ReadLadderSegmentFixture();
  run.body.resize(kSingleFragmentBytes);
  ASSERT_LT(run.body.size(), std::size_t{16384});
  run.min_sample_bytes = 1000;
  ExpectWithinTenPercentOfTheLink(LastMeasuredKbps(run));
}

TEST(AdaptiveSourceLinkTest, ADownSwitchAppliesToTheNextSegmentRequest) {
  LinkRun run;
  run.bits_per_second = 2'000'000;
  const std::vector<std::string> renditions =
      LadderRenditions(LadderUrls(RequestsOf(run)));
  ASSERT_GE(renditions.size(), 3U);
  EXPECT_EQ(renditions.front(), "p2160");
  EXPECT_EQ(renditions.at(1), "p360");
  for (const std::string& rendition : renditions) {
    EXPECT_TRUE(rendition == "p2160" || rendition == "p360") << rendition;
  }
  EXPECT_EQ(std::ranges::count(renditions, "p2160"), 1);
}

}
}
