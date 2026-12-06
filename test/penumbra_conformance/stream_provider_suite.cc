#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "gtest/gtest.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/interface/stream_provider.h"
#include "penumbra_conformance/conformance.h"
#include "penumbra_conformance/port_harness.h"
#include "umbra/source/scheme_registry.h"

namespace penumbra::conformance {
namespace {

void ExpectCatalogueRegisters(const StreamProviderCatalogue& catalogue) {
  umbra::source::SchemeRegistry registry;
  for (const auto& provider : catalogue.ByteStreamProviders()) {
    ASSERT_NE(provider, nullptr);
    const auto status = registry.RegisterByteStream(provider);
    ASSERT_TRUE(status.ok()) << status;
    for (const auto& scheme : provider->Schemes()) {
      const auto* entry = registry.Find(scheme);
      ASSERT_NE(entry, nullptr) << scheme;
      EXPECT_EQ(entry->kind, umbra::source::ProviderKind::kByteStream);
      EXPECT_EQ(entry->byte_stream, provider);
    }
  }
  for (const auto& provider : catalogue.ElementaryStreamProviders()) {
    ASSERT_NE(provider, nullptr);
    const auto status = registry.RegisterElementaryStream(provider);
    ASSERT_TRUE(status.ok()) << status;
    for (const auto& scheme : provider->Schemes()) {
      const auto* entry = registry.Find(scheme);
      ASSERT_NE(entry, nullptr) << scheme;
      EXPECT_EQ(entry->kind, umbra::source::ProviderKind::kElementaryStream);
      EXPECT_EQ(entry->elementary_stream, provider);
    }
  }
}

class CountingCatalogue final : public StreamProviderCatalogue {
 public:
  [[nodiscard]] std::vector<std::shared_ptr<ByteStreamProvider>>
  ByteStreamProviders() const override {
    ++byte_calls;
    return {};
  }
  [[nodiscard]] std::vector<std::shared_ptr<ElementaryStreamProvider>>
  ElementaryStreamProviders() const override {
    ++elementary_calls;
    return {};
  }

  mutable int byte_calls = 0;
  mutable int elementary_calls = 0;
};

TEST(StreamProviderCatalogueTest, ReadsEachProviderListOnce) {
  const CountingCatalogue catalogue;
  ExpectCatalogueRegisters(catalogue);
  EXPECT_EQ(catalogue.byte_calls, 1);
  EXPECT_EQ(catalogue.elementary_calls, 1);
}

enum class ByteEvent { kOpen, kData, kEnd, kError };

struct ByteRecord {
  std::vector<ByteEvent> events;
  std::optional<ByteStreamInfo> info;
  std::vector<uint8_t> bytes;
  std::vector<absl::Duration> arrivals;
  std::optional<absl::Status> error;
};

class ByteRecorder final : public ByteStreamCallbacks {
 public:
  absl::Status OnOpen(ByteStreamInfo info) override {
    {
      std::scoped_lock const lock(mutex_);
      record_.events.push_back(ByteEvent::kOpen);
      record_.info = std::move(info);
    }
    changed_.notify_all();
    return absl::OkStatus();
  }

  absl::Status OnData(ByteStreamChunk chunk) override {
    {
      std::scoped_lock const lock(mutex_);
      record_.events.push_back(ByteEvent::kData);
      const auto bytes = chunk.data.span();
      record_.bytes.insert(record_.bytes.end(), bytes.begin(), bytes.end());
      record_.arrivals.push_back(chunk.arrival_time);
    }
    changed_.notify_all();
    return absl::OkStatus();
  }

  absl::Status OnEnd() override {
    {
      std::scoped_lock const lock(mutex_);
      record_.events.push_back(ByteEvent::kEnd);
    }
    changed_.notify_all();
    return absl::OkStatus();
  }

  absl::Status OnError(absl::Status error) override {
    {
      std::scoped_lock const lock(mutex_);
      record_.events.push_back(ByteEvent::kError);
      record_.error = std::move(error);
    }
    changed_.notify_all();
    return absl::OkStatus();
  }

  ByteRecord Snapshot() const {
    std::scoped_lock const lock(mutex_);
    return record_;
  }

  bool WaitForChange(size_t count,
                     std::chrono::steady_clock::time_point deadline) {
    std::unique_lock lock(mutex_);
    return changed_.wait_until(lock, deadline,
                               [&] { return record_.events.size() != count; });
  }

