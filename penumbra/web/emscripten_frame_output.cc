#include "penumbra/web/emscripten_frame_output.h"

#include <emscripten.h>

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
};

EM_JS(int, FrameCall, (int op, uint32_t a, uint32_t b, uint32_t c), {
  const r = Module.LuxFrameOutputs;
  return r ? r.invoke(op, a, b, c) : 0;
});

int Call(Operation operation, uint32_t a = 0, uint32_t b = 0, uint32_t c = 0) {
  return FrameCall(static_cast<int>(operation), a, b, c);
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
  Codec(uint32_t output, StreamType type, std::shared_ptr<CodecDriverSink> sink)
      : output_(output), sink_(std::move(sink)) {
    Call(Operation::kCreateCodec, output_, static_cast<uint32_t>(KindOf(type)),
         Core());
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
        Core(), configuration.codec.c_str(), configuration.description.data(),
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
        DecodeChunk(Core(), static_cast<double>(chunk.timestamp_us),
                    chunk.duration_us.has_value()
                        ? static_cast<double>(*chunk.duration_us)
                        : std::numeric_limits<double>::quiet_NaN(),
                    chunk.key ? 1 : 0, chunk.data.data(), chunk.data.size()));
  }

  void Flush() override {
    if (!closed_) {
      Call(Operation::kFlush, Core());
    }
  }

  void Reset() override {
    if (!closed_) {
      Call(Operation::kReset, Core());
    }
  }

  [[nodiscard]] size_t DecodeQueueSize() const override {
    if (closed_) {
      return 0;
    }
    const int size = Call(Operation::kQueueSize, Core());
    return size > 0 ? static_cast<size_t>(size) : 0;
  }

  void Close() override {
    if (closed_) {
      return;
    }
    closed_ = true;
    sink_ = nullptr;
    Call(Operation::kDestroyCodec, Core());
  }

  [[nodiscard]] std::shared_ptr<CodecDriverSink> sink() const { return sink_; }
  [[nodiscard]] uint32_t output() const { return output_; }

 private:
  [[nodiscard]] uint32_t Core() const {
    return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(this));
  }

  uint32_t output_;
  bool closed_ = false;
  std::shared_ptr<CodecDriverSink> sink_;
};

Codec* CodecFor(uint32_t core) {
  return reinterpret_cast<Codec*>(static_cast<uintptr_t>(core));
}

class Output final : public FrameOutput {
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
    return std::make_unique<Codec>(output_, type, std::move(sink));
  }

  absl::StatusOr<std::unique_ptr<CanvasDriver>> CreateCanvasDriver() override {
    return absl::UnimplementedError("the canvas driver is not available");
  }

  absl::StatusOr<std::unique_ptr<AudioOutputDriver>> CreateAudioOutputDriver()
      override {
    return absl::UnimplementedError("the audio output driver is not available");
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

std::optional<int64_t> OptionalMicroseconds(bool has_value, double value) {
  if (!has_value || !std::isfinite(value)) {
    return std::nullopt;
  }
  return static_cast<int64_t>(value);
}

void DeliverVideoFrame(const std::shared_ptr<CodecDriverSink>& sink,
                       uint64_t configuration, const double* values) {
  sink->OnVideoFrame(
      {.configuration = configuration,
       .frame = static_cast<uint32_t>(values[0]),
       .timestamp_us = static_cast<int64_t>(values[1]),
       .duration_us = OptionalMicroseconds(values[2] != 0.0, values[3]),
       .coded_width = static_cast<int32_t>(values[4]),
       .coded_height = static_cast<int32_t>(values[5]),
       .display_width = static_cast<int32_t>(values[6]),
       .display_height = static_cast<int32_t>(values[7])});
}

void DeliverAudioData(const std::shared_ptr<CodecDriverSink>& sink,
                      uint64_t configuration, const double* values) {
  const auto frame_count = static_cast<int64_t>(values[1]);
  const auto channel_count = static_cast<int64_t>(values[3]);
  const auto* planes =
      reinterpret_cast<const float*>(static_cast<uintptr_t>(values[4]));
  if (planes == nullptr || frame_count <= 0 || channel_count <= 0 ||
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
                  uint64_t configuration, const double* values) {
  const auto fault = static_cast<int>(values[0]);
  if (fault < 0 || fault > static_cast<int>(CodecFault::kInternal)) {
    return;
  }
  const auto* message =
      reinterpret_cast<const char*>(static_cast<uintptr_t>(values[1]));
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

EMSCRIPTEN_KEEPALIVE void lux_web_codec_event(uint32_t core, int event,
                                              double configuration, double a,
                                              double b, double c, double d,
                                              double e, double f, double g,
                                              double h) {
  const Codec* codec = CodecFor(core);
  const auto sink = codec == nullptr ? nullptr : codec->sink();
  if (sink == nullptr) {
    if (codec != nullptr && event == static_cast<int>(Event::kVideoFrame)) {
      Call(Operation::kCloseFrame, codec->output(), static_cast<uint32_t>(a));
    }
    return;
  }
  const auto number = static_cast<uint64_t>(configuration);
  switch (static_cast<Event>(event)) {
    case Event::kConfigured:
      sink->OnConfigured(number);
      break;
    case Event::kVideoFrame: {
      const double values[] = {a, b, c, d, e, f, g, h};
      DeliverVideoFrame(sink, number, values);
      break;
    }
    case Event::kAudioData: {
      const double values[] = {a, b, c, d, e};
      DeliverAudioData(sink, number, values);
      break;
    }
    case Event::kDequeue:
      sink->OnDequeue(number, a > 0.0 ? static_cast<size_t>(a) : 0);
      break;
    case Event::kFlushed:
      sink->OnFlushed(number);
      break;
    case Event::kFault: {
      const double values[] = {a, b};
      DeliverFault(sink, number, values);
      break;
    }
  }
}
}

}
