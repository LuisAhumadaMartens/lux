#ifndef PENUMBRA_WEB_PORT_HTTP_BYTE_STREAM_PROVIDER_H_
#define PENUMBRA_WEB_PORT_HTTP_BYTE_STREAM_PROVIDER_H_

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "penumbra/interface/http_transport.h"
#include "penumbra/interface/stream_provider.h"

namespace penumbra::web {

struct ContentRange {
  uint64_t first = 0;
  uint64_t last = 0;
  std::optional<uint64_t> total;
};

struct UnsatisfiedRange {
  std::optional<uint64_t> total;
};

[[nodiscard]] std::optional<ContentRange> ParseContentRange(
    std::string_view value);

[[nodiscard]] std::optional<UnsatisfiedRange> ParseUnsatisfiedRange(
    std::string_view value);

struct HttpByteStreamOptions {
  absl::Duration connect_timeout = absl::Seconds(10);
  int max_redirects = 20;
};

class HttpByteStreamProvider final : public ByteStreamProvider {
 public:
  HttpByteStreamProvider(std::shared_ptr<HttpTransport> transport,
                         HttpByteStreamOptions options);

  [[nodiscard]] std::vector<std::string> Schemes() const override;
  absl::StatusOr<std::unique_ptr<ByteStream>> Open(
      ByteStreamRequest request,
      std::shared_ptr<ByteStreamCallbacks> callbacks) override;

 private:
  std::shared_ptr<HttpTransport> transport_;
  HttpByteStreamOptions options_;
};

}

#endif