 private:
  mutable std::mutex mutex_;
  std::condition_variable changed_;
  ByteRecord record_;
};

bool WaitForByteTerminal(ByteRecorder& recorder, PortHarness& harness,
                         bool stepped) {
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(60);
  while (true) {
    const ByteRecord record = recorder.Snapshot();
    if (!record.events.empty() && (record.events.back() == ByteEvent::kEnd ||
                                   record.events.back() == ByteEvent::kError)) {
      return true;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      return false;
    }
    if (harness.StepByteStream(1) != 0) {
      continue;
    }
    if (stepped || !recorder.WaitForChange(record.events.size(), deadline)) {
      return false;
    }
  }
}

enum class ElementaryEvent { kStreams, kSample, kEnd, kError };

struct ElementaryRecord {
  std::vector<ElementaryEvent> events;
  std::vector<std::vector<StreamInfo>> stream_lists;
  std::vector<EncodedSample> samples;
  std::vector<absl::Duration> arrival_times;
  std::optional<absl::Status> error;
};

class ElementaryRecorder final : public ElementaryStreamCallbacks {
 public:
  absl::Status OnStreams(std::vector<StreamInfo> streams) override {
    {
      std::scoped_lock const lock(mutex_);
      record_.events.push_back(ElementaryEvent::kStreams);
      record_.stream_lists.push_back(std::move(streams));
    }
    changed_.notify_all();
    return absl::OkStatus();
  }

  absl::Status OnSample(EncodedSample sample,
                        absl::Duration arrival_time) override {
    {
      std::scoped_lock const lock(mutex_);
      record_.events.push_back(ElementaryEvent::kSample);
      record_.samples.push_back(std::move(sample));
      record_.arrival_times.push_back(arrival_time);
    }
    changed_.notify_all();
    return absl::OkStatus();
  }

  absl::Status OnEnd() override {
    {
      std::scoped_lock const lock(mutex_);
      record_.events.push_back(ElementaryEvent::kEnd);
    }
    changed_.notify_all();
    return absl::OkStatus();
  }

  absl::Status OnError(absl::Status error) override {
    {
      std::scoped_lock const lock(mutex_);
      record_.events.push_back(ElementaryEvent::kError);
      record_.error = std::move(error);
    }
    changed_.notify_all();
    return absl::OkStatus();
  }

  ElementaryRecord Snapshot() const {
    std::scoped_lock const lock(mutex_);
    return record_;
  }

  bool WaitForChange(size_t count,
                     std::chrono::steady_clock::time_point deadline) {
    std::unique_lock lock(mutex_);
    return changed_.wait_until(lock, deadline,
                               [&] { return record_.events.size() != count; });
  }

