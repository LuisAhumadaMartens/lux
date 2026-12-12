#ifndef PENUMBRA_WEB_PORT_WEB_PORT_H_
#define PENUMBRA_WEB_PORT_WEB_PORT_H_

#include <functional>
#include <memory>
#include <string_view>

#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "penumbra/interface/http_transport.h"
#include "penumbra/interface/port.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/task_runner.h"
#include "penumbra/web/mse/fragment_muxer.h"
#include "penumbra/web/mse/media_source_driver.h"
#include "penumbra/web/mse/mse_player.h"
#include "penumbra/web/port/http_byte_stream_provider.h"
#include "penumbra/web/webcodecs/frame_output.h"
#include "penumbra/web/webcodecs/output_path.h"

namespace penumbra::web {

class MediaOutput {
 public:
  virtual ~MediaOutput() = default;
  [[nodiscard]] virtual bool IsTypeSupported(
      std::string_view mime_type) const = 0;
  [[nodiscard]] virtual bool SupportsChangeType() const = 0;
  virtual std::unique_ptr<MediaSourceDriver> CreateDriver() = 0;
  [[nodiscard]] virtual OutputPathPreference PreferredOutputPath() const {
    return OutputPathPreference::kAuto;
  }
  [[nodiscard]] virtual bool DeviceRequiresMse() const { return false; }
};

struct WebPortOptions {
  std::shared_ptr<MediaOutput> output;
  std::shared_ptr<FrameOutput> frame_output;
  std::shared_ptr<HttpTransport> transport;
  std::function<absl::Duration()> now;
  std::function<void(LogLevel, std::string_view)> log;
  BufferBudgets buffer_budgets;
  MsePlayerOptions mse;
  HttpByteStreamOptions http;
  std::shared_ptr<FragmentMuxerFactory> muxers;
};

[[nodiscard]] absl::StatusOr<std::unique_ptr<Port>> CreateWebPort(
    WebPortOptions options);

}

#endif
