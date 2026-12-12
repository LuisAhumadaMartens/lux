#ifndef PENUMBRA_WEB_WEBCODECS_FRAME_OUTPUT_H_
#define PENUMBRA_WEB_WEBCODECS_FRAME_OUTPUT_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/stream_info.h"

namespace penumbra::web {

enum class CodecSupport : uint8_t { kUnsupported, kSupported, kUnknown };

enum class HardwareAcceleration : uint8_t {
  kNoPreference,
  kPreferHardware,
  kPreferSoftware,
};

struct CodecConfiguration {
  StreamType type = StreamType::kVideo;
  std::string codec;
  std::vector<uint8_t> description;
  int32_t coded_width = 0;
  int32_t coded_height = 0;
  int32_t display_width = 0;
  int32_t display_height = 0;
  int32_t sample_rate = 0;
  int32_t channel_count = 0;
  HardwareAcceleration hardware_acceleration =
      HardwareAcceleration::kNoPreference;
};

struct EncodedChunk {
  int64_t timestamp_us = 0;
  std::optional<int64_t> duration_us;
  bool key = false;
  std::span<const uint8_t> data;
};

struct VideoFrameOutput {
  uint64_t configuration = 0;
  uint32_t frame = 0;
  int64_t timestamp_us = 0;
  std::optional<int64_t> duration_us;
  int32_t coded_width = 0;
  int32_t coded_height = 0;
  int32_t display_width = 0;
  int32_t display_height = 0;
};

struct AudioDataOutput {
  uint64_t configuration = 0;
  int64_t timestamp_us = 0;
  int32_t frame_count = 0;
  int32_t sample_rate = 0;
  int32_t channel_count = 0;
  std::span<const float> planes;
};

enum class CodecFault : uint8_t {
  kNotSupported,
  kDecode,
  kReclaimed,
  kInternal,
};

class CodecDriverSink {
 public:
  virtual ~CodecDriverSink() = default;
  virtual void OnConfigured(uint64_t configuration) = 0;
  virtual void OnVideoFrame(const VideoFrameOutput& frame) = 0;
  virtual void OnAudioData(const AudioDataOutput& data) = 0;
  virtual void OnDequeue(uint64_t configuration, size_t decode_queue_size) = 0;
  virtual void OnFlushed(uint64_t configuration) = 0;
  virtual void OnFault(uint64_t configuration, CodecFault fault,
                       std::string_view message) = 0;
};

class CodecDriver {
 public:
  virtual ~CodecDriver() = default;
  virtual absl::StatusOr<uint64_t> Configure(
      const CodecConfiguration& configuration) = 0;
  virtual absl::Status Decode(const EncodedChunk& chunk) = 0;
  virtual void Flush() = 0;
  virtual void Reset() = 0;
  [[nodiscard]] virtual size_t DecodeQueueSize() const = 0;
  virtual void Close() = 0;
};

struct AnimationTick {
  double timestamp_ms = 0.0;
  double interval_ms = 0.0;
};

struct DrawRequest {
  uint32_t frame = 0;
  int32_t display_width = 0;
  int32_t display_height = 0;
};

class CanvasDriverSink {
 public:
  virtual ~CanvasDriverSink() = default;
  virtual void OnTick(const AnimationTick& tick) = 0;
  virtual void OnContextRestored() = 0;
};

class CanvasDriver {
 public:
  virtual ~CanvasDriver() = default;
  virtual absl::Status Start(std::shared_ptr<CanvasDriverSink> sink) = 0;
  virtual absl::Status Draw(const DrawRequest& request) = 0;
  virtual void Clear() = 0;
  virtual void Stop() = 0;
};

struct AudioOutputFormat {
  int32_t sample_rate = 0;
  int32_t channel_count = 0;
};

struct AudioDemand {
  uint64_t epoch = 0;
  int64_t frames_wanted = 0;
  int64_t frames_queued = 0;
  double context_time_s = 0.0;
  double base_latency_s = 0.0;
  double output_latency_s = 0.0;
};

enum class AudioOutputState : uint8_t {
  kClosed,
  kSuspended,
  kRunning,
  kNotAllowed,
  kFailed,
};

class AudioOutputSink {
 public:
  virtual ~AudioOutputSink() = default;
  virtual void OnDemand(const AudioDemand& demand) = 0;
  virtual void OnStateChanged(AudioOutputState state,
                              std::string_view message) = 0;
};

class AudioOutputDriver {
 public:
  virtual ~AudioOutputDriver() = default;
  virtual absl::Status Open(const AudioOutputFormat& format,
                            std::shared_ptr<AudioOutputSink> sink) = 0;
  virtual void Resume() = 0;
  virtual void Pause() = 0;
  virtual absl::Status Write(uint64_t epoch,
                             std::span<const float> interleaved) = 0;
  virtual uint64_t Discard() = 0;
  [[nodiscard]] virtual double ContextTime() const = 0;
  [[nodiscard]] virtual AudioOutputState State() const = 0;
  [[nodiscard]] virtual bool HasPendingFrames() const = 0;
  virtual void Close() = 0;
};

class FrameOutput {
 public:
  virtual ~FrameOutput() = default;
  [[nodiscard]] virtual CodecSupport SupportsCodec(
      StreamType type, std::string_view codec) const = 0;
  virtual absl::StatusOr<std::unique_ptr<CodecDriver>> CreateCodecDriver(
      StreamType type, std::shared_ptr<CodecDriverSink> sink) = 0;
  virtual absl::StatusOr<std::unique_ptr<CanvasDriver>>
  CreateCanvasDriver() = 0;
  virtual absl::StatusOr<std::unique_ptr<AudioOutputDriver>>
  CreateAudioOutputDriver() = 0;
  virtual void CloseFrame(uint32_t frame) noexcept = 0;
  [[nodiscard]] virtual size_t OpenFrames() const = 0;
};

class VideoFrameHandle final {
 public:
  VideoFrameHandle(std::shared_ptr<FrameOutput> output, uint32_t frame);
  ~VideoFrameHandle();
  VideoFrameHandle(const VideoFrameHandle&) = delete;
  VideoFrameHandle& operator=(const VideoFrameHandle&) = delete;
  VideoFrameHandle(VideoFrameHandle&&) = delete;
  VideoFrameHandle& operator=(VideoFrameHandle&&) = delete;

  [[nodiscard]] uint32_t Frame() const { return frame_; }

 private:
  std::shared_ptr<FrameOutput> output_;
  uint32_t frame_ = 0;
};

[[nodiscard]] std::shared_ptr<const void> MakeFrameStorage(
    std::shared_ptr<FrameOutput> output, uint32_t frame);

[[nodiscard]] const VideoFrameHandle* FrameHandleOf(
    const DecodedVideoFrame& frame);

}

#endif
