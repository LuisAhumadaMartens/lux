#ifndef PENUMBRA_WEB_WEBCODECS_WEB_AUDIO_SINK_H_
#define PENUMBRA_WEB_WEBCODECS_WEB_AUDIO_SINK_H_

#include <cstdint>
#include <functional>
#include <memory>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/web/webcodecs/frame_output.h"

namespace penumbra::web {

using AudioErrorCallback = std::function<void(PortError error)>;

class WebAudioSink final : public AudioSink {
 public:
  WebAudioSink(std::unique_ptr<AudioOutputDriver> driver,
               AudioErrorCallback on_error);
  WebAudioSink(const WebAudioSink&) = delete;
  WebAudioSink& operator=(const WebAudioSink&) = delete;
  ~WebAudioSink() override;

  absl::Status Start(AudioInfo format,
                     std::shared_ptr<AudioSource> audio) override;
  [[nodiscard]] absl::StatusOr<TimeDelta> GetOutputLatency() const override;
  absl::Status Stop() override;

  void Resume();
  void Pause();
  void Flush();
  [[nodiscard]] bool HasPendingFrames() const;

 private:
  class DemandHandler;

  void OnDemand(const AudioDemand& demand);
  void OnStateChanged(AudioOutputState state, std::string_view message);

  void Release();

  std::unique_ptr<AudioOutputDriver> driver_;
  AudioErrorCallback on_error_;
  std::shared_ptr<DemandHandler> handler_;
  std::shared_ptr<AudioSource> source_;
  AudioInfo format_;
  std::vector<float> scratch_;
  uint64_t epoch_ = 0;
  TimeDelta latency_ = TimeDelta::Unknown();
  bool paused_ = true;
};

}

#endif
