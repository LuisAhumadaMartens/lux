#ifndef PENUMBRA_DESKTOP_DESKTOP_PORT_H_
#define PENUMBRA_DESKTOP_DESKTOP_PORT_H_

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "absl/status/statusor.h"
#include "penumbra/desktop/desktop_window_control.h"
#include "penumbra/desktop/srt_byte_stream_provider.h"
#include "penumbra/desktop/video/ambient_fill.h"
#include "penumbra/desktop/video/overlay_frame.h"
#include "penumbra/desktop/video/presenter_selection.h"
#include "penumbra/desktop/video/surface_path.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/decoder_types.h"
#include "penumbra/interface/http_transport.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/task_runner.h"

namespace penumbra::desktop {

class AvSyncCapture;
class CaptionAppearanceSource;

struct DesktopDeviceProfile {
  std::string os_version;
  std::string device_model;
  std::string gpu_vendor;
  std::string gpu_device;
  std::string driver_version;
};

struct DesktopPortOptions {
  bool headless = false;
  PresenterPreference presenter_preference = PresenterPreference::kAuto;
  AmbientFillOptions ambient = {};
  DisplayBox headless_display = DisplayBox{};
  std::shared_ptr<AvSyncCapture> av_sync_capture;
  std::shared_ptr<OverlaySource> av_sync_overlay;
  std::string audio_output_device;
  int32_t video_threads = 0;
  bool av1_apply_film_grain = true;
  int32_t av1_max_frame_delay = 0;
  int32_t av1_operating_point = 0;
  std::vector<std::string> disabled_decoders;
  int32_t max_video_height = 0;
  DecoderSettings decoder_settings;
  int64_t http_connect_timeout_ms = 10000;
  int64_t http_read_timeout_ms = 20000;
  int32_t http_max_redirects = 20;
  std::string http_user_agent;
  bool http_allow_https_to_http_redirect = false;
  std::string udp_multicast_interface;
  std::string udp_multicast_source_filter;
  int64_t udp_receive_buffer_bytes = 2097152;
  int64_t udp_jitter_buffer_ms = 200;
  int64_t rtmp_connect_timeout_ms = 10000;
  int64_t rtsp_connect_timeout_ms = 10000;
  int64_t rtsp_jitter_buffer_ms = 200;
  SrtProviderOptions srt;
  BufferBudgets buffer_budgets;
  std::optional<std::string> ca_bundle_path;
  std::shared_ptr<HttpTransport> http_transport;
  std::function<absl::StatusOr<std::unique_ptr<AudioSink>>()>
      audio_sink_factory;
  std::function<absl::StatusOr<std::unique_ptr<VideoSink>>(OutputMode)>
      video_sink_factory;
  DesktopDeviceProfile device;
};

struct DesktopDecodeStatistics {
  std::string video_decoder;
  DecoderKind video_decoder_kind = DecoderKind::kBundledSoftware;
  SurfacePathCounters surface_paths;
};

[[nodiscard]] absl::StatusOr<std::unique_ptr<Port>> CreatePort(
    DesktopPortOptions options = {});
[[nodiscard]] std::optional<DesktopDecodeStatistics> GetDesktopDecodeStatistics(
    const Port& port);
[[nodiscard]] absl::StatusOr<std::unique_ptr<Port>> CreatePort(
    DesktopPortOptions options,
    std::unique_ptr<CaptionAppearanceSource> caption_appearance);
[[nodiscard]] DesktopWindowControl* GetDesktopWindowControl(Port& port);

absl::Status SetControlTaskRunnerForTesting(
    Port& port, std::shared_ptr<ControlTaskRunner> control);
absl::Status SetMonotonicClockForTesting(
    Port& port, std::function<int64_t()> monotonic_micros);
absl::Status InjectPlayerErrorForTesting(Player& player, PortError error);
void SetDefaultAudioSinkFactoryForTesting(
    std::function<absl::StatusOr<std::unique_ptr<AudioSink>>()> factory);
void SetDefaultVideoSinkFactoryForTesting(
    std::function<absl::StatusOr<std::unique_ptr<VideoSink>>(OutputMode)>
        factory);

}

#endif
