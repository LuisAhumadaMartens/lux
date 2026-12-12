#include "penumbra/interface/default_port.h"

#include <emscripten/em_js.h>
#include <emscripten/emscripten.h>

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/port.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/web/emscripten_frame_output.h"
#include "penumbra/web/emscripten_media_output.h"
#include "penumbra/web/fetch_http_transport.h"
#include "penumbra/web/port/web_port.h"

namespace penumbra {
namespace {

EM_JS(void, LogWebPortMessage, (int error, const char* message), {
  const text = UTF8ToString(message);
  if (error)
    console.error(text);
  else
    console.warn(text);
});

}

absl::StatusOr<std::unique_ptr<Port>> CreateDefaultPort(
    bool headless, const std::optional<std::string>& ca_bundle_path,
    DisplayBox headless_display) {
  static_cast<void>(headless);
  static_cast<void>(headless_display);
  if (ca_bundle_path.has_value()) {
    return absl::InvalidArgumentError("the browser owns the certificate store");
  }
  auto transport = web::FetchHttpTransport::Create();
  if (!transport.ok()) {
    return transport.status();
  }
  web::WebPortOptions options;
  options.output = web::ClaimEmscriptenMediaOutput();
  options.frame_output = web::ClaimEmscriptenFrameOutput();
  options.transport = *std::move(transport);
  options.now = [] { return absl::Milliseconds(emscripten_get_now()); };
  options.log = [](LogLevel level, std::string_view message) {
    if (level >= LogLevel::kWarning) {
      LogWebPortMessage(level == LogLevel::kError ? 1 : 0,
                        std::string(message).c_str());
    }
  };
  return web::CreateWebPort(std::move(options));
}

}
