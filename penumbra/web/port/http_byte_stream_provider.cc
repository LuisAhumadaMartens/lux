#include "penumbra/web/port/http_byte_stream_provider.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/strings/string_view.h"
#include "penumbra/interface/http_transport.h"
#include "penumbra/interface/stream_provider.h"

namespace penumbra::web {
namespace {

bool ParseNumber(std::string_view text, uint64_t& number) {
  return !text.empty() && absl::SimpleAtoi(text, &number) &&
         std::ranges::all_of(text, absl::ascii_isdigit);
}

std::optional<std::string_view> ByteRangeSpec(std::string_view value) {
  value = absl::StripAsciiWhitespace(value);
  const size_t space = value.find(' ');
  if (space == std::string_view::npos ||
      !absl::EqualsIgnoreCase(value.substr(0, space), "bytes")) {
    return std::nullopt;
  }
  return absl::StripAsciiWhitespace(value.substr(space + 1));
}

std::optional<std::optional<uint64_t>> ParseTotal(std::string_view text) {
  if (text == "*") {
    return std::optional<uint64_t>();
  }
  uint64_t total = 0;
  if (!ParseNumber(text, total)) {
    return std::nullopt;
  }
  return std::optional<uint64_t>(total);
}

bool IsNeverContentEncoded(std::string_view content_type) {
  const size_t end = content_type.find(';');
  const std::string_view type = absl::StripAsciiWhitespace(
      end == std::string_view::npos ? content_type
                                    : content_type.substr(0, end));
  constexpr std::array<std::string_view, 3> kPrefixes = {"video/", "audio/",
                                                         "image/"};
  constexpr std::array<std::string_view, 3> kTypes = {
      "application/mp4", "application/ogg", "application/x-matroska"};
  return type.empty() ||
         std::ranges::any_of(kPrefixes,
                             [type](std::string_view prefix) {
                               return absl::StartsWithIgnoreCase(type, prefix);
                             }) ||
         std::ranges::any_of(kTypes, [type](std::string_view exact) {
           return absl::EqualsIgnoreCase(type, exact);
         });
}

const std::string* FindHeader(const std::vector<HttpHeader>& headers,
                              std::string_view name) {
  for (const HttpHeader& header : headers) {
    if (absl::EqualsIgnoreCase(header.name, name)) {
      return &header.value;
    }
  }
  return nullptr;
}

class ByteStreamAdapter final : public HttpTransportCallbacks {
 public:
  ByteStreamAdapter(std::shared_ptr<ByteStreamCallbacks> callbacks,
                    uint64_t offset, std::optional<uint64_t> output_length,
                    std::optional<uint64_t> response_length, bool range_sent)
      : callbacks_(std::move(callbacks)),
        offset_(offset),
        remaining_(output_length),
        response_length_(response_length),
        range_sent_(range_sent) {}

  absl::Status OnResponse(HttpResponseHead head) override {
    if (head.status == 416) {
      return OnUnsatisfied(std::move(head));
    }
    if (head.status < 200 || head.status >= 300) {
      terminal_ = true;
      const std::string message =
          absl::StrCat("HTTP byte stream returned ", head.status);
      return callbacks_->OnError(head.status == 404 || head.status == 410
                                     ? absl::NotFoundError(message)
                                     : absl::UnavailableError(message));
    }
    if (const std::string* encoding =
            FindHeader(head.headers, "content-encoding");
        encoding != nullptr && !absl::EqualsIgnoreCase(*encoding, "identity")) {
      return Invalid("HTTP byte stream response has a content encoding");
    }
    ByteStreamInfo info;
    info.final_url = std::move(head.final_url);
    if (const std::string* type = FindHeader(head.headers, "content-type")) {
      info.content_type = *type;
    }
    const std::string* accept = FindHeader(head.headers, "accept-ranges");
    const std::string* declared_length =
        FindHeader(head.headers, "content-length");
    const bool length_trusted =
        declared_length != nullptr && IsNeverContentEncoded(info.content_type);
    info.seekable =
        head.status == 206 ||
        (accept != nullptr && absl::EqualsIgnoreCase(*accept, "bytes")) ||
        (accept == nullptr && !range_sent_ && length_trusted);
    if (head.status == 206) {
      if (absl::Status status = ValidatePartial(head, info); !status.ok()) {
        return status;
      }
    } else {
      to_skip_ = offset_;
      uint64_t size = 0;
      if (length_trusted && ParseNumber(*declared_length, size)) {
        info.size = size;
      }
    }
    absl::Status status = callbacks_->OnOpen(std::move(info));
    if (status.ok() && remaining_ == 0) {
      return FinishEarly();
    }
    return status;
  }

