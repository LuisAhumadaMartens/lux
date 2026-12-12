#include <emscripten/em_asm.h>
#include <emscripten/em_js.h>
#include <emscripten/em_macros.h>

#include <cstdint>
#include <memory>
#include <string>
#include <utility>

#include "absl/status/status.h"
#include "absl/time/time.h"
#include "penumbra/interface/http_transport.h"
#include "penumbra/web/fetch_http_transport.h"

namespace {

EM_JS(void, NotifyCompletion, (double start, double end),
      { Module.onTransportTestEvent(start, end); });

struct Result final : penumbra::HttpTransportCallbacks {
  Result() = default;
  Result(const Result&) = delete;
  Result& operator=(const Result&) = delete;
  Result(Result&&) = delete;
  Result& operator=(Result&&) = delete;

  int responses = 0;
  uint64_t bytes = 0;
  uint64_t completed_bytes = 0;
  int completions = 0;
  int errors = 0;

  ~Result() override {
    EM_ASM({ Module.onTransportTestDestroyed(); });
  }

  absl::Status OnResponse(penumbra::HttpResponseHead head) override {
    static_cast<void>(head);
    ++responses;
    Notify();
    return absl::OkStatus();
  }

  absl::Status OnChunk(penumbra::HttpChunk chunk) override {
    bytes += chunk.data.size();
    Notify();
    return absl::OkStatus();
  }

  absl::Status OnComplete(penumbra::HttpMetrics metrics) override {
    completed_bytes = metrics.body_bytes;
    ++completions;
    const auto& interval = metrics.network_interval;
    const double start =
        interval ? absl::ToDoubleMilliseconds(interval->start) : -1.0;
    const double end =
        interval ? absl::ToDoubleMilliseconds(interval->end) : -1.0;
    NotifyCompletion(start, end);
    return absl::OkStatus();
  }

  absl::Status OnError(absl::Status error) override {
    static_cast<void>(error);
    ++errors;
    Notify();
    return absl::OkStatus();
  }

  static void Notify() {
    EM_ASM({ Module.onTransportTestEvent(); });
  }
};

struct Request {
  std::shared_ptr<Result> result;
  std::shared_ptr<penumbra::web::FetchHttpTransport> transport;
  std::unique_ptr<penumbra::HttpRequestHandle> handle;
};
}

extern "C" {

EMSCRIPTEN_KEEPALIVE Request* FetchTestStart(const char* url) {
  auto transport = penumbra::web::FetchHttpTransport::Create();
  if (!transport.ok()) {
    return nullptr;
  }
  auto request = std::make_unique<Request>();
  request->transport = std::move(*transport);
  request->result = std::make_shared<Result>();
  penumbra::HttpRequest http_request;
  http_request.url = url;
  auto handle =
      request->transport->Start(std::move(http_request), request->result);
  if (!handle.ok()) {
    return nullptr;
  }
  request->handle = std::move(*handle);
  return request.release();
}

EMSCRIPTEN_KEEPALIVE int FetchTestResponses(const Request* request) {
  return request->result->responses;
}

EMSCRIPTEN_KEEPALIVE int FetchTestBytes(const Request* request) {
  return static_cast<int>(request->result->bytes);
}

EMSCRIPTEN_KEEPALIVE int FetchTestCompletedBytes(const Request* request) {
  return static_cast<int>(request->result->completed_bytes);
}

EMSCRIPTEN_KEEPALIVE int FetchTestCompletions(const Request* request) {
  return request->result->completions;
}

EMSCRIPTEN_KEEPALIVE int FetchTestErrors(const Request* request) {
  return request->result->errors;
}

EMSCRIPTEN_KEEPALIVE void FetchTestDestroy(Request* request) {
  const std::unique_ptr<Request> owner(request);
}
}

int main() { return 0; }
