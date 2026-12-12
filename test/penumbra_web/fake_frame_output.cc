#include "fake_frame_output.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/web/webcodecs/frame_output.h"

namespace penumbra::web::test {
namespace {

class FakeCodecDriver final : public CodecDriver {
 public:
  explicit FakeCodecDriver(std::shared_ptr<FakeCodecState> state)
      : state_(std::move(state)) {}

  absl::StatusOr<uint64_t> Configure(
      const CodecConfiguration& configuration) override {
    if (state_->closed) {
      return absl::FailedPreconditionError("the codec is closed");
    }
    state_->configurations.push_back(configuration);
    return ++state_->configuration;
  }

  absl::Status Decode(const EncodedChunk& chunk) override {
    if (state_->closed || state_->configuration == 0) {
      return absl::FailedPreconditionError("the codec is not configured");
    }
    state_->chunks.push_back(FakeChunk{
        .configuration = state_->configuration,
        .timestamp_us = chunk.timestamp_us,
        .duration_us = chunk.duration_us,
        .key = chunk.key,
        .data = std::vector<uint8_t>(chunk.data.begin(), chunk.data.end())});
    ++state_->decode_queue_size;
    return absl::OkStatus();
  }

  void Flush() override { ++state_->flushes; }

  void Reset() override {
    ++state_->resets;
    state_->decode_queue_size = 0;
  }

  [[nodiscard]] size_t DecodeQueueSize() const override {
    return state_->decode_queue_size;
  }

  void Close() override { state_->closed = true; }

 private:
  std::shared_ptr<FakeCodecState> state_;
};

class FakeCanvasDriver final : public CanvasDriver {
 public:
  explicit FakeCanvasDriver(std::shared_ptr<FakeCanvasState> state)
      : state_(std::move(state)) {}

  absl::Status Start(std::shared_ptr<CanvasDriverSink> sink) override {
    if (state_->started) {
      return absl::FailedPreconditionError("the canvas is already started");
    }
    state_->sink = std::move(sink);
    state_->started = true;
    return absl::OkStatus();
  }

  absl::Status Draw(const DrawRequest& request) override {
    if (state_->context_lost) {
      return absl::UnavailableError("the drawing context is lost");
    }
    state_->draws.push_back(request);
    return absl::OkStatus();
  }

  void Clear() override { ++state_->clears; }

  void Stop() override {
    state_->stopped = true;
    state_->sink.reset();
  }

 private:
  std::shared_ptr<FakeCanvasState> state_;
};

class FakeAudioOutputDriver final : public AudioOutputDriver {
 public:
  explicit FakeAudioOutputDriver(std::shared_ptr<FakeAudioState> state)
      : state_(std::move(state)) {}

  absl::Status Open(const AudioOutputFormat& format,
                    std::shared_ptr<AudioOutputSink> sink) override {
    if (state_->format.has_value()) {
      return absl::FailedPreconditionError("the audio output is open");
    }
    state_->format = format;
    state_->sink = std::move(sink);
    state_->state = AudioOutputState::kSuspended;
    return state_->open_status;
  }

  void Resume() override {
    ++state_->resumes;
    state_->state = state_->allow_resume ? AudioOutputState::kRunning
                                         : AudioOutputState::kNotAllowed;
    state_->paused = !state_->allow_resume;
  }

  void Pause() override { state_->paused = true; }

  absl::Status Write(uint64_t epoch,
                     std::span<const float> interleaved) override {
    if (!state_->format.has_value()) {
      return absl::FailedPreconditionError("the audio output is not open");
    }
    if (!state_->write_status.ok()) {
      return state_->write_status;
    }
    state_->writes.emplace_back(
        epoch, std::vector<float>(interleaved.begin(), interleaved.end()));
    return absl::OkStatus();
  }

  uint64_t Discard() override { return ++state_->epoch; }

  [[nodiscard]] double ContextTime() const override {
    return state_->context_time_s;
  }

  [[nodiscard]] AudioOutputState State() const override {
    return state_->state;
  }

  [[nodiscard]] bool HasPendingFrames() const override {
    return state_->has_pending_frames;
  }

  void Close() override {
    state_->state = AudioOutputState::kClosed;
    state_->format.reset();
    state_->sink.reset();
  }

 private:
  std::shared_ptr<FakeAudioState> state_;
};

}

void FakeFrameOutput::SetSupport(StreamType type, std::string codec,
                                 CodecSupport support) {
  support_[{type, std::move(codec)}] = support;
}

uint32_t FakeFrameOutput::AddFrame() {
  ++open_frames_;
  return next_frame_++;
}

size_t FakeFrameOutput::CloseCount(uint32_t frame) const {
  const auto it = closes_.find(frame);
  return it == closes_.end() ? 0 : it->second;
}

CodecSupport FakeFrameOutput::SupportsCodec(StreamType type,
                                            std::string_view codec) const {
  const auto it = support_.find({type, std::string(codec)});
  return it == support_.end() ? CodecSupport::kUnsupported : it->second;
}

absl::StatusOr<std::unique_ptr<CodecDriver>> FakeFrameOutput::CreateCodecDriver(
    StreamType type, std::shared_ptr<CodecDriverSink> sink) {
  if (sink == nullptr) {
    return absl::InvalidArgumentError("a codec driver needs a sink");
  }
  auto state = std::make_shared<FakeCodecState>();
  state->type = type;
  state->sink = std::move(sink);
  codecs_.push_back(state);
  return std::unique_ptr<CodecDriver>(
      std::make_unique<FakeCodecDriver>(std::move(state)));
}

absl::StatusOr<std::unique_ptr<CanvasDriver>>
FakeFrameOutput::CreateCanvasDriver() {
  auto state = std::make_shared<FakeCanvasState>();
  canvases_.push_back(state);
  return std::unique_ptr<CanvasDriver>(
      std::make_unique<FakeCanvasDriver>(std::move(state)));
}

absl::StatusOr<std::unique_ptr<AudioOutputDriver>>
FakeFrameOutput::CreateAudioOutputDriver() {
  auto state = std::make_shared<FakeAudioState>();
  audio_.push_back(state);
  return std::unique_ptr<AudioOutputDriver>(
      std::make_unique<FakeAudioOutputDriver>(std::move(state)));
}

void FakeFrameOutput::CloseFrame(uint32_t frame) noexcept {
  try {
    auto& count = closes_[frame];
    if (count == 0 && open_frames_ > 0) {
      --open_frames_;
    }
    ++count;
  } catch (...) {
    return;
  }
}

size_t FakeFrameOutput::OpenFrames() const { return open_frames_; }

}