  absl::Status OnChunk(HttpChunk chunk) override {
    if (terminal_) {
      return absl::AbortedError("HTTP byte stream is already terminal");
    }
    const size_t size = chunk.data.span().size();
    if (expected_body_.has_value()) {
      if (received_ > *expected_body_ || size > *expected_body_ - received_) {
        return Invalid("HTTP 206 body exceeds its Content-Range");
      }
      received_ += size;
    }
    if (to_skip_ >= size) {
      to_skip_ -= size;
      return absl::OkStatus();
    }
    const auto start = static_cast<size_t>(to_skip_);
    to_skip_ = 0;
    size_t count = size - start;
    if (remaining_.has_value()) {
      count = static_cast<size_t>(std::min<uint64_t>(*remaining_, count));
      remaining_ = *remaining_ - count;
    }
    if (count == 0) {
      return absl::OkStatus();
    }
    auto data = chunk.data.Slice(start, count);
    if (!data.has_value()) {
      return absl::InternalError("could not slice HTTP byte stream data");
    }
    absl::Status status = callbacks_->OnData(
        {.data = std::move(*data), .arrival_time = chunk.arrival_time});
    if (status.ok() && remaining_ == 0) {
      return FinishEarly();
    }
    return status;
  }

  absl::Status OnComplete(HttpMetrics metrics) override {
    static_cast<void>(metrics);
    if (terminal_) {
      return absl::OkStatus();
    }
    if (expected_body_.has_value() && received_ != *expected_body_) {
      return Invalid("HTTP 206 body is shorter than its Content-Range");
    }
    terminal_ = true;
    return callbacks_->OnEnd();
  }

  absl::Status OnError(absl::Status error) override {
    if (terminal_) {
      return absl::OkStatus();
    }
    terminal_ = true;
    return callbacks_->OnError(std::move(error));
  }

 private:
  absl::Status ValidatePartial(const HttpResponseHead& head,
                               ByteStreamInfo& info) {
    const std::string* header = FindHeader(head.headers, "content-range");
    if (!range_sent_) {
      return Invalid("HTTP 206 response has an invalid Content-Range");
    }
    if (header == nullptr) {
      info.seekable = true;
      return absl::OkStatus();
    }
    const std::optional<ContentRange> range = ParseContentRange(*header);
    if (!range.has_value() || range->first != offset_) {
      return Invalid("HTTP 206 response has an invalid Content-Range");
    }
    const uint64_t span = range->last - range->first + 1;
    if (response_length_.has_value() && span > *response_length_) {
      return Invalid("HTTP 206 response exceeds the requested range");
    }
    info.seekable = true;
    info.size = range->total;
    expected_body_ = span;
    if (!remaining_.has_value() || *remaining_ > span) {
      remaining_ = span;
    }
    return absl::OkStatus();
  }

  absl::Status OnUnsatisfied(HttpResponseHead head) {
    const std::string* header = FindHeader(head.headers, "content-range");
    const std::optional<UnsatisfiedRange> range =
        header == nullptr ? std::nullopt : ParseUnsatisfiedRange(*header);
    if (!range.has_value() || !range->total.has_value() ||
        offset_ < *range->total) {
      return Invalid("HTTP 416 response has an invalid Content-Range");
    }
    ByteStreamInfo info{.seekable = true,
                        .size = range->total,
                        .content_type = {},
                        .final_url = std::move(head.final_url)};
    if (const std::string* type = FindHeader(head.headers, "content-type")) {
      info.content_type = *type;
    }
    const absl::Status status = callbacks_->OnOpen(std::move(info));
    return status.ok() ? FinishEarly() : status;
  }

  absl::Status FinishEarly() {
    terminal_ = true;
    const absl::Status status = callbacks_->OnEnd();
    return status.ok() ? absl::CancelledError("byte stream range is complete")
                       : status;
  }

