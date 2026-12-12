#include "penumbra/web/emscripten_media_output.h"

#include <emscripten/em_js.h>
#include <emscripten/em_macros.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/time/time.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra/web/mse/media_source_driver.h"
#include "penumbra/web/port/web_port.h"
#include "penumbra/web/webcodecs/output_path.h"

namespace penumbra::web {
namespace {

EM_JS(int, ClaimMediaOutput, (), {
  const registry = Module.LuxMediaOutputs;
  return registry ? registry.claim() : 0;
});

EM_JS(void, ReleaseMediaOutput, (int output),
      { Module.LuxMediaOutputs.release(output); });

EM_JS(int, MediaOutputSupportsType, (int output, const char* mime_type), {
  return Module.LuxMediaOutputs.isTypeSupported(output, UTF8ToString(mime_type))
             ? 1
             : 0;
});

EM_JS(int, MediaOutputSupportsChangeType, (int output),
      { return Module.LuxMediaOutputs.supportsChangeType(output) ? 1 : 0; });

EM_JS(int, MediaOutputPreferredPath, (int output),
      { return Module.LuxMediaOutputs.preferredOutputPath(output); });

EM_JS(int, MediaOutputDeviceRequiresMse, (int output),
      { return Module.LuxMediaOutputs.deviceRequiresMse(output) ? 1 : 0; });

EM_JS(void, CreateMediaSourceController, (int output, uintptr_t core),
      { Module.LuxMediaOutputs.createController(output, core); });

EM_JS(void, AddMediaSourceBuffer,
      (uintptr_t core, uint32_t track_id, const char* mime_type), {
        Module.LuxMediaOutputs.addBuffer(core, track_id,
                                         UTF8ToString(mime_type));
      });

EM_JS(void, OpenMediaSource,
      (uintptr_t core, double epoch, double timestamp_offset),
      { Module.LuxMediaOutputs.open(core, epoch, timestamp_offset); });

EM_JS(void, SetMediaSourceTimeline,
      (uintptr_t core, double duration, int has_range, double start,
       double end),
      {
        Module.LuxMediaOutputs.setTimeline(
            core, duration, has_range ? start : null, has_range ? end : null);
      });

EM_JS(void, AppendMediaSource,
      (uintptr_t core, double operation, uint32_t track_id, const uint8_t* data,
       size_t size),
      {
        Module.LuxMediaOutputs.append(core, operation, track_id,
                                      HEAPU8.slice(data, data + size));
      });

EM_JS(void, RemoveMediaSource,
      (uintptr_t core, double operation, uint32_t track_id, double start,
       double end),
      {
        Module.LuxMediaOutputs.remove(core, operation, track_id, start, end);
      });

EM_JS(void, ChangeMediaSourceType,
      (uintptr_t core, uint32_t track_id, const char* mime_type), {
        Module.LuxMediaOutputs.changeType(core, track_id,
                                          UTF8ToString(mime_type));
      });

EM_JS(void, ResetMediaSource,
      (uintptr_t core, double epoch, int has_position, double position), {
        Module.LuxMediaOutputs.reset(core, epoch,
                                     has_position ? position : null);
      });

EM_JS(void, SetMediaSourceTime, (uintptr_t core, double position),
      { Module.LuxMediaOutputs.setCurrentTime(core, position); });

EM_JS(void, SetMediaSourceRate, (uintptr_t core, double rate),
      { Module.LuxMediaOutputs.setPlaybackRate(core, rate); });

EM_JS(void, SetMediaSourcePitch, (uintptr_t core, int preserves),
      { Module.LuxMediaOutputs.setPreservesPitch(core, preserves != 0); });

EM_JS(void, SetMediaSourceVolume, (uintptr_t core, double volume),
      { Module.LuxMediaOutputs.setVolume(core, volume); });

EM_JS(void, EndMediaSource, (uintptr_t core),
      { Module.LuxMediaOutputs.endOfStream(core); });

EM_JS(void, DestroyMediaSourceController, (uintptr_t core),
      { Module.LuxMediaOutputs.destroyController(core); });

std::optional<MediaTime> FromSeconds(double seconds) {
  if (!std::isfinite(seconds) || std::fabs(seconds) > 9.0e12) {
    return std::nullopt;
  }
  return MediaTime::FromMicroseconds(std::llround(seconds * 1.0e6));
}

double ToSeconds(MediaTime time) {
  return time.is_finite() ? static_cast<double>(time.InMicroseconds()) / 1.0e6
                          : std::numeric_limits<double>::quiet_NaN();
}

class Driver final : public MediaSourceDriver {
 public:
  Driver(int output, bool supports_change_type)
      : output_(output), supports_change_type_(supports_change_type) {
    CreateMediaSourceController(output_, Core());
  }

