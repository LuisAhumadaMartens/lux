#include "penumbra/web/port/http_byte_stream_provider.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "penumbra/interface/http_transport.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra/interface/stream_provider.h"

namespace penumbra::web {
namespace {

using ::testing::ElementsAre;
using ::testing::Eq;
using ::testing::IsEmpty;

class FakeHandle final : public HttpRequestHandle {
 public:
  void Cancel() override { ++cancels; }
  absl::Status Pause() override {
    ++pauses;
    return absl::OkStatus();
  }
  absl::Status Resume() override {
    ++resumes;
    return absl::OkStatus();
  }

  int cancels = 0;
  int pauses = 0;
  int resumes = 0;
};

class FakeTransport final : public HttpTransport {
 public:
  absl::StatusOr<std::unique_ptr<HttpRequestHandle>> Start(
      HttpRequest request,
      std::shared_ptr<HttpTransportCallbacks> callbacks) override {
    if (!start_status.ok()) {
      return start_status;
    }
    requests.push_back(std::move(request));
    callbacks_ = std::move(callbacks);
    return std::unique_ptr<HttpRequestHandle>(std::make_unique<FakeHandle>());
  }
  absl::Status Stop() override { return absl::OkStatus(); }

  std::vector<HttpRequest> requests;
  absl::Status start_status = absl::OkStatus();
  std::shared_ptr<HttpTransportCallbacks> callbacks_;
};

class Recorder final : public ByteStreamCallbacks {
 public:
  absl::Status OnOpen(ByteStreamInfo value) override {
    info = std::move(value);
    opened = true;
    return open_status;
  }
  absl::Status OnData(ByteStreamChunk chunk) override {
    const auto bytes = chunk.data.span();
    data.insert(data.end(), bytes.begin(), bytes.end());
    return data_status;
  }
  absl::Status OnEnd() override {
    ++ends;
    return absl::OkStatus();
  }
  absl::Status OnError(absl::Status value) override {
    errors.push_back(std::move(value));
    return absl::OkStatus();
  }

  ByteStreamInfo info;
  bool opened = false;
  std::vector<uint8_t> data;
  int ends = 0;
  std::vector<absl::Status> errors;
  absl::Status open_status = absl::OkStatus();
  absl::Status data_status = absl::OkStatus();
};

HttpChunk Chunk(std::vector<uint8_t> bytes) {
  return {.data = SharedBytes::Adopt(std::move(bytes)),
          .arrival_time = absl::ZeroDuration()};
}

HttpResponseHead Head(int status, std::vector<HttpHeader> headers = {}) {
  return {.status = status,
          .headers = std::move(headers),
          .protocol = HttpProtocol::kHttp2,
          .final_url = "https://cdn.example/final.mp4"};
}

class HttpByteStreamProviderTest : public ::testing::Test {
 protected:
  absl::StatusOr<std::unique_ptr<ByteStream>> Open(
      uint64_t offset = 0, std::optional<uint64_t> length = std::nullopt) {
    return provider_.Open({.url = "https://cdn.example/clip.mp4",
                           .offset = offset,
                           .length = length,
                           .credential = std::nullopt,
                           .request_class = RequestClass::kMedia,
                           .headers = {}},
                          recorder_);
  }

  FakeTransport& Transport() { return *transport_; }
  HttpTransportCallbacks& Wire() { return *transport_->callbacks_; }