  absl::Status Invalid(std::string_view message) {
    terminal_ = true;
    const absl::Status error = absl::DataLossError(message);
    const absl::Status status = callbacks_->OnError(error);
    return status.ok() ? error : status;
  }

  std::shared_ptr<ByteStreamCallbacks> callbacks_;
  uint64_t offset_;
  std::optional<uint64_t> remaining_;
  std::optional<uint64_t> response_length_;
  bool range_sent_;
  std::optional<uint64_t> expected_body_;
  uint64_t received_ = 0;
  uint64_t to_skip_ = 0;
  bool terminal_ = false;
};

class HttpByteStream final : public ByteStream {
 public:
  explicit HttpByteStream(std::unique_ptr<HttpRequestHandle> handle)
      : handle_(std::move(handle)) {}

  void Cancel() override { handle_->Cancel(); }
  absl::Status Pause() override { return handle_->Pause(); }
  absl::Status Resume() override { return handle_->Resume(); }

 private:
  std::unique_ptr<HttpRequestHandle> handle_;
};

}

std::optional<ContentRange> ParseContentRange(std::string_view value) {
  const std::optional<std::string_view> spec = ByteRangeSpec(value);
  if (!spec.has_value()) {
    return std::nullopt;
  }
  const size_t slash = spec->find('/');
  const size_t dash = spec->find('-');
  if (slash == std::string_view::npos || dash == std::string_view::npos ||
      dash > slash) {
    return std::nullopt;
  }
  ContentRange range;
  const auto total = ParseTotal(spec->substr(slash + 1));
  if (!total.has_value() || !ParseNumber(spec->substr(0, dash), range.first) ||
      !ParseNumber(spec->substr(dash + 1, slash - dash - 1), range.last) ||
      range.last < range.first ||
      (total->has_value() && range.last >= **total)) {
    return std::nullopt;
  }
  range.total = *total;
  return range;
}

std::optional<UnsatisfiedRange> ParseUnsatisfiedRange(std::string_view value) {
  const std::optional<std::string_view> spec = ByteRangeSpec(value);
  if (!spec.has_value() || !spec->starts_with("*/")) {
    return std::nullopt;
  }
  const auto total = ParseTotal(spec->substr(2));
  if (!total.has_value()) {
    return std::nullopt;
  }
  return UnsatisfiedRange{.total = *total};
}

HttpByteStreamProvider::HttpByteStreamProvider(
    std::shared_ptr<HttpTransport> transport, HttpByteStreamOptions options)
    : transport_(std::move(transport)), options_(options) {}

std::vector<std::string> HttpByteStreamProvider::Schemes() const {
  return {"http", "https"};
}

absl::StatusOr<std::unique_ptr<ByteStream>> HttpByteStreamProvider::Open(
    ByteStreamRequest request, std::shared_ptr<ByteStreamCallbacks> callbacks) {
  if (callbacks == nullptr || !(request.url.starts_with("http://") ||
                                request.url.starts_with("https://"))) {
    return absl::InvalidArgumentError(
        "HTTP byte stream requires an HTTP or HTTPS URL and callbacks");
  }
  if (request.credential.has_value()) {
    return absl::UnimplementedError(
        "HTTP byte stream credentials are not supported");
  }
  HttpRequest http;
  http.url = std::move(request.url);
  http.request_class = request.request_class;
  http.headers = std::move(request.headers);
  http.connect_timeout = options_.connect_timeout;
  http.redirects = {.max_redirects = options_.max_redirects,
                    .allow_https_downgrade = false};
  const bool zero_length = request.length == 0;
  std::optional<uint64_t> length =
      zero_length ? std::optional<uint64_t>(1) : request.length;
  if (length.has_value() &&
      request.offset > std::numeric_limits<uint64_t>::max() - (*length - 1)) {
    length = std::nullopt;
  }
  if (request.offset != 0 || request.length.has_value()) {
    http.range = ByteRange{.offset = request.offset, .length = length};
  }
  const bool range_sent = http.range.has_value();
  auto adapter = std::make_shared<ByteStreamAdapter>(
      std::move(callbacks), request.offset, request.length, length, range_sent);
  auto handle = transport_->Start(std::move(http), std::move(adapter));
  if (!handle.ok()) {
    return handle.status();
  }
  return std::unique_ptr<ByteStream>(
      std::make_unique<HttpByteStream>(std::move(*handle)));
}

}
