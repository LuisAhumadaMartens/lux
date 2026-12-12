#include "penumbra/web/emscripten_frame_output.h"

#include <emscripten/em_js.h>
#include <emscripten/em_macros.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/web/webcodecs/frame_output.h"

namespace penumbra::web {
namespace {

enum class Operation : int {
  kClaim = 0,
  kRelease = 1,
  kCloseFrame = 2,
  kOpenFrames = 3,
  kCreateCodec = 4,
  kFlush = 5,
  kReset = 6,
  kQueueSize = 7,
  kDestroyCodec = 8,
  kSupportsCodec = 9,
  kCreateCanvas = 10,
  kStartCanvas = 11,
  kDrawCanvas = 12,
  kClearCanvas = 13,
  kStopCanvas = 14,
  kDestroyCanvas = 15,
  kCreateAudio = 16,
  kOpenAudio = 17,
  kResumeAudio = 18,
  kDiscardAudio = 19,
  kCloseAudio = 20,
  kDestroyAudio = 21,
};

EM_JS(int, FrameCall, (int op, uint32_t a, uint32_t b, uint32_t c, uint32_t d),
      {
        const r = Module.LuxFrameOutputs;
        return r ? r.invoke(op, a, b, c, d) : 0;
      });

int Call(Operation operation, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0,
         uint32_t d = 0) {
  return FrameCall(static_cast<int>(operation), a, b, c, d);
}

EM_JS(double, ConfigureCodec,
      (uint32_t core, const char* codec, const uint8_t* description,
       size_t size, int coded_w, int coded_h, int display_w, int display_h,
       int rate, int channels, int hardware),
      {
        return Module.LuxFrameOutputs.configureRaw(
            core, codec, description, size, coded_w, coded_h, display_w,
            display_h, rate, channels, hardware);
      });

EM_JS(int, DecodeChunk,
      (uint32_t core, double timestamp_us, double duration_us, int key,
       const uint8_t* data, size_t size),
      {
        return Module.LuxFrameOutputs.decodeRaw(core, timestamp_us, duration_us,
                                                key, data, size);
      });

EM_JS(int, WriteAudioSamples,
      (uint32_t core, double epoch, const float* samples, size_t count), {
        return Module.LuxFrameOutputs.writeAudioRaw(core >>> 0, epoch,
                                                    samples >>> 0, count >>> 0);
      });

EM_JS(double, ReadAudioContextTime, (uint32_t core),
      { return Module.LuxFrameOutputs.audioContextTime(core >>> 0); });

int KindOf(StreamType type) { return type == StreamType::kVideo ? 0 : 1; }

absl::Status StatusOfDecode(int status) {
  switch (status) {
    case 0:
      return absl::OkStatus();
    case 1:
      return absl::InvalidArgumentError("the browser rejected the chunk");
    case 2:
      return absl::FailedPreconditionError("the codec is not configured");
    default:
      return absl::InternalError("the browser failed to queue the chunk");
  }
}

enum class Event : int {
  kConfigured = 0,
  kVideoFrame = 1,
  kAudioData = 2,
  kDequeue = 3,
  kFlushed = 4,
  kFault = 5,
};

class Codec final : public CodecDriver {
 public:
  Codec(std::shared_ptr<FrameOutput> output, uint32_t output_id,
        StreamType type, std::shared_ptr<CodecDriverSink> sink)
      : output_(std::move(output)), sink_(std::move(sink)) {
    static thread_local uint32_t last_id = 0;
    do {
      ++last_id;
    } while (last_id == 0 || Find(last_id) != nullptr);
    core_ = last_id;
    next_ = first;
    first = this;
    Call(Operation::kCreateCodec, output_id,
         static_cast<uint32_t>(KindOf(type)), core_);
  }

  Codec(const Codec&) = delete;
  Codec& operator=(const Codec&) = delete;

  ~Codec() override { Close(); }

