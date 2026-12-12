#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#ifdef __EMSCRIPTEN__
#include <emscripten/em_js.h>
#else
#include <thread>
#endif

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "gtest/gtest.h"
#include "penumbra/interface/http_transport.h"
#include "penumbra/interface/port.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra_conformance/conformance.h"
#include "penumbra_conformance/port_harness.h"

namespace penumbra::conformance {
namespace {

#ifdef __EMSCRIPTEN__
EM_ASYNC_JS(void, YieldToBrowser, (), {
  await new Promise(function(resolve) {
    const channel = new MessageChannel();
    channel.port1.onmessage = function() {
      channel.port1.close();
      channel.port2.close();
      resolve();
    };
    channel.port2.postMessage(null);
  });
});
#endif

constexpr std::chrono::seconds kWait{60};
#ifndef __EMSCRIPTEN__
constexpr std::chrono::milliseconds kSlice{5};
#endif
constexpr size_t kAllEvents = static_cast<size_t>(-1);
constexpr size_t kChunkCount = 8;
constexpr size_t kChunkSize = 4096;

enum class TransportEvent { kResponse, kChunk, kComplete, kError };

struct TransportRecord {
  std::vector<TransportEvent> order;
  std::vector<HttpResponseHead> heads;
  std::vector<absl::Duration> arrivals;
  std::string body;
  std::vector<HttpMetrics> completions;
  std::vector<absl::Status> errors;
  size_t after_barrier = 0;

  [[nodiscard]] bool Ended() const {
    return !completions.empty() || !errors.empty();
  }
};

class TransportRecorder final : public HttpTransportCallbacks {
 public:
  absl::Status OnResponse(HttpResponseHead head) override {
    {
      std::scoped_lock const lock(mutex_);
      Note(TransportEvent::kResponse);
      record_.heads.push_back(std::move(head));
    }
    changed_.notify_all();
    return absl::OkStatus();
  }

  absl::Status OnChunk(HttpChunk chunk) override {
    {
      std::scoped_lock const lock(mutex_);
      Note(TransportEvent::kChunk);
      record_.arrivals.push_back(chunk.arrival_time);
      const auto bytes = chunk.data.span();
      record_.body.append(bytes.begin(), bytes.end());
    }
    changed_.notify_all();
    return absl::OkStatus();
  }

  absl::Status OnComplete(HttpMetrics metrics) override {
    {
      std::scoped_lock const lock(mutex_);
      Note(TransportEvent::kComplete);
      record_.completions.push_back(std::move(metrics));
    }
    changed_.notify_all();
    return absl::OkStatus();
  }

  absl::Status OnError(absl::Status error) override {
    {
      std::scoped_lock const lock(mutex_);
      Note(TransportEvent::kError);
      record_.errors.push_back(std::move(error));
    }
    changed_.notify_all();
    return absl::OkStatus();
  }

  void RaiseBarrier() {
    std::scoped_lock const lock(mutex_);
    barrier_ = true;
  }

  [[nodiscard]] TransportRecord Take() const {
    std::scoped_lock const lock(mutex_);
    return record_;
  }

#ifndef __EMSCRIPTEN__
  void WaitForChange(size_t seen) const {
    std::unique_lock lock(mutex_);
    changed_.wait_for(lock, kSlice,
                      [&] { return record_.order.size() != seen; });
  }
#endif

 private:
  void Note(TransportEvent event) {
    record_.order.push_back(event);
    record_.after_barrier += barrier_ ? 1 : 0;
  }