  Driver(const Driver&) = delete;
  Driver& operator=(const Driver&) = delete;

  ~Driver() override {
    client_ = nullptr;
    DestroyMediaSourceController(Core());
  }

  [[nodiscard]] bool IsTypeSupported(
      std::string_view mime_type) const override {
    return MediaOutputSupportsType(output_, std::string(mime_type).c_str()) !=
           0;
  }

  [[nodiscard]] bool SupportsChangeType() const override {
    return supports_change_type_;
  }

  void Open(OpenRequest request, MediaSourceClient* client) override {
    client_ = client;
    for (const SourceBufferSpec& buffer : request.buffers) {
      AddMediaSourceBuffer(Core(), buffer.track_id, buffer.mime_type.c_str());
    }
    OpenMediaSource(
        Core(), static_cast<double>(request.epoch),
        static_cast<double>(request.timestamp_offset.InMicroseconds()) / 1.0e6);
  }

  void SetTimeline(const Timeline& timeline) override {
    const auto& range = timeline.seekable;
    SetMediaSourceTimeline(Core(), ToSeconds(timeline.duration),
                           range.has_value() ? 1 : 0,
                           range.has_value() ? ToSeconds(range->start) : 0.0,
                           range.has_value() ? ToSeconds(range->end) : 0.0);
  }

  void Append(uint64_t operation, uint32_t track_id,
              SharedBytes bytes) override {
    const auto span = bytes.span();
    AppendMediaSource(Core(), static_cast<double>(operation), track_id,
                      span.data(), span.size());
  }

  void Remove(uint64_t operation, uint32_t track_id, MediaTime start,
              MediaTime end) override {
    RemoveMediaSource(Core(), static_cast<double>(operation), track_id,
                      static_cast<double>(start.InMicroseconds()) / 1.0e6,
                      end.is_infinite()
                          ? INFINITY
                          : static_cast<double>(end.InMicroseconds()) / 1.0e6);
  }

  void ChangeType(uint32_t track_id, std::string mime_type) override {
    ChangeMediaSourceType(Core(), track_id, mime_type.c_str());
  }

  void Reset(SeekTicket epoch, std::optional<MediaTime> position) override {
    ResetMediaSource(
        Core(), static_cast<double>(epoch), position.has_value() ? 1 : 0,
        position.has_value()
            ? static_cast<double>(position->InMicroseconds()) / 1.0e6
            : 0.0);
  }

  void SetCurrentTime(MediaTime position) override {
    SetMediaSourceTime(Core(),
                       static_cast<double>(position.InMicroseconds()) / 1.0e6);
  }

  void SetPlaybackRate(double rate) override {
    SetMediaSourceRate(Core(), rate);
  }

  void SetPreservesPitch(bool preserves_pitch) override {
    SetMediaSourcePitch(Core(), preserves_pitch ? 1 : 0);
  }

  void SetVolume(double volume) override {
    SetMediaSourceVolume(Core(), volume);
  }

  void EndOfStream() override { EndMediaSource(Core()); }

  void Close() override {
    client_ = nullptr;
    DestroyMediaSourceController(Core());
  }

  [[nodiscard]] MediaSourceClient* client() const { return client_; }

 private:
  [[nodiscard]] uintptr_t Core() const {
    return reinterpret_cast<uintptr_t>(this);
  }

  int output_;
  bool supports_change_type_;
  MediaSourceClient* client_ = nullptr;
};

class Output final : public MediaOutput {
 public:
  explicit Output(int output) : output_(output) {}
  Output(const Output&) = delete;
  Output& operator=(const Output&) = delete;
  ~Output() override { ReleaseMediaOutput(output_); }

  [[nodiscard]] bool IsTypeSupported(
      std::string_view mime_type) const override {
    return MediaOutputSupportsType(output_, std::string(mime_type).c_str()) !=
           0;
  }

  [[nodiscard]] bool SupportsChangeType() const override {
    return MediaOutputSupportsChangeType(output_) != 0;
  }

  [[nodiscard]] OutputPathPreference PreferredOutputPath() const override {
    switch (MediaOutputPreferredPath(output_)) {
      case static_cast<int>(OutputPathPreference::kMse):
        return OutputPathPreference::kMse;
      case static_cast<int>(OutputPathPreference::kWebCodecs):
        return OutputPathPreference::kWebCodecs;
      default:
        return OutputPathPreference::kAuto;
    }
  }