  absl::StatusOr<uint64_t> Configure(
      const CodecConfiguration& configuration) override {
    if (closed_) {
      return absl::FailedPreconditionError("the codec is closed");
    }
    const double number = ConfigureCodec(
        core_, configuration.codec.c_str(), configuration.description.data(),
        configuration.description.size(), configuration.coded_width,
        configuration.coded_height, configuration.display_width,
        configuration.display_height, configuration.sample_rate,
        configuration.channel_count,
        static_cast<int>(configuration.hardware_acceleration));
    if (!(number >= 1.0)) {
      return absl::InvalidArgumentError(
          "the browser cannot configure this codec");
    }
    return static_cast<uint64_t>(number);
  }

  absl::Status Decode(const EncodedChunk& chunk) override {
    if (closed_) {
      return absl::FailedPreconditionError("the codec is closed");
    }
    return StatusOfDecode(
        DecodeChunk(core_, static_cast<double>(chunk.timestamp_us),
                    chunk.duration_us.has_value()
                        ? static_cast<double>(*chunk.duration_us)
                        : std::numeric_limits<double>::quiet_NaN(),
                    chunk.key ? 1 : 0, chunk.data.data(), chunk.data.size()));
  }

  void Flush() override {
    if (!closed_) {
      Call(Operation::kFlush, core_);
    }
  }

  void Reset() override {
    if (!closed_) {
      Call(Operation::kReset, core_);
    }
  }

  [[nodiscard]] size_t DecodeQueueSize() const override {
    if (closed_) {
      return 0;
    }
    const int size = Call(Operation::kQueueSize, core_);
    return size > 0 ? static_cast<size_t>(size) : 0;
  }

  void Close() override {
    if (closed_) {
      return;
    }
    closed_ = true;
    auto** entry = &first;
    while (*entry != nullptr && *entry != this) {
      entry = &(*entry)->next_;
    }
    if (*entry == this) {
      *entry = next_;
    }
    Call(Operation::kDestroyCodec, core_);
    output_ = nullptr;
    sink_ = nullptr;
  }

  [[nodiscard]] std::shared_ptr<CodecDriverSink> Sink() const { return sink_; }
  [[nodiscard]] FrameOutput& Owner() const { return *output_; }

  [[nodiscard]] static const Codec* Find(uint32_t core) {
    for (const auto* codec = first; codec != nullptr; codec = codec->next_) {
      if (codec->core_ == core) {
        return codec;
      }
    }
    return nullptr;
  }

 private:
  inline static thread_local Codec* first = nullptr;
  std::shared_ptr<FrameOutput> output_;
  bool closed_ = false;
  std::shared_ptr<CodecDriverSink> sink_;
  uint32_t core_ = 0;
  Codec* next_ = nullptr;
};

enum class CanvasEvent : int { kTick = 0, kContextRestored = 1 };

class Canvas final : public CanvasDriver {
 public:
  explicit Canvas(std::shared_ptr<FrameOutput> output)
      : output_(std::move(output)) {
    static thread_local uint32_t last_id = 0;
    do {
      ++last_id;
    } while (last_id == 0 || Find(last_id) != nullptr);
    core_ = last_id;
    next_ = first;
    first = this;
  }

  Canvas(const Canvas&) = delete;
  Canvas& operator=(const Canvas&) = delete;

  ~Canvas() override {
    auto** entry = &first;
    while (*entry != nullptr && *entry != this) {
      entry = &(*entry)->next_;
    }
    if (*entry == this) {
      *entry = next_;
    }
    Call(Operation::kDestroyCanvas, core_);
  }

  [[nodiscard]] bool Create(uint32_t output_id) const {
    return Call(Operation::kCreateCanvas, output_id, core_) != 0;
  }

  absl::Status Start(std::shared_ptr<CanvasDriverSink> sink) override {
    if (sink == nullptr) {
      return absl::InvalidArgumentError("the canvas needs an event sink");
    }
    if (sink_ != nullptr) {
      return absl::FailedPreconditionError("the canvas is already started");
    }
    if (Call(Operation::kStartCanvas, core_) == 0) {
      return absl::UnavailableError("the browser cannot start the canvas");
    }
    sink_ = std::move(sink);
    return absl::OkStatus();
  }

