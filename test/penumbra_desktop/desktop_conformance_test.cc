#include <cstddef>
#include <cstdint>
#include <fstream>
#include <ios>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "http_test_server.h"
#include "penumbra/desktop/desktop_port.h"
#include "penumbra/desktop/video/presentation_timing.h"
#include "penumbra/interface/port.h"
#include "penumbra/interface/task_runner.h"
#include "penumbra_conformance/conformance.h"
#include "penumbra_conformance/port_harness.h"

namespace penumbra::desktop::test {
namespace {

class DesktopHarness final : public conformance::PortHarness {
 public:
  explicit DesktopHarness(std::shared_ptr<ControlTaskRunner> control) {
    auto result = CreatePort({.headless = true,
                              .av_sync_capture = {},
                              .display_rate_match = DisplayRateMatch::kSeamless,
                              .audio_output_device = {},
                              .video_threads = 0,
                              .av1_apply_film_grain = true,
                              .av1_max_frame_delay = 0,
                              .av1_operating_point = 0,
                              .disabled_decoders = {},
                              .max_video_height = 0,
                              .decoder_settings = {},
                              .http_connect_timeout_ms = 10000,
                              .http_read_timeout_ms = 20000,
                              .http_max_redirects = 20,
                              .http_user_agent = {},
                              .http_allow_https_to_http_redirect = false,
                              .buffer_budgets = {},
                              .ca_bundle_path = {},
                              .audio_sink_factory = {},
                              .video_sink_factory = {}});
    if (result.ok()) {
      port_ = std::move(*result);
      static_cast<void>(
          SetControlTaskRunnerForTesting(*port_, std::move(control)));
    }
  }

  Port& UnderTest() override { return *port_; }

  absl::StatusOr<std::string> ServeHttp(
      const conformance::HttpFixture& fixture) override {
    const bool unreachable = fixture.unreachable;
    auto server = HttpTestServer::Start(
        false, [fixture = conformance::HttpFixture(fixture)](
                   ServerConnection& connection, const ServerRequest& request) {
          static_cast<void>(request);
          size_t length = 0;
          for (const std::string& chunk : fixture.chunks) {
            length += chunk.size();
          }
          if (!SendHead(connection, fixture.status,
                        {{.name = "Content-Type",
                          .value = "application/octet-stream"},
                         {.name = "Content-Length",
                          .value = absl::StrCat(length)}})) {
            return;
          }
          for (const std::string& chunk : fixture.chunks) {
            if (!connection.Open() || !connection.Write(chunk)) {
              return;
            }
          }
        });
    if (!server.ok()) {
      return server.status();
    }
    std::string url = absl::StrCat((*server)->BaseUrl(), "/fixture");
    if (unreachable) {
      (*server)->Stop();
    } else {
      servers_.push_back(std::move(*server));
    }
    return url;
  }

  absl::StatusOr<conformance::FallbackClip> LoadFallbackClip() override {
    const std::string name = "h264_mp3.avi";
    std::ifstream file(absl::StrCat(LUX_FALLBACK_FIXTURE_DIR, "/", name),
                       std::ios::binary);
    if (!file.good()) {
      return absl::NotFoundError("the fallback demuxer clip is missing");
    }
    return conformance::FallbackClip{
        .bytes = std::vector<uint8_t>(std::istreambuf_iterator<char>(file),
                                      std::istreambuf_iterator<char>()),
        .name_hint = name};
  }

 private:
  std::vector<std::unique_ptr<HttpTestServer>> servers_;
  std::unique_ptr<Port> port_;
};

const std::vector<conformance::PortCase>& Cases() {
  static const std::vector<conformance::PortCase> cases = {
      {.name = "desktop",
       .factory =
           [](std::shared_ptr<ControlTaskRunner> control) {
             return std::make_unique<DesktopHarness>(std::move(control));
           },
       .capabilities = {conformance::Capability::kTextureOutput,
                        conformance::Capability::kComponents,
                        conformance::Capability::kHttpFixture,
                        conformance::Capability::kFallbackDemuxer},
       .capability_query_budget = absl::Milliseconds(1)}};
  return cases;
}

}

LUX_INSTANTIATE_PORT_CONFORMANCE(DesktopConformance, Cases());

}