 private:
  mutable std::mutex mutex_;
  std::condition_variable changed_;
  ElementaryRecord record_;
};

bool WaitForElementaryTerminal(ElementaryRecorder& recorder,
                               PortHarness& harness, bool stepped) {
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(60);
  while (true) {
    const ElementaryRecord record = recorder.Snapshot();
    if (std::ranges::find(record.events, ElementaryEvent::kEnd) !=
            record.events.end() ||
        std::ranges::find(record.events, ElementaryEvent::kError) !=
            record.events.end()) {
      return true;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      return false;
    }
    if (stepped) {
      if (harness.StepElementaryStream(1) == 0) {
        return false;
      }
    } else if (!recorder.WaitForChange(record.events.size(), deadline)) {
      return false;
    }
  }
}

std::vector<uint8_t> BytesOf(const SharedBytes& bytes) {
  const auto span = bytes.span();
  return {span.begin(), span.end()};
}

}

TEST_P(StreamProviderConformance, CatalogueRegistersWithTheSchemeRegistry) {
  Run([&] { ExpectCatalogueRegisters(Harness().UnderTest()); });
}

TEST_P(StreamProviderConformance, ByteStreamDeliversFixtureInOrder) {
  LUX_PORT_REQUIRE(Capability::kByteStreamFixture);
  absl::StatusOr<ByteStreamFixture> fixture;
  umbra::source::SchemeRegistry registry;
  absl::Status registration;
  Run([&] {
    fixture = Harness().LoadByteStreamFixture();
    registration = registry.RegisterFrom(Harness().UnderTest());
  });
  ASSERT_TRUE(fixture.ok()) << fixture.status();
  ASSERT_FALSE(fixture->bytes.empty());
  ASSERT_TRUE(registration.ok()) << registration;
  const size_t colon = fixture->url.find(':');
  ASSERT_NE(colon, std::string::npos);
  const auto* entry = registry.Find(fixture->url.substr(0, colon));
  ASSERT_NE(entry, nullptr);
  ASSERT_EQ(entry->kind, umbra::source::ProviderKind::kByteStream);
  ASSERT_NE(entry->byte_stream, nullptr);

  auto recorder = std::make_shared<ByteRecorder>();
  absl::StatusOr<std::unique_ptr<ByteStream>> stream;
  Run([&] {
    ByteStreamRequest request;
    request.url = fixture->url;
    stream = entry->byte_stream->Open(std::move(request), recorder);
  });
  ASSERT_TRUE(stream.ok()) << stream.status();
  ASSERT_NE(*stream, nullptr);
  const bool ended = WaitForByteTerminal(*recorder, Harness(),
                                         Has(Capability::kByteStreamStep));
  Run([&] { stream->reset(); });
  ASSERT_TRUE(ended) << "byte stream did not reach a terminal callback";
  const ByteRecord record = recorder->Snapshot();
  ASSERT_GE(record.events.size(), 3U);
  EXPECT_EQ(record.events.front(), ByteEvent::kOpen);
  EXPECT_EQ(record.events.back(), ByteEvent::kEnd);
  for (size_t i = 1; i + 1 < record.events.size(); ++i) {
    EXPECT_EQ(record.events[i], ByteEvent::kData);
  }
  ASSERT_TRUE(record.info.has_value());
  EXPECT_EQ(record.info->seekable, fixture->seekable);
  EXPECT_EQ(record.info->size, fixture->bytes.size());
  EXPECT_EQ(record.info->final_url, fixture->url);
  EXPECT_EQ(record.bytes, fixture->bytes);
  EXPECT_FALSE(record.error.has_value());
  for (size_t i = 1; i < record.arrivals.size(); ++i) {
    EXPECT_LE(record.arrivals[i - 1], record.arrivals[i]);
  }
}

TEST_P(StreamProviderConformance, ByteStreamPauseAndResumePreserveDelivery) {
  LUX_PORT_REQUIRE(Capability::kByteStreamFixture);
  LUX_PORT_REQUIRE(Capability::kByteStreamStep);
  absl::StatusOr<ByteStreamFixture> fixture;
  umbra::source::SchemeRegistry registry;
  absl::Status registration;
  Run([&] {
    fixture = Harness().LoadByteStreamFixture();
    registration = registry.RegisterFrom(Harness().UnderTest());
  });
  ASSERT_TRUE(fixture.ok()) << fixture.status();
  ASSERT_FALSE(fixture->bytes.empty());
  ASSERT_TRUE(registration.ok()) << registration;
  const size_t colon = fixture->url.find(':');
  ASSERT_NE(colon, std::string::npos);
  const auto* entry = registry.Find(fixture->url.substr(0, colon));
  ASSERT_NE(entry, nullptr);
  ASSERT_EQ(entry->kind, umbra::source::ProviderKind::kByteStream);
  ASSERT_NE(entry->byte_stream, nullptr);

  auto recorder = std::make_shared<ByteRecorder>();
  absl::StatusOr<std::unique_ptr<ByteStream>> stream;
  Run([&] {
    ByteStreamRequest request;
    request.url = fixture->url;
    stream = entry->byte_stream->Open(std::move(request), recorder);
  });
  ASSERT_TRUE(stream.ok()) << stream.status();
  ASSERT_NE(*stream, nullptr);
  ASSERT_EQ(Harness().StepByteStream(1), 1U);
  ASSERT_EQ(recorder->Snapshot().events,
            std::vector<ByteEvent>{ByteEvent::kOpen});
  absl::Status status;
  Run([&] { status = (*stream)->Pause(); });
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(Harness().StepByteStream(10), 0U);
  EXPECT_EQ(recorder->Snapshot().events.size(), 1U);
  Run([&] { status = (*stream)->Resume(); });
  ASSERT_TRUE(status.ok()) << status;
  ASSERT_TRUE(WaitForByteTerminal(*recorder, Harness(), true));
  const ByteRecord record = recorder->Snapshot();
  ASSERT_GE(record.events.size(), 3U);
  EXPECT_EQ(record.events.front(), ByteEvent::kOpen);
  EXPECT_EQ(record.events.back(), ByteEvent::kEnd);
  for (size_t i = 1; i + 1 < record.events.size(); ++i) {
    EXPECT_EQ(record.events[i], ByteEvent::kData);
  }
  EXPECT_FALSE(record.error.has_value());
  EXPECT_EQ(record.bytes, fixture->bytes);
  EXPECT_EQ(Harness().StepByteStream(std::numeric_limits<size_t>::max()), 0U);
  Run([&] {
    EXPECT_EQ((*stream)->Pause().code(), absl::StatusCode::kFailedPrecondition);
    EXPECT_EQ((*stream)->Resume().code(),
              absl::StatusCode::kFailedPrecondition);
    stream->reset();
  });
}

TEST_P(StreamProviderConformance, ByteStreamCancelSuppressesPendingDelivery) {
  LUX_PORT_REQUIRE(Capability::kByteStreamFixture);
  LUX_PORT_REQUIRE(Capability::kByteStreamStep);
  absl::StatusOr<ByteStreamFixture> fixture;
  umbra::source::SchemeRegistry registry;
  absl::Status registration;
  Run([&] {
    fixture = Harness().LoadByteStreamFixture();
    registration = registry.RegisterFrom(Harness().UnderTest());
  });
  ASSERT_TRUE(fixture.ok()) << fixture.status();
  ASSERT_FALSE(fixture->bytes.empty());
  ASSERT_TRUE(registration.ok()) << registration;
  const size_t colon = fixture->url.find(':');
  ASSERT_NE(colon, std::string::npos);
  const auto* entry = registry.Find(fixture->url.substr(0, colon));
  ASSERT_NE(entry, nullptr);
  ASSERT_EQ(entry->kind, umbra::source::ProviderKind::kByteStream);
  ASSERT_NE(entry->byte_stream, nullptr);

  auto recorder = std::make_shared<ByteRecorder>();
  absl::StatusOr<std::unique_ptr<ByteStream>> stream;
  Run([&] {
    ByteStreamRequest request;
    request.url = fixture->url;
    stream = entry->byte_stream->Open(std::move(request), recorder);
  });
  ASSERT_TRUE(stream.ok()) << stream.status();
  ASSERT_NE(*stream, nullptr);
  ASSERT_EQ(Harness().StepByteStream(2), 2U);
  const ByteRecord before_cancel = recorder->Snapshot();
  ASSERT_EQ(before_cancel.events,
            (std::vector<ByteEvent>{ByteEvent::kOpen, ByteEvent::kData}));
  ASSERT_FALSE(before_cancel.bytes.empty());
  Run([&] {
    (*stream)->Cancel();
    (*stream)->Cancel();
    EXPECT_EQ((*stream)->Pause().code(), absl::StatusCode::kFailedPrecondition);
    EXPECT_EQ((*stream)->Resume().code(),
              absl::StatusCode::kFailedPrecondition);
  });
  EXPECT_EQ(Harness().StepByteStream(std::numeric_limits<size_t>::max()), 0U);
  EXPECT_EQ(recorder->Snapshot().events, before_cancel.events);
  EXPECT_EQ(recorder->Snapshot().bytes, before_cancel.bytes);
  Run([&] { stream->reset(); });
}

TEST_P(StreamProviderConformance, ByteStreamHonoursRanges) {
  if (!Has(Capability::kByteStreamRangeFixture) &&
      !Has(Capability::kByteStreamHttpRangeFixture)) {
    GTEST_SKIP() << "port has no byte stream range fixture";
  }
  absl::StatusOr<ByteStreamFixture> file_fixture;
  absl::StatusOr<ByteStreamFixture> http_fixture;
  umbra::source::SchemeRegistry registry;
  absl::Status registration;
  Run([&] {
    if (Has(Capability::kByteStreamRangeFixture)) {
      file_fixture = Harness().LoadByteStreamRangeFixture();
    }
    if (Has(Capability::kByteStreamHttpRangeFixture)) {
      http_fixture = Harness().LoadByteStreamHttpRangeFixture();
    }
    registration = registry.RegisterFrom(Harness().UnderTest());
  });
  ASSERT_TRUE(registration.ok()) << registration;
  struct RangeCase {
    const char* name;
    uint64_t offset;
    std::optional<uint64_t> length;
    size_t begin;
    size_t count;
  };
  std::vector<std::pair<std::string, ByteStreamFixture>> fixtures;
  if (Has(Capability::kByteStreamRangeFixture)) {
    ASSERT_TRUE(file_fixture.ok()) << file_fixture.status();
    fixtures.emplace_back("file", std::move(*file_fixture));
  }
  if (Has(Capability::kByteStreamHttpRangeFixture)) {
    ASSERT_TRUE(http_fixture.ok()) << http_fixture.status();
    fixtures.emplace_back("http", std::move(*http_fixture));
  }
  for (const auto& [fixture_name, fixture] : fixtures) {
    SCOPED_TRACE(fixture_name);
    ASSERT_GE(fixture.bytes.size(), 4U);
    ASSERT_TRUE(fixture.seekable);
    const size_t colon = fixture.url.find(':');
    ASSERT_NE(colon, std::string::npos);
    const auto* entry = registry.Find(fixture.url.substr(0, colon));
    ASSERT_NE(entry, nullptr);
    ASSERT_EQ(entry->kind, umbra::source::ProviderKind::kByteStream);
    ASSERT_NE(entry->byte_stream, nullptr);
    const size_t size = fixture.bytes.size();
    const std::vector<RangeCase> cases = {
        {"prefix", 0, 2, 0, 2},
        {"bounded", 1, 3, 1, 3},
        {"open-ended", 2, std::nullopt, 2, size - 2},
        {"clipped-at-end", size - 2, 5, size - 2, 2},
        {"at-end", size, std::nullopt, size, 0},
        {"past-end", size + 1, 2, size, 0},
        {"zero-length", 1, 0, 1, 0},
        {"large-range", 1, std::numeric_limits<uint64_t>::max(), 1, size - 1},
        {"large-offset", std::numeric_limits<uint64_t>::max(), 2, size, 0},
    };
    for (const auto& range : cases) {
      SCOPED_TRACE(range.name);
      auto recorder = std::make_shared<ByteRecorder>();
      absl::StatusOr<std::unique_ptr<ByteStream>> stream;
      Run([&] {
        ByteStreamRequest request;
        request.url = fixture.url;
        request.offset = range.offset;
        request.length = range.length;
        stream = entry->byte_stream->Open(std::move(request), recorder);
      });
      ASSERT_TRUE(stream.ok()) << stream.status();
      ASSERT_NE(*stream, nullptr);
      const bool ended = WaitForByteTerminal(*recorder, Harness(),
                                             Has(Capability::kByteStreamStep));
      Harness().StepByteStream(10);
      Run([&] { stream->reset(); });
      ASSERT_TRUE(ended) << "byte stream did not reach a terminal callback";
      const ByteRecord record = recorder->Snapshot();
      ASSERT_GE(record.events.size(), 2U);
      EXPECT_EQ(record.events.front(), ByteEvent::kOpen);
      EXPECT_EQ(record.events.back(), ByteEvent::kEnd);
      for (size_t i = 1; i + 1 < record.events.size(); ++i) {
        EXPECT_EQ(record.events[i], ByteEvent::kData);
      }
      ASSERT_TRUE(record.info.has_value());
      EXPECT_TRUE(record.info->seekable);
      EXPECT_EQ(record.info->size, size);
      EXPECT_EQ(record.info->final_url, fixture.url);
      const auto expected = std::span<const uint8_t>(fixture.bytes)
                                .subspan(range.begin, range.count);
      EXPECT_EQ(record.bytes,
                std::vector<uint8_t>(expected.begin(), expected.end()));
      EXPECT_FALSE(record.error.has_value());
      for (size_t i = 1; i < record.arrivals.size(); ++i) {
        EXPECT_LE(record.arrivals[i - 1], record.arrivals[i]);
      }
    }
  }
}

TEST_P(StreamProviderConformance, ByteStreamReportsMissingFixtureOnce) {
  LUX_PORT_REQUIRE(Capability::kByteStreamErrorFixture);
  absl::StatusOr<std::string> url;
  umbra::source::SchemeRegistry registry;
  absl::Status registration;
  Run([&] {
    url = Harness().LoadByteStreamErrorFixture();
    registration = registry.RegisterFrom(Harness().UnderTest());
  });
  ASSERT_TRUE(url.ok()) << url.status();
  ASSERT_TRUE(registration.ok()) << registration;
  const size_t colon = url->find(':');
  ASSERT_NE(colon, std::string::npos);
  const auto* entry = registry.Find(url->substr(0, colon));
  ASSERT_NE(entry, nullptr);
  ASSERT_EQ(entry->kind, umbra::source::ProviderKind::kByteStream);
  ASSERT_NE(entry->byte_stream, nullptr);

  auto recorder = std::make_shared<ByteRecorder>();
  absl::StatusOr<std::unique_ptr<ByteStream>> stream;
  Run([&] {
    ByteStreamRequest request;
    request.url = *url;
    stream = entry->byte_stream->Open(std::move(request), recorder);
  });
  ASSERT_TRUE(stream.ok()) << stream.status();
  ASSERT_NE(*stream, nullptr);
  const bool ended = WaitForByteTerminal(*recorder, Harness(),
                                         Has(Capability::kByteStreamStep));
  Harness().StepByteStream(10);
  Run([&] { stream->reset(); });
  ASSERT_TRUE(ended) << "byte stream did not reach a terminal callback";
  const ByteRecord record = recorder->Snapshot();
  ASSERT_FALSE(record.events.empty());
  EXPECT_EQ(record.events.back(), ByteEvent::kError);
  EXPECT_LE(record.events.size(), 2U);
  if (record.events.size() == 2) {
    EXPECT_EQ(record.events.front(), ByteEvent::kOpen);
  }
  ASSERT_TRUE(record.error.has_value());
  EXPECT_EQ(record.error->code(), absl::StatusCode::kNotFound);
  EXPECT_TRUE(record.bytes.empty());
}

TEST_P(StreamProviderConformance, ElementaryStreamDeliversFixtureInOrder) {
  LUX_PORT_REQUIRE(Capability::kElementaryStreamFixture);
  absl::StatusOr<ElementaryStreamFixture> fixture;
  umbra::source::SchemeRegistry registry;
  absl::Status registration;
  Run([&] {
    fixture = Harness().LoadElementaryStreamFixture();
    registration = registry.RegisterFrom(Harness().UnderTest());
  });
  ASSERT_TRUE(fixture.ok()) << fixture.status();
  ASSERT_FALSE(fixture->streams.empty());
  ASSERT_FALSE(fixture->samples.empty());
  ASSERT_TRUE(registration.ok()) << registration;
  const size_t colon = fixture->url.find(':');
  ASSERT_NE(colon, std::string::npos);
  const auto* entry = registry.Find(fixture->url.substr(0, colon));
  ASSERT_NE(entry, nullptr);
  ASSERT_EQ(entry->kind, umbra::source::ProviderKind::kElementaryStream);
  ASSERT_NE(entry->elementary_stream, nullptr);

  auto recorder = std::make_shared<ElementaryRecorder>();
  absl::StatusOr<std::unique_ptr<ElementaryStream>> stream;
  Run([&] {
    ElementaryStreamRequest request;
    request.url = fixture->url;
    stream = entry->elementary_stream->Open(std::move(request), recorder);
  });
  ASSERT_TRUE(stream.ok()) << stream.status();
  ASSERT_NE(*stream, nullptr);
  const bool ended = WaitForElementaryTerminal(
      *recorder, Harness(), Has(Capability::kElementaryStreamStep));
  if (Has(Capability::kElementaryStreamStep)) {
    EXPECT_EQ(
        Harness().StepElementaryStream(std::numeric_limits<size_t>::max()), 0U);
  }
  Run([&] { stream->reset(); });
  ASSERT_TRUE(ended) << "elementary stream did not reach a terminal callback";

  const ElementaryRecord record = recorder->Snapshot();
  ASSERT_GE(record.events.size(), 2U);
  EXPECT_EQ(record.events.front(), ElementaryEvent::kStreams);
  EXPECT_EQ(record.events.back(), ElementaryEvent::kEnd);
  for (size_t i = 1; i + 1 < record.events.size(); ++i) {
    EXPECT_TRUE(record.events[i] == ElementaryEvent::kSample ||
                record.events[i] == ElementaryEvent::kStreams);
  }
  ASSERT_FALSE(record.stream_lists.empty());
  const auto& streams = record.stream_lists.front();
  ASSERT_EQ(streams.size(), fixture->streams.size());
  for (const auto& expected : fixture->streams) {
    const auto found =
        std::ranges::find_if(streams, [&](const StreamInfo& info) {
          return info.track_id == expected.track_id;
        });
    ASSERT_NE(found, streams.end()) << "missing track " << expected.track_id;
    EXPECT_EQ(found->codec, expected.codec);
    EXPECT_EQ(found->codec_string, expected.codec_string);
    EXPECT_EQ(found->time_base, expected.time_base);
    EXPECT_EQ(found->type(), expected.type());
  }
  ASSERT_EQ(record.samples.size(), fixture->samples.size());
  ASSERT_EQ(record.arrival_times.size(), fixture->samples.size());
  for (size_t i = 0; i < fixture->samples.size(); ++i) {
    const EncodedSample& actual = record.samples[i];
    const EncodedSample& expected = fixture->samples[i];
    EXPECT_EQ(actual.track_id, expected.track_id);
    EXPECT_EQ(actual.pts, expected.pts);
    EXPECT_EQ(actual.dts, expected.dts);
    EXPECT_EQ(actual.duration, expected.duration);
    EXPECT_EQ(actual.key_frame, expected.key_frame);
    EXPECT_EQ(actual.discontinuity, expected.discontinuity);
    EXPECT_EQ(BytesOf(actual.data), BytesOf(expected.data));
    if (i > 0) {
      EXPECT_LE(record.arrival_times[i - 1], record.arrival_times[i]);
    }
  }
  EXPECT_FALSE(record.error.has_value());
}

TEST_P(StreamProviderConformance,
       ElementaryStreamPauseAndResumePreserveDelivery) {
  LUX_PORT_REQUIRE(Capability::kElementaryStreamFixture);
  LUX_PORT_REQUIRE(Capability::kElementaryStreamStep);
  absl::StatusOr<ElementaryStreamFixture> fixture;
  umbra::source::SchemeRegistry registry;
  absl::Status registration;
  Run([&] {
    fixture = Harness().LoadElementaryStreamFixture();
    registration = registry.RegisterFrom(Harness().UnderTest());
  });
  ASSERT_TRUE(fixture.ok()) << fixture.status();
  ASSERT_GE(fixture->samples.size(), 2U);
  ASSERT_TRUE(registration.ok()) << registration;
  const size_t colon = fixture->url.find(':');
  ASSERT_NE(colon, std::string::npos);
  const auto* entry = registry.Find(fixture->url.substr(0, colon));
  ASSERT_NE(entry, nullptr);
  ASSERT_EQ(entry->kind, umbra::source::ProviderKind::kElementaryStream);
  ASSERT_NE(entry->elementary_stream, nullptr);

  auto recorder = std::make_shared<ElementaryRecorder>();
  absl::StatusOr<std::unique_ptr<ElementaryStream>> stream;
  Run([&] {
    ElementaryStreamRequest request;
    request.url = fixture->url;
    stream = entry->elementary_stream->Open(std::move(request), recorder);
  });
  ASSERT_TRUE(stream.ok()) << stream.status();
  ASSERT_NE(*stream, nullptr);
  absl::Status status;
  const ElementaryRecord before_first_pause = recorder->Snapshot();
  Run([&] { status = (*stream)->Pause(); });
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(Harness().StepElementaryStream(10), 0U);
  EXPECT_EQ(recorder->Snapshot().events, before_first_pause.events);
  Run([&] { status = (*stream)->Resume(); });
  ASSERT_TRUE(status.ok()) << status;
  ElementaryRecord before_pause;
  for (size_t i = 0; i < 1000 && before_pause.samples.empty(); ++i) {
    ASSERT_EQ(Harness().StepElementaryStream(1), 1U);
    before_pause = recorder->Snapshot();
    ASSERT_FALSE(before_pause.events.empty());
    ASSERT_EQ(before_pause.events.front(), ElementaryEvent::kStreams);
    ASSERT_NE(before_pause.events.back(), ElementaryEvent::kEnd);
    ASSERT_NE(before_pause.events.back(), ElementaryEvent::kError);
  }
  ASSERT_EQ(before_pause.samples.size(), 1U);
  Run([&] { status = (*stream)->Pause(); });
  ASSERT_TRUE(status.ok()) << status;
  EXPECT_EQ(Harness().StepElementaryStream(10), 0U);
  EXPECT_EQ(recorder->Snapshot().events, before_pause.events);
  Run([&] { status = (*stream)->Resume(); });
  ASSERT_TRUE(status.ok()) << status;
  ASSERT_TRUE(WaitForElementaryTerminal(*recorder, Harness(), true));
  const ElementaryRecord record = recorder->Snapshot();
  ASSERT_GE(record.events.size(), 2U);
  EXPECT_EQ(record.events.front(), ElementaryEvent::kStreams);
  EXPECT_EQ(record.events.back(), ElementaryEvent::kEnd);
  for (size_t i = 1; i + 1 < record.events.size(); ++i) {
    EXPECT_TRUE(record.events[i] == ElementaryEvent::kSample ||
                record.events[i] == ElementaryEvent::kStreams);
  }
  EXPECT_FALSE(record.error.has_value());
  ASSERT_EQ(record.samples.size(), fixture->samples.size());
  for (size_t i = 0; i < fixture->samples.size(); ++i) {
    const EncodedSample& actual = record.samples[i];
    const EncodedSample& expected = fixture->samples[i];
    EXPECT_EQ(actual.track_id, expected.track_id);
    EXPECT_EQ(actual.pts, expected.pts);
    EXPECT_EQ(actual.dts, expected.dts);
    EXPECT_EQ(actual.duration, expected.duration);
    EXPECT_EQ(actual.key_frame, expected.key_frame);
    EXPECT_EQ(actual.discontinuity, expected.discontinuity);
    EXPECT_EQ(BytesOf(actual.data), BytesOf(expected.data));
  }
  EXPECT_EQ(Harness().StepElementaryStream(std::numeric_limits<size_t>::max()),
            0U);
  Run([&] {
    EXPECT_EQ((*stream)->Pause().code(), absl::StatusCode::kFailedPrecondition);
    EXPECT_EQ((*stream)->Resume().code(),
              absl::StatusCode::kFailedPrecondition);
    stream->reset();
  });
}

TEST_P(StreamProviderConformance,
       ElementaryStreamCancelSuppressesPendingDelivery) {
  LUX_PORT_REQUIRE(Capability::kElementaryStreamFixture);
  LUX_PORT_REQUIRE(Capability::kElementaryStreamStep);
  absl::StatusOr<ElementaryStreamFixture> fixture;
  umbra::source::SchemeRegistry registry;
  absl::Status registration;
  Run([&] {
    fixture = Harness().LoadElementaryStreamFixture();
    registration = registry.RegisterFrom(Harness().UnderTest());
  });
  ASSERT_TRUE(fixture.ok()) << fixture.status();
  ASSERT_GE(fixture->samples.size(), 2U);
  ASSERT_TRUE(registration.ok()) << registration;
  const size_t colon = fixture->url.find(':');
  ASSERT_NE(colon, std::string::npos);
  const auto* entry = registry.Find(fixture->url.substr(0, colon));
  ASSERT_NE(entry, nullptr);
  ASSERT_EQ(entry->kind, umbra::source::ProviderKind::kElementaryStream);
  ASSERT_NE(entry->elementary_stream, nullptr);

  auto recorder = std::make_shared<ElementaryRecorder>();
  absl::StatusOr<std::unique_ptr<ElementaryStream>> stream;
  Run([&] {
    ElementaryStreamRequest request;
    request.url = fixture->url;
    stream = entry->elementary_stream->Open(std::move(request), recorder);
  });
  ASSERT_TRUE(stream.ok()) << stream.status();
  ASSERT_NE(*stream, nullptr);
  ElementaryRecord before_cancel;
  for (size_t i = 0; i < 1000 && before_cancel.samples.empty(); ++i) {
    ASSERT_EQ(Harness().StepElementaryStream(1), 1U);
    before_cancel = recorder->Snapshot();
    ASSERT_FALSE(before_cancel.events.empty());
    ASSERT_EQ(before_cancel.events.front(), ElementaryEvent::kStreams);
    ASSERT_NE(before_cancel.events.back(), ElementaryEvent::kEnd);
    ASSERT_NE(before_cancel.events.back(), ElementaryEvent::kError);
  }
  ASSERT_EQ(before_cancel.samples.size(), 1U);
  Run([&] {
    (*stream)->Cancel();
    (*stream)->Cancel();
    EXPECT_EQ((*stream)->Pause().code(), absl::StatusCode::kFailedPrecondition);
    EXPECT_EQ((*stream)->Resume().code(),
              absl::StatusCode::kFailedPrecondition);
  });
  EXPECT_EQ(Harness().StepElementaryStream(std::numeric_limits<size_t>::max()),
            0U);
  const ElementaryRecord after_cancel = recorder->Snapshot();
  EXPECT_EQ(after_cancel.events, before_cancel.events);
  ASSERT_EQ(after_cancel.samples.size(), before_cancel.samples.size());
  EXPECT_EQ(BytesOf(after_cancel.samples.front().data),
            BytesOf(before_cancel.samples.front().data));
  Run([&] { stream->reset(); });
}

TEST_P(StreamProviderConformance, ElementaryStreamReportsFixtureErrorOnce) {
  LUX_PORT_REQUIRE(Capability::kElementaryStreamErrorFixture);
  absl::StatusOr<std::string> url;
  umbra::source::SchemeRegistry registry;
  absl::Status registration;
  Run([&] {
    url = Harness().LoadElementaryStreamErrorFixture();
    registration = registry.RegisterFrom(Harness().UnderTest());
  });
  ASSERT_TRUE(url.ok()) << url.status();
  ASSERT_TRUE(registration.ok()) << registration;
  const size_t colon = url->find(':');
  ASSERT_NE(colon, std::string::npos);
  const auto* entry = registry.Find(url->substr(0, colon));
  ASSERT_NE(entry, nullptr);
  ASSERT_EQ(entry->kind, umbra::source::ProviderKind::kElementaryStream);
  ASSERT_NE(entry->elementary_stream, nullptr);

  auto recorder = std::make_shared<ElementaryRecorder>();
  absl::StatusOr<std::unique_ptr<ElementaryStream>> stream;
  Run([&] {
    ElementaryStreamRequest request;
    request.url = *url;
    stream = entry->elementary_stream->Open(std::move(request), recorder);
  });
  ASSERT_TRUE(stream.ok()) << stream.status();
  ASSERT_NE(*stream, nullptr);
  const bool failed = WaitForElementaryTerminal(
      *recorder, Harness(), Has(Capability::kElementaryStreamStep));
  if (Has(Capability::kElementaryStreamStep)) {
    EXPECT_EQ(
        Harness().StepElementaryStream(std::numeric_limits<size_t>::max()), 0U);
  }
  Run([&] { stream->reset(); });
  ASSERT_TRUE(failed) << "elementary stream did not report its fixture error";
  const ElementaryRecord record = recorder->Snapshot();
  ASSERT_FALSE(record.events.empty());
  EXPECT_EQ(record.events.back(), ElementaryEvent::kError);
  for (size_t i = 0; i + 1 < record.events.size(); ++i) {
    EXPECT_EQ(record.events[i], ElementaryEvent::kStreams);
  }
  ASSERT_TRUE(record.error.has_value());
  EXPECT_EQ(record.error->code(), absl::StatusCode::kNotFound);
  EXPECT_TRUE(record.samples.empty());
  EXPECT_TRUE(record.arrival_times.empty());
}

}