  absl::Status Draw(const DrawRequest& request) override {
    if (sink_ == nullptr) {
      return absl::FailedPreconditionError("the canvas is stopped");
    }
    if (request.frame == 0 || request.display_width <= 0 ||
        request.display_height <= 0) {
      return absl::InvalidArgumentError("the canvas draw request is invalid");
    }
    if (Call(Operation::kDrawCanvas, core_, request.frame,
             static_cast<uint32_t>(request.display_width),
             static_cast<uint32_t>(request.display_height)) == 0) {
      return absl::UnavailableError("the browser cannot draw the frame");
    }
    return absl::OkStatus();
  }

  void Clear() override { Call(Operation::kClearCanvas, core_); }

  void Stop() override {
    sink_.reset();
    Call(Operation::kStopCanvas, core_);
  }

  [[nodiscard]] std::shared_ptr<CanvasDriverSink> Sink() const { return sink_; }

  [[nodiscard]] static const Canvas* Find(uint32_t core) {
    for (const auto* canvas = first; canvas != nullptr;
         canvas = canvas->next_) {
      if (canvas->core_ == core) {
        return canvas;
      }
    }
    return nullptr;
  }

 private:
  inline static thread_local Canvas* first = nullptr;
  std::shared_ptr<FrameOutput> output_;
  std::shared_ptr<CanvasDriverSink> sink_;
  uint32_t core_ = 0;
  Canvas* next_ = nullptr;
};

class AudioOutput final : public AudioOutputDriver {
 public:
  explicit AudioOutput(std::shared_ptr<FrameOutput> output)
      : output_(std::move(output)) {
    static thread_local uint32_t last_id = 0;
    do {
      ++last_id;
    } while (last_id == 0 || Find(last_id) != nullptr);
    core_ = last_id;
    next_ = first;
    first = this;
  }

  AudioOutput(const AudioOutput&) = delete;
  AudioOutput& operator=(const AudioOutput&) = delete;

  ~AudioOutput() override {
    auto** entry = &first;
    while (*entry != nullptr && *entry != this) {
      entry = &(*entry)->next_;
    }
    if (*entry == this) {
      *entry = next_;
    }
    Call(Operation::kDestroyAudio, core_);
  }

  [[nodiscard]] bool Create(uint32_t output) const {
    return Call(Operation::kCreateAudio, output, core_) != 0;
  }

  absl::Status Open(const AudioOutputFormat& format,
                    std::shared_ptr<AudioOutputSink> sink) override {
    if (sink == nullptr || format.sample_rate <= 0 ||
        format.channel_count <= 0) {
      return absl::InvalidArgumentError(
          "the audio output needs a valid format and an event sink");
    }
    if (sink_ != nullptr) {
      return absl::FailedPreconditionError("the audio output is already open");
    }
    ++epoch_;
    if (Call(Operation::kOpenAudio, core_,
             static_cast<uint32_t>(format.sample_rate),
             static_cast<uint32_t>(format.channel_count), epoch_) == 0) {
      return absl::UnavailableError("the browser cannot open the audio output");
    }
    channels_ = static_cast<size_t>(format.channel_count);
    sink_ = std::move(sink);
    state_ = AudioOutputState::kSuspended;
    return absl::OkStatus();
  }

  void Resume() override {
    if (state_ == AudioOutputState::kClosed ||
        state_ == AudioOutputState::kRunning) {
      return;
    }
    if (Call(Operation::kResumeAudio, core_) != 0) {
      NotifyState(
          AudioOutputState::kNotAllowed,
          "the browser did not allow audio to start without a user gesture");
    }
  }

  absl::Status Write(uint64_t epoch,
                     std::span<const float> interleaved) override {
    if (state_ == AudioOutputState::kClosed) {
      return absl::FailedPreconditionError("the audio output is closed");
    }
    if (epoch != epoch_) {
      return absl::OkStatus();
    }
    if (interleaved.size() % channels_ != 0) {
      return absl::InvalidArgumentError(
          "the audio output needs whole interleaved frames");
    }
    if (WriteAudioSamples(core_, static_cast<double>(epoch_),
                          interleaved.data(), interleaved.size()) == 0) {
      return absl::UnavailableError(
          "the browser cannot write the audio samples");
    }
    return absl::OkStatus();
  }

