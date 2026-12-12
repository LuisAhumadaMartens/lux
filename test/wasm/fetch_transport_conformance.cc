#include <emscripten/em_js.h>
#include <emscripten/em_macros.h>
#include <emscripten/emscripten.h>

#include <cstddef>
#include <cstdlib>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "gtest/gtest.h"
#include "penumbra/interface/port.h"
#include "penumbra/interface/task_runner.h"
#include "penumbra/web/fetch_http_transport.h"
#include "penumbra/web/port/web_port.h"
#include "penumbra_conformance/conformance.h"
#include "penumbra_conformance/port_harness.h"

namespace penumbra::conformance {
namespace {

EM_ASYNC_JS(char*, RegisterHttpFixture,
            (int status, const char* bytes, size_t size, bool unreachable), {
              const url = await Module.registerHttpFixture(
                  status, Array.from(HEAPU8.subarray(bytes, bytes + size)),
                  Boolean(unreachable));
              return stringToNewUTF8(url);
            });

class BrowserHarness final : public PortHarness {
 public:
  explicit BrowserHarness(std::unique_ptr<Port> port)
      : port_(std::move(port)) {}

  Port& UnderTest() override { return *port_; }

  absl::StatusOr<std::string> ServeHttp(const HttpFixture& fixture) override {
    std::string body;
    for (const auto& chunk : fixture.chunks) {
      body.append(chunk);
    }
    const std::unique_ptr<char, decltype(&std::free)> url(
        RegisterHttpFixture(fixture.status, body.data(), body.size(),
                            fixture.unreachable),
        std::free);
    if (url == nullptr) {
      return absl::UnavailableError("could not register the HTTP fixture");
    }
    return std::string(url.get());
  }

 private:
  std::unique_ptr<Port> port_;
};

std::unique_ptr<PortHarness> MakeHarness(
    [[maybe_unused]] const std::shared_ptr<ControlTaskRunner>& control) {
  auto transport = web::FetchHttpTransport::Create();
  if (!transport.ok()) {
    ADD_FAILURE() << transport.status();
    return nullptr;
  }
  web::WebPortOptions options;
  options.transport = std::move(*transport);
  options.now = [] { return absl::Milliseconds(emscripten_get_now()); };
  auto port = web::CreateWebPort(std::move(options));
  if (!port.ok()) {
    ADD_FAILURE() << port.status();
    return nullptr;
  }
  return std::make_unique<BrowserHarness>(std::move(*port));
}

const std::vector<PortCase>& Cases() {
  static const std::vector<PortCase> cases = {
      {.name = "Browser",
       .factory = MakeHarness,
       .capabilities = {Capability::kHttpFixture,
                        Capability::kCoarseHttpTiming},
       .capability_query_budget = absl::Milliseconds(1)}};
  return cases;
}

LUX_PORT_CONFORMANCE_INSTANTIATE_ONE(TransportConformance, BrowserFetch,
                                     Cases());

}
}

extern "C" EMSCRIPTEN_KEEPALIVE int RunTransportConformance() {
  testing::InitGoogleTest();
  return RUN_ALL_TESTS();
}