  mutable std::mutex mutex_;
  mutable std::condition_variable changed_;
  TransportRecord record_;
  bool barrier_ = false;
};

HttpFixture BodyFixture(int status = 200) {
  HttpFixture fixture;
  fixture.status = status;
  for (size_t chunk = 0; chunk < kChunkCount; ++chunk) {
    std::string bytes(kChunkSize, '\0');
    for (size_t i = 0; i < bytes.size(); ++i) {
      bytes[i] = static_cast<char>((chunk * 131 + i * 31 + 17) & 0xFF);
    }
    fixture.chunks.push_back(std::move(bytes));
  }
  return fixture;
}

std::string Joined(const HttpFixture& fixture) {
  std::string body;
  for (const std::string& chunk : fixture.chunks) {
    body += chunk;
  }
  return body;
}

HttpRequest RequestFor(std::string url) {
  HttpRequest request;
  request.url = std::move(url);
  return request;
}

std::shared_ptr<HttpTransport> TransportOf(Port& port) {
  auto transport = port.GetHttpTransport();
  return transport.ok() ? *transport : nullptr;
}

bool Drive(PortHarness& harness, bool stepped,
           const TransportRecorder& recorder,
           const std::function<bool(const TransportRecord&)>& done) {
  const auto deadline = std::chrono::steady_clock::now() + kWait;
  while (true) {
    const TransportRecord record = recorder.Take();
    if (done(record)) {
      return true;
    }
    if (harness.StepTransport(1) != 0) {
      continue;
    }
    if (stepped || std::chrono::steady_clock::now() >= deadline) {
      return false;
    }
#ifdef __EMSCRIPTEN__
    YieldToBrowser();
#else
    recorder.WaitForChange(record.order.size());
#endif
  }
}

bool DriveToEnd(PortHarness& harness, bool stepped,
                const TransportRecorder& recorder) {
  return Drive(harness, stepped, recorder,
               [](const TransportRecord& record) { return record.Ended(); });
}

absl::Status StopTransport(HttpTransport& transport) {
  const auto deadline = std::chrono::steady_clock::now() + kWait;
  while (true) {
    absl::Status status = transport.Stop();
    if (status.code() != absl::StatusCode::kUnavailable ||
        std::chrono::steady_clock::now() >= deadline) {
      return status;
    }
#ifdef __EMSCRIPTEN__
    YieldToBrowser();
#else
    std::this_thread::yield();
#endif
  }
}

}

TEST_P(TransportConformance, ProviderReturnsOneSharedTransport) {
  absl::StatusOr<std::shared_ptr<HttpTransport>> first;
  absl::StatusOr<std::shared_ptr<HttpTransport>> second;
  Run([&] {
    first = Harness().UnderTest().GetHttpTransport();
    second = Harness().UnderTest().GetHttpTransport();
  });
  if (!first.ok()) {
    EXPECT_FALSE(Has(Capability::kHttpFixture));
    GTEST_SKIP() << "port has no HTTP transport: " << first.status();
  }
  ASSERT_NE(*first, nullptr);
  ASSERT_TRUE(second.ok()) << second.status();
  EXPECT_EQ(first->get(), second->get());
}

TEST_P(TransportConformance, StartRejectsInvalidRequests) {
  LUX_PORT_REQUIRE(Capability::kHttpFixture);
  std::shared_ptr<HttpTransport> transport;
  Run([&] { transport = TransportOf(Harness().UnderTest()); });
  ASSERT_NE(transport, nullptr);
  const auto url = Harness().ServeHttp(BodyFixture());
  ASSERT_TRUE(url.ok()) << url.status();
  auto recorder = std::make_shared<TransportRecorder>();

  EXPECT_EQ(transport->Start(RequestFor(""), recorder).status().code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(transport->Start(RequestFor(*url), nullptr).status().code(),
            absl::StatusCode::kInvalidArgument);
  HttpRequest no_timeout = RequestFor(*url);
  no_timeout.connect_timeout = absl::ZeroDuration();
  EXPECT_EQ(transport->Start(std::move(no_timeout), recorder).status().code(),
            absl::StatusCode::kInvalidArgument);
  HttpRequest negative_redirects = RequestFor(*url);
  negative_redirects.redirects.max_redirects = -1;
  EXPECT_EQ(
      transport->Start(std::move(negative_redirects), recorder).status().code(),
      absl::StatusCode::kInvalidArgument);
  HttpRequest get_with_body = RequestFor(*url);
  get_with_body.body = SharedBytes::Adopt({1, 2, 3});
  EXPECT_EQ(
      transport->Start(std::move(get_with_body), recorder).status().code(),
      absl::StatusCode::kInvalidArgument);

  EXPECT_EQ(Harness().StepTransport(kAllEvents), 0U);
  ASSERT_TRUE(StopTransport(*transport).ok());
  EXPECT_TRUE(recorder->Take().order.empty());
}

TEST_P(TransportConformance, HeadPrecedesTheBodyAndOneCompletionEndsIt) {
  LUX_PORT_REQUIRE(Capability::kHttpFixture);
  std::shared_ptr<HttpTransport> transport;
  Run([&] { transport = TransportOf(Harness().UnderTest()); });
  ASSERT_NE(transport, nullptr);
  const HttpFixture fixture = BodyFixture();
  const auto url = Harness().ServeHttp(fixture);
  ASSERT_TRUE(url.ok()) << url.status();
  auto recorder = std::make_shared<TransportRecorder>();
  auto handle = transport->Start(RequestFor(*url), recorder);
  ASSERT_TRUE(handle.ok()) << handle.status();
  ASSERT_NE(*handle, nullptr);
  ASSERT_TRUE(
      DriveToEnd(Harness(), Has(Capability::kTransportStep), *recorder));

  const TransportRecord record = recorder->Take();
  ASSERT_TRUE(record.errors.empty()) << record.errors.front();
  ASSERT_EQ(record.heads.size(), 1U);
  ASSERT_EQ(record.completions.size(), 1U);
  ASSERT_GE(record.order.size(), 3U);
  EXPECT_EQ(record.order.front(), TransportEvent::kResponse);
  EXPECT_EQ(record.order.back(), TransportEvent::kComplete);
  for (size_t i = 1; i + 1 < record.order.size(); ++i) {
    EXPECT_EQ(record.order[i], TransportEvent::kChunk) << "event " << i;
  }
  EXPECT_EQ(record.heads.front().status, 200);
  EXPECT_FALSE(record.heads.front().final_url.empty());
  EXPECT_EQ(record.body, Joined(fixture));
  const HttpMetrics& metrics = record.completions.front();
  EXPECT_EQ(metrics.status, 200);
  EXPECT_EQ(metrics.body_bytes, record.body.size());
  EXPECT_EQ(metrics.final_url, record.heads.front().final_url);
  const HttpProtocol head_protocol = record.heads.front().protocol;
  if (!Has(Capability::kCoarseHttpTiming) ||
      head_protocol != HttpProtocol::kUnknown) {
    EXPECT_EQ(metrics.protocol, head_protocol);
  }
  if (Has(Capability::kTransportStep)) {
    EXPECT_EQ(record.arrivals.size(), fixture.chunks.size());
  }
  ASSERT_TRUE(StopTransport(*transport).ok());
}

TEST_P(TransportConformance, SteppedTransportsDeliverNothingUntilDriven) {
  LUX_PORT_REQUIRE(Capability::kHttpFixture);
  LUX_PORT_REQUIRE(Capability::kTransportStep);
  std::shared_ptr<HttpTransport> transport;
  Run([&] { transport = TransportOf(Harness().UnderTest()); });
  ASSERT_NE(transport, nullptr);
  const auto url = Harness().ServeHttp(BodyFixture());
  ASSERT_TRUE(url.ok()) << url.status();
  auto recorder = std::make_shared<TransportRecorder>();
  auto handle = transport->Start(RequestFor(*url), recorder);
  ASSERT_TRUE(handle.ok()) << handle.status();
  EXPECT_TRUE(recorder->Take().order.empty());
  EXPECT_EQ(Harness().StepTransport(1), 1U);
  EXPECT_EQ(recorder->Take().order.size(), 1U);
  ASSERT_TRUE(StopTransport(*transport).ok());
}

TEST_P(TransportConformance, ArrivalTimesNeverDecrease) {
  LUX_PORT_REQUIRE(Capability::kHttpFixture);
  std::shared_ptr<HttpTransport> transport;
  Run([&] { transport = TransportOf(Harness().UnderTest()); });
  ASSERT_NE(transport, nullptr);
  const auto url = Harness().ServeHttp(BodyFixture());
  ASSERT_TRUE(url.ok()) << url.status();
  auto recorder = std::make_shared<TransportRecorder>();
  auto handle = transport->Start(RequestFor(*url), recorder);
  ASSERT_TRUE(handle.ok()) << handle.status();
  ASSERT_TRUE(
      DriveToEnd(Harness(), Has(Capability::kTransportStep), *recorder));

  const TransportRecord record = recorder->Take();
  ASSERT_EQ(record.completions.size(), 1U);
  ASSERT_FALSE(record.arrivals.empty());
  for (size_t i = 1; i < record.arrivals.size(); ++i) {
    EXPECT_GE(record.arrivals[i], record.arrivals[i - 1]) << "chunk " << i;
  }
  const HttpMetrics& metrics = record.completions.front();
  EXPECT_LE(metrics.request_start, metrics.response_start);
  EXPECT_LE(metrics.response_start, record.arrivals.front());
  EXPECT_LE(record.arrivals.back(), metrics.completion);
  if (metrics.network_interval.has_value()) {
    EXPECT_LE(metrics.request_start, metrics.network_interval->start);
    EXPECT_LE(metrics.network_interval->start, metrics.network_interval->end);
    EXPECT_LE(metrics.network_interval->end, metrics.completion);
  }
  for (const std::optional<absl::Duration>& phase :
       {metrics.dns, metrics.connect, metrics.tls}) {
    if (phase.has_value()) {
      EXPECT_GE(*phase, absl::ZeroDuration());
    }
  }
  ASSERT_TRUE(StopTransport(*transport).ok());
}

TEST_P(TransportConformance, MetricsDeclareTheTimingPrecision) {
  LUX_PORT_REQUIRE(Capability::kHttpFixture);
  std::shared_ptr<HttpTransport> transport;
  Run([&] { transport = TransportOf(Harness().UnderTest()); });
  ASSERT_NE(transport, nullptr);
  const auto url = Harness().ServeHttp(BodyFixture());
  ASSERT_TRUE(url.ok()) << url.status();
  auto recorder = std::make_shared<TransportRecorder>();
  auto handle = transport->Start(RequestFor(*url), recorder);
  ASSERT_TRUE(handle.ok()) << handle.status();
  ASSERT_TRUE(
      DriveToEnd(Harness(), Has(Capability::kTransportStep), *recorder));

  const TransportRecord record = recorder->Take();
  ASSERT_EQ(record.completions.size(), 1U);
  EXPECT_EQ(record.completions.front().coarse_timing,
            Has(Capability::kCoarseHttpTiming));
  ASSERT_TRUE(StopTransport(*transport).ok());
}

TEST_P(TransportConformance, AnHttpErrorStatusIsAResponse) {
  LUX_PORT_REQUIRE(Capability::kHttpFixture);
  std::shared_ptr<HttpTransport> transport;
  Run([&] { transport = TransportOf(Harness().UnderTest()); });
  ASSERT_NE(transport, nullptr);
  const HttpFixture fixture = BodyFixture(404);
  const auto url = Harness().ServeHttp(fixture);
  ASSERT_TRUE(url.ok()) << url.status();
  auto recorder = std::make_shared<TransportRecorder>();
  auto handle = transport->Start(RequestFor(*url), recorder);
  ASSERT_TRUE(handle.ok()) << handle.status();
  ASSERT_TRUE(
      DriveToEnd(Harness(), Has(Capability::kTransportStep), *recorder));

  const TransportRecord record = recorder->Take();
  EXPECT_TRUE(record.errors.empty());
  ASSERT_EQ(record.heads.size(), 1U);
  EXPECT_EQ(record.heads.front().status, 404);
  ASSERT_EQ(record.completions.size(), 1U);
  EXPECT_EQ(record.completions.front().status, 404);
  EXPECT_EQ(record.body, Joined(fixture));
  ASSERT_TRUE(StopTransport(*transport).ok());
}

TEST_P(TransportConformance, ATransportFailureEndsWithOneError) {
  LUX_PORT_REQUIRE(Capability::kHttpFixture);
  std::shared_ptr<HttpTransport> transport;
  Run([&] { transport = TransportOf(Harness().UnderTest()); });
  ASSERT_NE(transport, nullptr);
  HttpFixture fixture;
  fixture.unreachable = true;
  const auto url = Harness().ServeHttp(fixture);
  ASSERT_TRUE(url.ok()) << url.status();
  auto recorder = std::make_shared<TransportRecorder>();
  auto handle = transport->Start(RequestFor(*url), recorder);
  ASSERT_TRUE(handle.ok()) << handle.status();
  ASSERT_TRUE(
      DriveToEnd(Harness(), Has(Capability::kTransportStep), *recorder));

  const TransportRecord record = recorder->Take();
  ASSERT_EQ(record.errors.size(), 1U);
  EXPECT_FALSE(record.errors.front().ok());
  EXPECT_TRUE(record.heads.empty());
  EXPECT_TRUE(record.completions.empty());
  EXPECT_EQ(record.order.back(), TransportEvent::kError);
  ASSERT_TRUE(StopTransport(*transport).ok());
}

TEST_P(TransportConformance, ConcurrentRequestsCompleteIndependently) {
  LUX_PORT_REQUIRE(Capability::kHttpFixture);
  std::shared_ptr<HttpTransport> transport;
  Run([&] { transport = TransportOf(Harness().UnderTest()); });
  ASSERT_NE(transport, nullptr);
  const HttpFixture fixture = BodyFixture();
  const auto url = Harness().ServeHttp(fixture);
  ASSERT_TRUE(url.ok()) << url.status();
  auto first = std::make_shared<TransportRecorder>();
  auto second = std::make_shared<TransportRecorder>();
  auto first_handle = transport->Start(RequestFor(*url), first);
  auto second_handle = transport->Start(RequestFor(*url), second);
  ASSERT_TRUE(first_handle.ok()) << first_handle.status();
  ASSERT_TRUE(second_handle.ok()) << second_handle.status();
  const bool stepped = Has(Capability::kTransportStep);
  ASSERT_TRUE(Drive(Harness(), stepped, *first, [&](const TransportRecord& a) {
    return a.Ended() && second->Take().Ended();
  }));

  for (const auto& recorder : {first, second}) {
    const TransportRecord record = recorder->Take();
    EXPECT_TRUE(record.errors.empty());
    EXPECT_EQ(record.completions.size(), 1U);
    EXPECT_EQ(record.body, Joined(fixture));
  }
  ASSERT_TRUE(StopTransport(*transport).ok());
}

TEST_P(TransportConformance, CancelIsIdempotentAndEndsPauseAndResume) {
  LUX_PORT_REQUIRE(Capability::kHttpFixture);
  std::shared_ptr<HttpTransport> transport;
  Run([&] { transport = TransportOf(Harness().UnderTest()); });
  ASSERT_NE(transport, nullptr);
  const auto url = Harness().ServeHttp(BodyFixture());
  ASSERT_TRUE(url.ok()) << url.status();
  auto recorder = std::make_shared<TransportRecorder>();
  auto handle = transport->Start(RequestFor(*url), recorder);
  ASSERT_TRUE(handle.ok()) << handle.status();

  (*handle)->Cancel();
  (*handle)->Cancel();
  EXPECT_EQ((*handle)->Pause().code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ((*handle)->Resume().code(), absl::StatusCode::kFailedPrecondition);
  if (Has(Capability::kTransportStep)) {
    EXPECT_EQ(Harness().StepTransport(kAllEvents), 0U);
    EXPECT_TRUE(recorder->Take().order.empty());
  }
  ASSERT_TRUE(StopTransport(*transport).ok());
  recorder->RaiseBarrier();
  Harness().StepTransport(kAllEvents);
  EXPECT_EQ(recorder->Take().after_barrier, 0U);
}

TEST_P(TransportConformance, DestroyingTheHandleCancelsTheRequest) {
  LUX_PORT_REQUIRE(Capability::kHttpFixture);
  LUX_PORT_REQUIRE(Capability::kTransportStep);
  std::shared_ptr<HttpTransport> transport;
  Run([&] { transport = TransportOf(Harness().UnderTest()); });
  ASSERT_NE(transport, nullptr);
  const auto url = Harness().ServeHttp(BodyFixture());
  ASSERT_TRUE(url.ok()) << url.status();
  auto recorder = std::make_shared<TransportRecorder>();
  auto handle = transport->Start(RequestFor(*url), recorder);
  ASSERT_TRUE(handle.ok()) << handle.status();
  EXPECT_EQ(Harness().StepTransport(1), 1U);
  handle->reset();
  EXPECT_EQ(Harness().StepTransport(kAllEvents), 0U);
  EXPECT_EQ(recorder->Take().order.size(), 1U);
  ASSERT_TRUE(StopTransport(*transport).ok());
}

TEST_P(TransportConformance, PauseHoldsTheBodyAndResumeDeliversItIntact) {
  LUX_PORT_REQUIRE(Capability::kHttpFixture);
  std::shared_ptr<HttpTransport> transport;
  Run([&] { transport = TransportOf(Harness().UnderTest()); });
  ASSERT_NE(transport, nullptr);
  const HttpFixture fixture = BodyFixture();
  const auto url = Harness().ServeHttp(fixture);
  ASSERT_TRUE(url.ok()) << url.status();
  auto recorder = std::make_shared<TransportRecorder>();
  auto handle = transport->Start(RequestFor(*url), recorder);
  ASSERT_TRUE(handle.ok()) << handle.status();
  const bool stepped = Has(Capability::kTransportStep);

  ASSERT_TRUE((*handle)->Pause().ok());
  if (stepped) {
    EXPECT_EQ(Harness().StepTransport(kAllEvents), 0U);
    EXPECT_TRUE(recorder->Take().order.empty());
  }
  ASSERT_TRUE((*handle)->Resume().ok());
  if (stepped) {
    EXPECT_EQ(Harness().StepTransport(2), 2U);
    ASSERT_TRUE((*handle)->Pause().ok());
    EXPECT_EQ(Harness().StepTransport(kAllEvents), 0U);
    EXPECT_EQ(recorder->Take().order.size(), 2U);
    ASSERT_TRUE((*handle)->Resume().ok());
  }
  ASSERT_TRUE(DriveToEnd(Harness(), stepped, *recorder));

  const TransportRecord record = recorder->Take();
  EXPECT_TRUE(record.errors.empty());
  EXPECT_EQ(record.heads.size(), 1U);
  EXPECT_EQ(record.completions.size(), 1U);
  EXPECT_EQ(record.body, Joined(fixture));
  ASSERT_TRUE(StopTransport(*transport).ok());
}

TEST_P(TransportConformance, AFinishedRequestRejectsPauseAndResume) {
  LUX_PORT_REQUIRE(Capability::kHttpFixture);
  std::shared_ptr<HttpTransport> transport;
  Run([&] { transport = TransportOf(Harness().UnderTest()); });
  ASSERT_NE(transport, nullptr);
  const auto url = Harness().ServeHttp(BodyFixture());
  ASSERT_TRUE(url.ok()) << url.status();
  auto recorder = std::make_shared<TransportRecorder>();
  auto handle = transport->Start(RequestFor(*url), recorder);
  ASSERT_TRUE(handle.ok()) << handle.status();
  ASSERT_TRUE(
      DriveToEnd(Harness(), Has(Capability::kTransportStep), *recorder));

  EXPECT_EQ((*handle)->Pause().code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ((*handle)->Resume().code(), absl::StatusCode::kFailedPrecondition);
  (*handle)->Cancel();
  EXPECT_EQ(recorder->Take().completions.size(), 1U);
  ASSERT_TRUE(StopTransport(*transport).ok());
}

TEST_P(TransportConformance, StopIsTheCallbackBarrier) {
  LUX_PORT_REQUIRE(Capability::kHttpFixture);
  std::shared_ptr<HttpTransport> transport;
  Run([&] { transport = TransportOf(Harness().UnderTest()); });
  ASSERT_NE(transport, nullptr);
  const auto url = Harness().ServeHttp(BodyFixture());
  ASSERT_TRUE(url.ok()) << url.status();
  auto recorder = std::make_shared<TransportRecorder>();
  auto handle = transport->Start(RequestFor(*url), recorder);
  ASSERT_TRUE(handle.ok()) << handle.status();
  if (Has(Capability::kTransportStep)) {
    EXPECT_EQ(Harness().StepTransport(1), 1U);
  }

  ASSERT_TRUE(StopTransport(*transport).ok());
  recorder->RaiseBarrier();
  Harness().StepTransport(kAllEvents);
  EXPECT_TRUE(transport->Stop().ok());
  auto late = std::make_shared<TransportRecorder>();
  EXPECT_EQ(transport->Start(RequestFor(*url), late).status().code(),
            absl::StatusCode::kFailedPrecondition);
  Harness().StepTransport(kAllEvents);
  handle->reset();
  EXPECT_EQ(recorder->Take().after_barrier, 0U);
  EXPECT_TRUE(late->Take().order.empty());
}

}