  uint64_t Discard() override {
    if (state_ != AudioOutputState::kClosed) {
      ++epoch_;
      Call(Operation::kDiscardAudio, core_, epoch_);
    }
    return epoch_;
  }

  [[nodiscard]] double ContextTime() const override {
    return state_ == AudioOutputState::kClosed ? 0.0
                                               : ReadAudioContextTime(core_);
  }

  [[nodiscard]] AudioOutputState State() const override { return state_; }

  void Close() override {
    if (sink_ != nullptr) {
      sink_.reset();
      state_ = AudioOutputState::kClosed;
      Call(Operation::kCloseAudio, core_);
    }
  }

  void DeliverDemand(const AudioDemand& demand) const {
    auto sink = sink_;
    if (sink != nullptr && state_ != AudioOutputState::kClosed &&
        demand.epoch == epoch_) {
      sink->OnDemand(demand);
    }
  }

  void NotifyState(AudioOutputState state, std::string_view message) {
    auto sink = sink_;
    if (sink != nullptr) {
      state_ = state;
      sink->OnStateChanged(state, message);
    }
  }

  [[nodiscard]] static AudioOutput* Find(uint32_t core) {
    for (auto* audio = first; audio != nullptr; audio = audio->next_) {
      if (audio->core_ == core) {
        return audio;
      }
    }
    return nullptr;
  }