  std::shared_ptr<FakeTransport> transport_ = std::make_shared<FakeTransport>();
  std::shared_ptr<Recorder> recorder_ = std::make_shared<Recorder>();
  HttpByteStreamProvider provider_{
      transport_, {.connect_timeout = absl::Seconds(3), .max_redirects = 4}};
};

TEST_F(HttpByteStreamProviderTest, ListsTheHttpSchemes) {
  EXPECT_THAT(provider_.Schemes(), ElementsAre("http", "https"));
}

TEST_F(HttpByteStreamProviderTest, WholeResourceRequestsCarryNoRange) {
  ASSERT_TRUE(Open().ok());
  const HttpRequest& request = Transport().requests.at(0);
  EXPECT_EQ(request.url, "https://cdn.example/clip.mp4");
  EXPECT_FALSE(request.range.has_value());
  EXPECT_EQ(request.connect_timeout, absl::Seconds(3));
  EXPECT_EQ(request.redirects.max_redirects, 4);
  EXPECT_FALSE(request.redirects.allow_https_downgrade);
  EXPECT_EQ(request.request_class, RequestClass::kMedia);
}

TEST_F(HttpByteStreamProviderTest, ForwardsRequestHeaders) {
  ASSERT_TRUE(provider_
                  .Open({.url = "https://cdn.example/a",
                         .offset = 0,
                         .length = std::nullopt,
                         .credential = std::nullopt,
                         .request_class = RequestClass::kInit,
                         .headers = {{.name = "X-Test", .value = "1"}}},
                        recorder_)
                  .ok());
  const HttpRequest& request = Transport().requests.at(0);
  ASSERT_EQ(request.headers.size(), 1U);
  EXPECT_EQ(request.headers[0].name, "X-Test");
  EXPECT_EQ(request.request_class, RequestClass::kInit);
}

TEST_F(HttpByteStreamProviderTest, OpensWithLengthTypeAndFinalUrl) {
  ASSERT_TRUE(Open().ok());
  ASSERT_TRUE(
      Wire()
          .OnResponse(Head(200, {{.name = "Content-Length", .value = "5"},
                                 {.name = "content-type", .value = "video/mp4"},
                                 {.name = "Accept-Ranges", .value = "bytes"}}))
          .ok());
  EXPECT_TRUE(recorder_->info.seekable);
  EXPECT_THAT(recorder_->info.size, Eq(std::optional<uint64_t>(5)));
  EXPECT_EQ(recorder_->info.content_type, "video/mp4");
  EXPECT_EQ(recorder_->info.final_url, "https://cdn.example/final.mp4");
  ASSERT_TRUE(Wire().OnChunk(Chunk({1, 2, 3})).ok());
  ASSERT_TRUE(Wire().OnChunk(Chunk({4, 5})).ok());
  ASSERT_TRUE(Wire().OnComplete({}).ok());
  EXPECT_THAT(recorder_->data, ElementsAre(1, 2, 3, 4, 5));
  EXPECT_EQ(recorder_->ends, 1);
}

TEST_F(HttpByteStreamProviderTest, WithoutRangeSupportTheStreamIsNotSeekable) {
  ASSERT_TRUE(Open().ok());
  ASSERT_TRUE(Wire().OnResponse(Head(200)).ok());
  EXPECT_FALSE(recorder_->info.seekable);
  EXPECT_FALSE(recorder_->info.size.has_value());
}

TEST_F(HttpByteStreamProviderTest,
       AKnownLengthWithoutVisibleRangeSupportIsSeekable) {
  ASSERT_TRUE(Open().ok());
  ASSERT_TRUE(
      Wire()
          .OnResponse(Head(200, {{.name = "Content-Length", .value = "9"}}))
          .ok());
  EXPECT_TRUE(recorder_->info.seekable);
  EXPECT_THAT(recorder_->info.size, Eq(std::optional<uint64_t>(9)));
}

TEST_F(HttpByteStreamProviderTest,
       ATextResponseDoesNotTrustItsContentLengthBecauseItMayBeCompressed) {
  ASSERT_TRUE(Open().ok());
  ASSERT_TRUE(
      Wire()
          .OnResponse(Head(
              200, {{.name = "Content-Length", .value = "910"},
                    {.name = "Content-Type", .value = "application/dash+xml"}}))
          .ok());
  EXPECT_FALSE(recorder_->info.size.has_value());
  EXPECT_FALSE(recorder_->info.seekable);
  ASSERT_TRUE(Wire().OnChunk(Chunk(std::vector<uint8_t>(3060, 'x'))).ok());
  ASSERT_TRUE(Wire().OnComplete({}).ok());
  EXPECT_EQ(recorder_->data.size(), 3060U);
  EXPECT_EQ(recorder_->ends, 1);
}

class UntrustedLengthTest : public HttpByteStreamProviderTest,
                            public ::testing::WithParamInterface<const char*> {
};

TEST_P(UntrustedLengthTest, TheContentLengthIsNotReportedAsTheSize) {
  ASSERT_TRUE(Open().ok());
  ASSERT_TRUE(Wire()
                  .OnResponse(Head(
                      200, {{.name = "Content-Length", .value = "9"},
                            {.name = "Content-Type", .value = GetParam()}}))
                  .ok());
  EXPECT_FALSE(recorder_->info.size.has_value());
  EXPECT_FALSE(recorder_->info.seekable);
}

INSTANTIATE_TEST_SUITE_P(Types, UntrustedLengthTest,
                         ::testing::Values("application/vnd.apple.mpegurl",
                                           "text/vtt; charset=utf-8",
                                           "application/octet-stream"));

class TrustedLengthTest : public HttpByteStreamProviderTest,
                          public ::testing::WithParamInterface<const char*> {};

TEST_P(TrustedLengthTest, TheContentLengthIsTheSize) {
  ASSERT_TRUE(Open().ok());
  ASSERT_TRUE(Wire()
                  .OnResponse(Head(
                      200, {{.name = "Content-Length", .value = "9"},
                            {.name = "Content-Type", .value = GetParam()}}))
                  .ok());
  EXPECT_THAT(recorder_->info.size, Eq(std::optional<uint64_t>(9)));
  EXPECT_TRUE(recorder_->info.seekable);
}

INSTANTIATE_TEST_SUITE_P(Types, TrustedLengthTest,
                         ::testing::Values("video/webm",
                                           "Audio/MP4; codecs=opus",
                                           "image/jpeg", "application/mp4",
                                           "application/ogg"));

TEST_F(HttpByteStreamProviderTest,
       RefusedRangesStayUnseekableWithAKnownLength) {
  ASSERT_TRUE(Open().ok());
  ASSERT_TRUE(
      Wire()
          .OnResponse(Head(200, {{.name = "Content-Length", .value = "9"},
                                 {.name = "Accept-Ranges", .value = "none"}}))
          .ok());
  EXPECT_FALSE(recorder_->info.seekable);
}

TEST_F(HttpByteStreamProviderTest,
       IgnoredRangesStayUnseekableWithAKnownLength) {
  ASSERT_TRUE(Open(3, 4).ok());
  ASSERT_TRUE(
      Wire()
          .OnResponse(Head(200, {{.name = "Content-Length", .value = "9"}}))
          .ok());
  EXPECT_FALSE(recorder_->info.seekable);
}

TEST_F(HttpByteStreamProviderTest, RangedRequestsAskForTheByteRange) {
  ASSERT_TRUE(Open(100, 50).ok());
  const HttpRequest& request = Transport().requests.at(0);
  ASSERT_TRUE(request.range.has_value());
  EXPECT_EQ(request.range->offset, 100U);
  EXPECT_THAT(request.range->length, Eq(std::optional<uint64_t>(50)));
}

TEST_F(HttpByteStreamProviderTest, OpenEndedRangeHasNoLength) {
  ASSERT_TRUE(Open(100).ok());
  const HttpRequest& request = Transport().requests.at(0);
  ASSERT_TRUE(request.range.has_value());
  EXPECT_FALSE(request.range->length.has_value());
}

TEST_F(HttpByteStreamProviderTest, PartialContentReportsTheTotalSize) {
  ASSERT_TRUE(Open(100, 50).ok());
  ASSERT_TRUE(Wire()
                  .OnResponse(Head(206, {{.name = "Content-Range",
                                          .value = "bytes 100-149/1000"}}))
                  .ok());
  EXPECT_TRUE(recorder_->info.seekable);
  EXPECT_THAT(recorder_->info.size, Eq(std::optional<uint64_t>(1000)));
  const absl::Status status =
      Wire().OnChunk(Chunk(std::vector<uint8_t>(50, 7)));
  EXPECT_EQ(status.code(), absl::StatusCode::kCancelled);
  EXPECT_EQ(recorder_->data.size(), 50U);
  EXPECT_EQ(recorder_->ends, 1);
  EXPECT_THAT(recorder_->errors, IsEmpty());
}

TEST_F(HttpByteStreamProviderTest, FullResponseToARangedRequestSkipsTheOffset) {
  ASSERT_TRUE(Open(3, 4).ok());
  ASSERT_TRUE(Wire().OnResponse(Head(200)).ok());
  EXPECT_FALSE(recorder_->info.seekable);
  ASSERT_TRUE(Wire().OnChunk(Chunk({0, 1})).ok());
  ASSERT_TRUE(Wire().OnChunk(Chunk({2, 3, 4})).ok());
  const absl::Status status = Wire().OnChunk(Chunk({5, 6, 7, 8}));
  EXPECT_EQ(status.code(), absl::StatusCode::kCancelled);
  EXPECT_THAT(recorder_->data, ElementsAre(3, 4, 5, 6));
  EXPECT_EQ(recorder_->ends, 1);
}

TEST_F(HttpByteStreamProviderTest, PartialContentCapsAtTheRequestedLength) {
  ASSERT_TRUE(Open(0, 4).ok());
  ASSERT_TRUE(Wire()
                  .OnResponse(Head(206, {{.name = "Content-Range",
                                          .value = "bytes 0-3/10"}}))
                  .ok());
  ASSERT_TRUE(Wire().OnChunk(Chunk({1, 2})).ok());
  EXPECT_EQ(Wire().OnChunk(Chunk({3, 4})).code(), absl::StatusCode::kCancelled);
  EXPECT_THAT(recorder_->data, ElementsAre(1, 2, 3, 4));
}

TEST_F(HttpByteStreamProviderTest, RejectsMisalignedPartialContent) {
  ASSERT_TRUE(Open(100, 50).ok());
  const absl::Status status = Wire().OnResponse(
      Head(206, {{.name = "Content-Range", .value = "bytes 0-49/1000"}}));
  EXPECT_EQ(status.code(), absl::StatusCode::kDataLoss);
  ASSERT_EQ(recorder_->errors.size(), 1U);
  EXPECT_FALSE(recorder_->opened);
}

TEST_F(HttpByteStreamProviderTest,
       TrustsPartialContentWhoseRangeHeaderIsHidden) {
  ASSERT_TRUE(Open(100, 4).ok());
  ASSERT_TRUE(Wire().OnResponse(Head(206)).ok());
  EXPECT_TRUE(recorder_->info.seekable);
  EXPECT_FALSE(recorder_->info.size.has_value());
  ASSERT_TRUE(Wire().OnChunk(Chunk({1, 2})).ok());
  EXPECT_EQ(Wire().OnChunk(Chunk({3, 4, 5})).code(),
            absl::StatusCode::kCancelled);
  EXPECT_THAT(recorder_->data, ElementsAre(1, 2, 3, 4));
  EXPECT_THAT(recorder_->errors, IsEmpty());
}

TEST_F(HttpByteStreamProviderTest, RejectsPartialContentWithABadRangeHeader) {
  ASSERT_TRUE(Open(100, 50).ok());
  EXPECT_EQ(Wire()
                .OnResponse(Head(206, {{.name = "Content-Range",
                                        .value = "bytes nonsense"}}))
                .code(),
            absl::StatusCode::kDataLoss);
}

TEST_F(HttpByteStreamProviderTest, RejectsPartialContentWithoutARangeRequest) {
  ASSERT_TRUE(Open().ok());
  EXPECT_EQ(Wire().OnResponse(Head(206)).code(), absl::StatusCode::kDataLoss);
}

TEST_F(HttpByteStreamProviderTest, RejectsPartialContentForAWholeRequest) {
  ASSERT_TRUE(Open().ok());
  EXPECT_EQ(Wire()
                .OnResponse(Head(
                    206, {{.name = "Content-Range", .value = "bytes 0-9/10"}}))
                .code(),
            absl::StatusCode::kDataLoss);
}

TEST_F(HttpByteStreamProviderTest, RejectsPartialContentLongerThanRequested) {
  ASSERT_TRUE(Open(0, 10).ok());
  EXPECT_EQ(Wire()
                .OnResponse(Head(206, {{.name = "Content-Range",
                                        .value = "bytes 0-99/200"}}))
                .code(),
            absl::StatusCode::kDataLoss);
}

TEST_F(HttpByteStreamProviderTest, RejectsABodyBeyondItsContentRange) {
  ASSERT_TRUE(Open(0, 100).ok());
  ASSERT_TRUE(Wire()
                  .OnResponse(Head(206, {{.name = "Content-Range",
                                          .value = "bytes 0-3/10"}}))
                  .ok());
  EXPECT_EQ(Wire().OnChunk(Chunk(std::vector<uint8_t>(5))).code(),
            absl::StatusCode::kDataLoss);
  EXPECT_EQ(recorder_->errors.size(), 1U);
  EXPECT_EQ(Wire().OnChunk(Chunk({1})).code(), absl::StatusCode::kAborted);
}

TEST_F(HttpByteStreamProviderTest, RejectsATruncatedPartialBody) {
  ASSERT_TRUE(Open(0, 100).ok());
  ASSERT_TRUE(Wire()
                  .OnResponse(Head(206, {{.name = "Content-Range",
                                          .value = "bytes 0-9/10"}}))
                  .ok());
  ASSERT_TRUE(Wire().OnChunk(Chunk({1, 2})).ok());
  EXPECT_EQ(Wire().OnComplete({}).code(), absl::StatusCode::kDataLoss);
  EXPECT_EQ(recorder_->ends, 0);
}

TEST_F(HttpByteStreamProviderTest, UnsatisfiableRangePastTheEndOpensEmpty) {
  ASSERT_TRUE(Open(1000, 10).ok());
  const absl::Status status = Wire().OnResponse(
      Head(416, {{.name = "Content-Range", .value = "bytes */1000"}}));
  EXPECT_EQ(status.code(), absl::StatusCode::kCancelled);
  EXPECT_TRUE(recorder_->opened);
  EXPECT_THAT(recorder_->info.size, Eq(std::optional<uint64_t>(1000)));
  EXPECT_TRUE(recorder_->info.seekable);
  EXPECT_EQ(recorder_->ends, 1);
}

TEST_F(HttpByteStreamProviderTest, UnsatisfiableRangeInsideTheResourceFails) {
  ASSERT_TRUE(Open(10, 10).ok());
  EXPECT_EQ(Wire()
                .OnResponse(Head(
                    416, {{.name = "Content-Range", .value = "bytes */1000"}}))
                .code(),
            absl::StatusCode::kDataLoss);
  ASSERT_TRUE(Open(10, 10).ok());
  EXPECT_EQ(Wire().OnResponse(Head(416)).code(), absl::StatusCode::kDataLoss);
}

TEST_F(HttpByteStreamProviderTest, MapsHttpErrorsToStatusCodes) {
  ASSERT_TRUE(Open().ok());
  ASSERT_TRUE(Wire().OnResponse(Head(404)).ok());
  ASSERT_TRUE(Open().ok());
  ASSERT_TRUE(Wire().OnResponse(Head(503)).ok());
  ASSERT_EQ(recorder_->errors.size(), 2U);
  EXPECT_EQ(recorder_->errors[0].code(), absl::StatusCode::kNotFound);
  EXPECT_EQ(recorder_->errors[1].code(), absl::StatusCode::kUnavailable);
}

TEST_F(HttpByteStreamProviderTest, RejectsEncodedResponses) {
  ASSERT_TRUE(Open().ok());
  EXPECT_EQ(Wire()
                .OnResponse(
                    Head(200, {{.name = "Content-Encoding", .value = "gzip"}}))
                .code(),
            absl::StatusCode::kDataLoss);
  ASSERT_TRUE(Open().ok());
  ASSERT_TRUE(Wire()
                  .OnResponse(Head(
                      200, {{.name = "Content-Encoding", .value = "identity"}}))
                  .ok());
}

TEST_F(HttpByteStreamProviderTest, ForwardsTransportFailuresOnce) {
  ASSERT_TRUE(Open().ok());
  ASSERT_TRUE(Wire().OnError(absl::UnavailableError("offline")).ok());
  ASSERT_TRUE(Wire().OnError(absl::UnavailableError("again")).ok());
  ASSERT_TRUE(Wire().OnComplete({}).ok());
  EXPECT_EQ(recorder_->errors.size(), 1U);
  EXPECT_EQ(recorder_->ends, 0);
}

TEST_F(HttpByteStreamProviderTest, PropagatesConsumerFailures) {
  ASSERT_TRUE(Open().ok());
  recorder_->open_status = absl::CancelledError("stop");
  EXPECT_EQ(Wire().OnResponse(Head(200)).code(), absl::StatusCode::kCancelled);
  ASSERT_TRUE(Open().ok());
  recorder_->open_status = absl::OkStatus();
  ASSERT_TRUE(Wire().OnResponse(Head(200)).ok());
  recorder_->data_status = absl::AbortedError("full");
  EXPECT_EQ(Wire().OnChunk(Chunk({1})).code(), absl::StatusCode::kAborted);
}

TEST_F(HttpByteStreamProviderTest, ZeroLengthRequestsFinishAfterOpening) {
  ASSERT_TRUE(Open(0, 0).ok());
  const HttpRequest& request = Transport().requests.at(0);
  ASSERT_TRUE(request.range.has_value());
  EXPECT_THAT(request.range->length, Eq(std::optional<uint64_t>(1)));
  ASSERT_TRUE(Wire()
                  .OnResponse(Head(206, {{.name = "Content-Range",
                                          .value = "bytes 0-0/10"}}))
                  .code() == absl::StatusCode::kCancelled);
  EXPECT_TRUE(recorder_->data.empty());
  EXPECT_EQ(recorder_->ends, 1);
}

TEST_F(HttpByteStreamProviderTest, RangesNearTheLimitDropTheLength) {
  ASSERT_TRUE(Open(UINT64_MAX - 5, 100).ok());
  const HttpRequest& request = Transport().requests.at(0);
  ASSERT_TRUE(request.range.has_value());
  EXPECT_FALSE(request.range->length.has_value());
}

TEST_F(HttpByteStreamProviderTest, StreamControlsReachTheTransportHandle) {
  auto stream = Open();
  ASSERT_TRUE(stream.ok());
  EXPECT_TRUE((*stream)->Pause().ok());
  EXPECT_TRUE((*stream)->Resume().ok());
  (*stream)->Cancel();
}

TEST_F(HttpByteStreamProviderTest, RejectsInvalidRequests) {
  EXPECT_EQ(provider_
                .Open({.url = "file:///clip.mp4",
                       .offset = 0,
                       .length = std::nullopt,
                       .credential = std::nullopt,
                       .request_class = RequestClass::kMedia,
                       .headers = {}},
                      recorder_)
                .status()
                .code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(provider_
                .Open({.url = "https://cdn.example/a",
                       .offset = 0,
                       .length = std::nullopt,
                       .credential = std::nullopt,
                       .request_class = RequestClass::kMedia,
                       .headers = {}},
                      nullptr)
                .status()
                .code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(
      provider_
          .Open({.url = "https://cdn.example/a",
                 .offset = 0,
                 .length = std::nullopt,
                 .credential = Credential{.username = "a", .password = "b"},
                 .request_class = RequestClass::kMedia,
                 .headers = {}},
                recorder_)
          .status()
          .code(),
      absl::StatusCode::kUnimplemented);
}

TEST_F(HttpByteStreamProviderTest, ReportsTransportStartFailures) {
  Transport().start_status = absl::UnavailableError("stopped");
  EXPECT_EQ(Open().status().code(), absl::StatusCode::kUnavailable);
}

TEST(ContentRangeTest, ParsesClosedRanges) {
  const auto range = ParseContentRange("bytes 0-499/1234");
  ASSERT_TRUE(range.has_value());
  EXPECT_EQ(range->first, 0U);
  EXPECT_EQ(range->last, 499U);
  EXPECT_THAT(range->total, Eq(std::optional<uint64_t>(1234)));
  const auto unknown = ParseContentRange("  BYTES 5-9/*  ");
  ASSERT_TRUE(unknown.has_value());
  EXPECT_FALSE(unknown->total.has_value());
}

TEST(ContentRangeTest, RejectsMalformedRanges) {
  for (const char* value :
       {"", "bytes", "bytes 1-2", "items 1-2/3", "bytes a-2/3", "bytes 1-b/3",
        "bytes 5-4/10", "bytes 0-10/10", "bytes 0-1/x", "bytes */10",
        "bytes 1-2/3/4", "bytes -1-2/9", "bytes 1-+2/9",
        "bytes 0-99999999999999999999/*"}) {
    EXPECT_FALSE(ParseContentRange(value).has_value()) << value;
  }
}

TEST(ContentRangeTest, ParsesUnsatisfiedRanges) {
  const auto known = ParseUnsatisfiedRange("bytes */1000");
  ASSERT_TRUE(known.has_value());
  EXPECT_THAT(known->total, Eq(std::optional<uint64_t>(1000)));
  const auto unknown = ParseUnsatisfiedRange("bytes */*");
  ASSERT_TRUE(unknown.has_value());
  EXPECT_FALSE(unknown->total.has_value());
  EXPECT_FALSE(ParseUnsatisfiedRange("bytes 1-2/3").has_value());
  EXPECT_FALSE(ParseUnsatisfiedRange("bytes */x").has_value());
  EXPECT_FALSE(ParseUnsatisfiedRange("bytes").has_value());
}

}
}