  [[nodiscard]] bool DeviceRequiresMse() const override {
    return MediaOutputDeviceRequiresMse(output_) != 0;
  }

  std::unique_ptr<MediaSourceDriver> CreateDriver() override {
    return std::make_unique<Driver>(output_, SupportsChangeType());
  }

 private:
  int output_;
};

Driver* DriverFor(uintptr_t core) { return reinterpret_cast<Driver*>(core); }

std::vector<BufferedRange> Ranges(const double* pairs, size_t count) {
  std::vector<BufferedRange> ranges;
  ranges.reserve(count);
  for (size_t index = 0; index < count; ++index) {
    const auto start = FromSeconds(pairs[index * 2]);
    const auto end = FromSeconds(pairs[(index * 2) + 1]);
    if (start.has_value() && end.has_value() && *start < *end) {
      ranges.push_back({.start = *start, .end = *end});
    }
  }
  return ranges;
}

}

std::shared_ptr<MediaOutput> ClaimEmscriptenMediaOutput() {
  const int output = ClaimMediaOutput();
  if (output == 0) {
    return nullptr;
  }
  return std::make_shared<Output>(output);
}

extern "C" {

EMSCRIPTEN_KEEPALIVE void lux_web_mse_operation(uintptr_t core,
                                                double operation,
                                                uint32_t track_id, int outcome,
                                                const double* ranges,
                                                size_t count) {
  Driver* driver = DriverFor(core);
  if (driver == nullptr || driver->client() == nullptr || outcome < 0 ||
      outcome > static_cast<int>(OperationOutcome::kAborted)) {
    return;
  }
  driver->client()->OnOperation(
      {.operation = static_cast<uint64_t>(operation),
       .track_id = track_id,
       .outcome = static_cast<OperationOutcome>(outcome),
       .buffered = Ranges(ranges, count)});
}

EMSCRIPTEN_KEEPALIVE void lux_web_mse_element(
    uintptr_t core, double epoch, double observed_at, double current_time,
    int ready_state, int advancing, int seeking, int ended, double total_frames,
    double dropped_frames, double corrupted_frames, int display_width,
    int display_height, int video_height) {
  Driver* driver = DriverFor(core);
  const auto position = FromSeconds(current_time);
  if (driver == nullptr || driver->client() == nullptr ||
      !position.has_value() || ready_state < 0 ||
      ready_state > static_cast<int>(ElementReadyState::kHaveEnoughData)) {
    return;
  }
  driver->client()->OnElement(
      {.epoch = static_cast<SeekTicket>(epoch),
       .observed_at = absl::Seconds(observed_at),
       .current_time = *position,
       .ready_state = static_cast<ElementReadyState>(ready_state),
       .advancing = advancing != 0,
       .seeking = seeking != 0,
       .ended = ended != 0,
       .total_video_frames = static_cast<uint64_t>(total_frames),
       .dropped_video_frames = static_cast<uint64_t>(dropped_frames),
       .corrupted_video_frames = static_cast<uint64_t>(corrupted_frames),
       .display_width = display_width,
       .display_height = display_height,
       .video_height = video_height});
}

EMSCRIPTEN_KEEPALIVE void lux_web_mse_buffered(uintptr_t core,
                                               uint32_t track_id,
                                               const double* ranges,
                                               size_t count,
                                               double trimmed_end) {
  Driver* driver = DriverFor(core);
  if (driver == nullptr || driver->client() == nullptr) {
    return;
  }
  driver->client()->OnBufferedChanged(
      track_id, Ranges(ranges, count),
      FromSeconds(trimmed_end).value_or(MediaTime::Unknown()));
}

EMSCRIPTEN_KEEPALIVE void lux_web_mse_streaming(uintptr_t core, int streaming) {
  Driver* driver = DriverFor(core);
  if (driver != nullptr && driver->client() != nullptr) {
    driver->client()->OnStreamingChanged(streaming != 0);
  }
}

EMSCRIPTEN_KEEPALIVE void lux_web_mse_error(uintptr_t core, int kind,
                                            const char* message) {
  Driver* driver = DriverFor(core);
  if (driver == nullptr || driver->client() == nullptr || kind < 0 ||
      kind > static_cast<int>(ElementErrorKind::kSourceClosed)) {
    return;
  }
  driver->client()->OnElementError(
      {.kind = static_cast<ElementErrorKind>(kind),
       .message = message == nullptr ? std::string() : std::string(message)});
}
}

}