 private:
  inline static thread_local AudioOutput* first = nullptr;
  std::shared_ptr<FrameOutput> output_;
  std::shared_ptr<AudioOutputSink> sink_;
  AudioOutputState state_ = AudioOutputState::kClosed;
  size_t channels_ = 0;
  uint32_t epoch_ = 0;
  uint32_t core_ = 0;
  AudioOutput* next_ = nullptr;
};

class Output final : public FrameOutput,
                     public std::enable_shared_from_this<Output> {
 public:
  explicit Output(uint32_t output) : output_(output) {}
  Output(const Output&) = delete;
  Output& operator=(const Output&) = delete;
  ~Output() override { Call(Operation::kRelease, output_); }

  [[nodiscard]] CodecSupport SupportsCodec(
      StreamType type, std::string_view codec) const override {
    if (type == StreamType::kText) {
      return CodecSupport::kUnsupported;
    }
    const std::string name(codec);
    switch (Call(
        Operation::kSupportsCodec, output_, static_cast<uint32_t>(KindOf(type)),
        static_cast<uint32_t>(reinterpret_cast<uintptr_t>(name.c_str())))) {
      case 0:
        return CodecSupport::kUnsupported;
      case 1:
        return CodecSupport::kSupported;
      default:
        return CodecSupport::kUnknown;
    }
  }

  absl::StatusOr<std::unique_ptr<CodecDriver>> CreateCodecDriver(
      StreamType type, std::shared_ptr<CodecDriverSink> sink) override {
    if (type == StreamType::kText || sink == nullptr) {
      return absl::InvalidArgumentError(
          "a codec driver needs an audio or video stream and a sink");
    }
    return std::make_unique<Codec>(shared_from_this(), output_, type,
                                   std::move(sink));
  }

  absl::StatusOr<std::unique_ptr<CanvasDriver>> CreateCanvasDriver() override {
    auto canvas = std::make_unique<Canvas>(shared_from_this());
    if (!canvas->Create(output_)) {
      return absl::UnavailableError("no browser canvas was offered");
    }
    return canvas;
  }

  absl::StatusOr<std::unique_ptr<AudioOutputDriver>> CreateAudioOutputDriver()
      override {
    auto audio = std::make_unique<AudioOutput>(shared_from_this());
    if (!audio->Create(output_)) {
      return absl::UnavailableError("no browser audio output is available");
    }
    return audio;
  }

  void CloseFrame(uint32_t frame) noexcept override {
    Call(Operation::kCloseFrame, output_, frame);
  }

  [[nodiscard]] size_t OpenFrames() const override {
    const int count = Call(Operation::kOpenFrames, output_);
    return count > 0 ? static_cast<size_t>(count) : 0;
  }

 private:
  uint32_t output_;
};

constexpr double kMaxSafeInteger = 9007199254740991.0;

bool IsInteger(double value, double lower, double upper) {
  return value >= lower && value <= upper && std::trunc(value) == value;
}

bool IsTimestamp(double value) {
  return IsInteger(value, -kMaxSafeInteger, kMaxSafeInteger);
}

bool IsUint32(double value) {
  return IsInteger(value, 0.0, std::numeric_limits<uint32_t>::max());
}

bool IsPositiveInt32(double value) {
  return IsInteger(value, 1.0, std::numeric_limits<int32_t>::max());
}

bool IsNonnegativeTime(double value) {
  return std::isfinite(value) && value >= 0.0;
}

std::optional<int64_t> OptionalMicroseconds(bool has_value, double value) {
  if (!has_value || !IsInteger(value, 0.0, kMaxSafeInteger)) {
    return std::nullopt;
  }
  return static_cast<int64_t>(value);
}

void DeliverVideoFrame(const std::shared_ptr<CodecDriverSink>& sink,
                       FrameOutput& output, uint64_t configuration,
                       const std::array<double, 8>& values) {
  if (!IsUint32(values[0]) || values[0] == 0.0) {
    return;
  }
  const auto frame = static_cast<uint32_t>(values[0]);
  if (!IsTimestamp(values[1]) || !IsPositiveInt32(values[4]) ||
      !IsPositiveInt32(values[5]) || !IsPositiveInt32(values[6]) ||
      !IsPositiveInt32(values[7])) {
    output.CloseFrame(frame);
    return;
  }
  sink->OnVideoFrame(
      {.configuration = configuration,
       .frame = frame,
       .timestamp_us = static_cast<int64_t>(values[1]),
       .duration_us = OptionalMicroseconds(values[2] != 0.0, values[3]),
       .coded_width = static_cast<int32_t>(values[4]),
       .coded_height = static_cast<int32_t>(values[5]),
       .display_width = static_cast<int32_t>(values[6]),
       .display_height = static_cast<int32_t>(values[7])});
}

void DeliverAudioData(const std::shared_ptr<CodecDriverSink>& sink,
                      uint64_t configuration,
                      const std::array<double, 4>& values,
                      const float* planes) {
  if (!IsTimestamp(values[0]) || !IsPositiveInt32(values[1]) ||
      !IsPositiveInt32(values[2]) || !IsPositiveInt32(values[3])) {
    return;
  }
  const auto frame_count = static_cast<int64_t>(values[1]);
  const auto channel_count = static_cast<int64_t>(values[3]);
  if (planes == nullptr ||
      frame_count * channel_count > std::numeric_limits<int32_t>::max()) {
    return;
  }
  sink->OnAudioData(
      {.configuration = configuration,
       .timestamp_us = static_cast<int64_t>(values[0]),
       .frame_count = static_cast<int32_t>(frame_count),
       .sample_rate = static_cast<int32_t>(values[2]),
       .channel_count = static_cast<int32_t>(channel_count),
       .planes = std::span<const float>(
           planes, static_cast<size_t>(frame_count * channel_count))});
}

void DeliverFault(const std::shared_ptr<CodecDriverSink>& sink,
                  uint64_t configuration, double fault_code,
                  const char* message) {
  if (!IsInteger(fault_code, 0.0, static_cast<int>(CodecFault::kInternal))) {
    return;
  }
  const auto fault = static_cast<int>(fault_code);
  sink->OnFault(configuration, static_cast<CodecFault>(fault),
                message == nullptr ? std::string_view() : message);
}

}

std::shared_ptr<FrameOutput> ClaimEmscriptenFrameOutput() {
  const int output = Call(Operation::kClaim);
  if (output <= 0) {
    return nullptr;
  }
  return std::make_shared<Output>(static_cast<uint32_t>(output));
}

extern "C" {

void ReceiveCanvasEvent(uint32_t core, int event, double timestamp_ms,
                        double interval_ms) __asm__("lux_web_canvas_event");

EMSCRIPTEN_KEEPALIVE void ReceiveCanvasEvent(uint32_t core, int event,
                                             double timestamp_ms,
                                             double interval_ms) {
  const Canvas* canvas = Canvas::Find(core);
  auto sink = canvas != nullptr ? canvas->Sink() : nullptr;
  if (sink == nullptr) {
    return;
  }
  switch (static_cast<CanvasEvent>(event)) {
    case CanvasEvent::kTick:
      if (std::isfinite(timestamp_ms) && timestamp_ms >= 0.0 &&
          std::isfinite(interval_ms) && interval_ms >= 0.0) {
        sink->OnTick(
            {.timestamp_ms = timestamp_ms, .interval_ms = interval_ms});
      }
      break;
    case CanvasEvent::kContextRestored:
      sink->OnContextRestored();
      break;
  }
}

void ReceiveAudioDemand(
    uint32_t core, double epoch, double frames_wanted, double frames_queued,
    double context_time_s, double base_latency_s,
    double output_latency_s) __asm__("lux_web_audio_demand");

EMSCRIPTEN_KEEPALIVE void ReceiveAudioDemand(
    uint32_t core, double epoch, double frames_wanted, double frames_queued,
    double context_time_s, double base_latency_s, double output_latency_s) {
  const auto* audio = AudioOutput::Find(core);
  if (audio == nullptr || !IsUint32(epoch) || !IsPositiveInt32(frames_wanted) ||
      !IsUint32(frames_queued) || !IsNonnegativeTime(context_time_s) ||
      !IsNonnegativeTime(base_latency_s) ||
      !IsNonnegativeTime(output_latency_s)) {
    return;
  }
  audio->DeliverDemand({.epoch = static_cast<uint64_t>(epoch),
                        .frames_wanted = static_cast<int64_t>(frames_wanted),
                        .frames_queued = static_cast<int64_t>(frames_queued),
                        .context_time_s = context_time_s,
                        .base_latency_s = base_latency_s,
                        .output_latency_s = output_latency_s});
}

void ReceiveAudioState(uint32_t core, int state,
                       const char* message) __asm__("lux_web_audio_state");

EMSCRIPTEN_KEEPALIVE void ReceiveAudioState(uint32_t core, int state,
                                            const char* message) {
  auto* audio = AudioOutput::Find(core);
  if (audio != nullptr &&
      state >= static_cast<int>(AudioOutputState::kClosed) &&
      state <= static_cast<int>(AudioOutputState::kNotAllowed)) {
    audio->NotifyState(static_cast<AudioOutputState>(state),
                       message == nullptr ? std::string_view() : message);
  }
}

void ReceiveCodecEvent(uint32_t core, int event, double configuration, double a,
                       double b, double c, double d, double e, double f,
                       double g, double h,
                       const void* payload) __asm__("lux_web_codec_event");

EMSCRIPTEN_KEEPALIVE void ReceiveCodecEvent(uint32_t core, int event,
                                            double configuration, double a,
                                            double b, double c, double d,
                                            double e, double f, double g,
                                            double h, const void* payload) {
  const Codec* codec = Codec::Find(core);
  if (codec == nullptr || !IsInteger(configuration, 1.0, kMaxSafeInteger)) {
    return;
  }
  const auto sink = codec->Sink();
  const auto number = static_cast<uint64_t>(configuration);
  switch (static_cast<Event>(event)) {
    case Event::kConfigured:
      sink->OnConfigured(number);
      break;
    case Event::kVideoFrame: {
      DeliverVideoFrame(sink, codec->Owner(), number, {a, b, c, d, e, f, g, h});
      break;
    }
    case Event::kAudioData: {
      DeliverAudioData(sink, number, {a, b, c, d},
                       static_cast<const float*>(payload));
      break;
    }
    case Event::kDequeue:
      if (IsUint32(a)) {
        sink->OnDequeue(number, static_cast<size_t>(a));
      }
      break;
    case Event::kFlushed:
      sink->OnFlushed(number);
      break;
    case Event::kFault: {
      DeliverFault(sink, number, a, static_cast<const char*>(payload));
      break;
    }
  }
}
}

}
