#ifndef TEST_PENUMBRA_WEB_FAKE_FRAME_OUTPUT_H_
#define TEST_PENUMBRA_WEB_FAKE_FRAME_OUTPUT_H_

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/web/webcodecs/frame_output.h"

namespace penumbra::web::test {

struct FakeChunk {
  uint64_t configuration = 0;
  int64_t timestamp_us = 0;
  std::optional<int64_t> duration_us;
  bool key = false;
  std::vector<uint8_t> data;
};

struct FakeCodecState {
  StreamType type = StreamType::kVideo;
  std::shared_ptr<CodecDriverSink> sink;
  std::vector<CodecConfiguration> configurations;
  uint64_t configuration = 0;
  std::vector<FakeChunk> chunks;
  size_t decode_queue_size = 0;
  size_t flushes = 0;
  size_t resets = 0;
  bool closed = false;
};

struct FakeCanvasState {
  std::shared_ptr<CanvasDriverSink> sink;
  std::vector<DrawRequest> draws;
  size_t clears = 0;
  bool started = false;
  bool stopped = false;
  bool context_lost = false;
};

struct FakeAudioState {
  std::shared_ptr<AudioOutputSink> sink;
  std::optional<AudioOutputFormat> format;
  AudioOutputState state = AudioOutputState::kClosed;
  bool allow_resume = true;
  absl::Status open_status = absl::OkStatus();
  absl::Status write_status = absl::OkStatus();
  uint64_t epoch = 0;
  double context_time_s = 0.0;
  std::vector<std::pair<uint64_t, std::vector<float>>> writes;
  size_t resumes = 0;
  bool paused = true;
  bool has_pending_frames = false;
};

class FakeFrameOutput final : public FrameOutput {
 public:
  void SetSupport(StreamType type, std::string codec, CodecSupport support);
  [[nodiscard]] uint32_t AddFrame();
  [[nodiscard]] size_t CloseCount(uint32_t frame) const;

  [[nodiscard]] const std::vector<std::shared_ptr<FakeCodecState>>& Codecs()
      const {
    return codecs_;
  }
  [[nodiscard]] const std::vector<std::shared_ptr<FakeCanvasState>>& Canvases()
      const {
    return canvases_;
  }
  [[nodiscard]] const std::vector<std::shared_ptr<FakeAudioState>>& Audio()
      const {
    return audio_;
  }

  [[nodiscard]] CodecSupport SupportsCodec(
      StreamType type, std::string_view codec) const override;
  absl::StatusOr<std::unique_ptr<CodecDriver>> CreateCodecDriver(
      StreamType type, std::shared_ptr<CodecDriverSink> sink) override;
  absl::StatusOr<std::unique_ptr<CanvasDriver>> CreateCanvasDriver() override;
  absl::StatusOr<std::unique_ptr<AudioOutputDriver>> CreateAudioOutputDriver()
      override;
  void CloseFrame(uint32_t frame) noexcept override;
  [[nodiscard]] size_t OpenFrames() const override;

 private:
  std::map<std::pair<StreamType, std::string>, CodecSupport> support_;
  std::map<uint32_t, size_t> closes_;
  uint32_t next_frame_ = 1;
  size_t open_frames_ = 0;
  std::vector<std::shared_ptr<FakeCodecState>> codecs_;
  std::vector<std::shared_ptr<FakeCanvasState>> canvases_;
  std::vector<std::shared_ptr<FakeAudioState>> audio_;
};

}

#endif
