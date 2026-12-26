#include "penumbra/desktop/desktop_port.h"

#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_stdinc.h>
#include <SDL3/SDL_timer.h>
#include <SDL3/SDL_video.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <ratio>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "penumbra/desktop/audio/audio_sink.h"
#include "penumbra/desktop/audio/paced_audio_sink.h"
#include "penumbra/desktop/audio_converter.h"
#include "penumbra/desktop/audio_preferences.h"
#include "penumbra/desktop/av_sync_capture.h"
#include "penumbra/desktop/capability_provider.h"
#include "penumbra/desktop/caption_preferences.h"
#include "penumbra/desktop/curl_http_transport.h"
#include "penumbra/desktop/desktop_component_factory.h"
#include "penumbra/desktop/desktop_window_control.h"
#include "penumbra/desktop/display_policy.h"
#include "penumbra/desktop/ffmpeg_fallback_demuxer.h"
#include "penumbra/desktop/file_byte_stream_provider.h"
#include "penumbra/desktop/http_content_range.h"
#include "penumbra/desktop/openssl_crypto_provider.h"
#include "penumbra/desktop/rtmp_byte_stream_provider.h"
#include "penumbra/desktop/rtsp_elementary_stream_provider.h"
#include "penumbra/desktop/srt_byte_stream_provider.h"
#include "penumbra/desktop/stderr_log_sink.h"
#include "penumbra/desktop/system_fonts.h"
#include "penumbra/desktop/udp_byte_stream_provider.h"
#include "penumbra/desktop/video/gpu_presenter.h"
#include "penumbra/desktop/video/hardware_decode.h"
#include "penumbra/desktop/video/headless_video_sink.h"
#include "penumbra/desktop/video/overlay_frame.h"
#include "penumbra/desktop/video/presenter.h"
#include "penumbra/desktop/video/presenter_factory.h"
#include "penumbra/desktop/video/presenter_selection.h"
#include "penumbra/desktop/video/sdl_session.h"
#include "penumbra/desktop/video/surface_path.h"
#include "penumbra/desktop/video/video_geometry.h"
#include "penumbra/desktop/video/video_sink.h"
#include "penumbra/desktop/video/window_presenter.h"
#include "penumbra/desktop/worker_decoder.h"
#include "penumbra/interface/callback_dispatcher.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/crypto_provider.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/decoder_types.h"
#include "penumbra/interface/default_port.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/fallback_demuxer.h"
#include "penumbra/interface/http_transport.h"
#include "penumbra/interface/interface.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/interface/stream_provider.h"
#include "penumbra/interface/subtitle_charset.h"
#include "penumbra/interface/system_fonts.h"
#include "penumbra/interface/task_runner.h"
#include "penumbra/reference_player/audio_converter_provider.h"
#include "penumbra/reference_player/decoder_blocklist.h"
#include "penumbra/reference_player/decoder_blocklist_table.h"
#include "penumbra/reference_player/decoder_selection.h"
#include "penumbra/reference_player/player.h"
#include "penumbra/subtitle_charset/platform_converter.h"

namespace penumbra::desktop {
namespace {

struct PlayerClockProbe {
  Player* player = nullptr;
};

struct DefaultSinkFactories {
  std::mutex mutex;
  std::function<absl::StatusOr<std::unique_ptr<AudioSink>>()> audio;
  std::function<absl::StatusOr<std::unique_ptr<VideoSink>>(OutputMode)> video;
};

DefaultSinkFactories& DefaultSinkFactoriesState() {
  static DefaultSinkFactories factories;
  return factories;
}

class DesktopTaskRunner final : public ControlTaskRunner {
 public:
  DesktopTaskRunner() : worker_([this] { Run(); }) {}
  DesktopTaskRunner(const DesktopTaskRunner&) = delete;
  DesktopTaskRunner& operator=(const DesktopTaskRunner&) = delete;

  ~DesktopTaskRunner() override {
    {
      const std::scoped_lock lock(mutex_);
      stopping_ = true;
    }
    condition_.notify_all();
    worker_.join();
  }

  absl::Status PostTask(Task task, absl::Duration delay) override {
    if (task == nullptr) {
      return absl::InvalidArgumentError("a task runner needs a task");
    }
    {
      const std::scoped_lock lock(mutex_);
      if (stopping_) {
        return absl::FailedPreconditionError("the task runner has stopped");
      }
      const auto nonnegative = std::max(delay, absl::ZeroDuration());
      tasks_.push_back({.due = std::chrono::steady_clock::now() +
                               absl::ToChronoNanoseconds(nonnegative),
                        .order = next_order_++,
                        .task = std::move(task)});
    }
    condition_.notify_one();
    return absl::OkStatus();
  }

  bool RunsTasksInCurrentSequence() const override {
    const std::scoped_lock lock(mutex_);
    return std::this_thread::get_id() == worker_id_;
  }

 private:
  struct ScheduledTask {
    std::chrono::steady_clock::time_point due;
    uint64_t order;
    Task task;
  };

  void Run() {
    std::unique_lock lock(mutex_);
    worker_id_ = std::this_thread::get_id();
    while (true) {
      if (stopping_) {
        return;
      }
      if (tasks_.empty()) {
        condition_.wait(lock, [this] { return stopping_ || !tasks_.empty(); });
        continue;
      }
      const auto next = std::ranges::min_element(
          tasks_, [](const ScheduledTask& left, const ScheduledTask& right) {
            return left.due == right.due ? left.order < right.order
                                         : left.due < right.due;
          });
      const auto due = next->due;
      if (std::chrono::steady_clock::now() < due) {
        condition_.wait_until(lock, due);
        continue;
      }
      Task task = std::move(next->task);
      tasks_.erase(next);
      lock.unlock();
      std::move(task)();
      lock.lock();
    }
  }

  mutable std::mutex mutex_;
  std::condition_variable condition_;
  std::vector<ScheduledTask> tasks_;
  uint64_t next_order_ = 0;
  bool stopping_ = false;
  std::thread::id worker_id_;
  std::thread worker_;
};

class CapturingVideoSink final : public VideoSink {
 public:
  CapturingVideoSink(std::shared_ptr<AvSyncCapture> capture,
                     std::shared_ptr<OverlaySource> overlay)
      : capture_(std::move(capture)), overlay_(std::move(overlay)) {}

  CapturingVideoSink(const CapturingVideoSink&) = delete;
  CapturingVideoSink& operator=(const CapturingVideoSink&) = delete;
  ~CapturingVideoSink() override { static_cast<void>(Stop()); }

  absl::Status Start(std::shared_ptr<VideoFrameSource> frames) override {
    if (frames == nullptr || started_) {
      return absl::FailedPreconditionError(
          "capture video sink cannot be started");
    }
    auto session = SdlVideoSession::Create(SessionMode::kHeadless);
    if (!session.ok()) {
      capture_->SetFailure(session.status().ToString());
      return session.status();
    }
    session_ = std::move(*session);
    auto presenter = GpuPresenter::Create(
        {.window = nullptr,
         .offscreen_logical_size = {.width = 160, .height = 90},
         .offscreen_pixel_density = 1.0F,
         .scaling_filter = ScalingFilter::kLinear,
         .frames_in_flight = 1,
         .debug_mode = false});
    if (!presenter.ok()) {
      capture_->SetFailure(presenter.status().ToString());
      return presenter.status();
    }
    presenter_ = std::move(*presenter);
    if (overlay_ != nullptr) {
      presenter_->SetOverlaySource(overlay_);
      if (const absl::Status primed = presenter_->Present(PresentRequest{});
          !primed.ok()) {
        capture_->SetFailure(primed.ToString());
        return primed;
      }
    }
    frames_ = std::move(frames);
    started_ = true;
    worker_ = std::thread([this] { Run(); });
    return absl::OkStatus();
  }

  absl::Status SetBounds(OutputBounds bounds) override {
    if (bounds.width < 0 || bounds.height < 0) {
      return absl::InvalidArgumentError("video bounds cannot be negative");
    }
    return absl::OkStatus();
  }

  absl::Status Stop() override {
    stopping_.store(true, std::memory_order_release);
    if (worker_.joinable()) {
      worker_.join();
    }
    frames_.reset();
    presenter_.reset();
    session_.reset();
    return absl::OkStatus();
  }

 private:
  std::optional<DecodedVideoFrame> TakeDueFrame(
      bool anchored, std::chrono::microseconds elapsed) {
    if (anchored) {
      return frames_->TakeDueFrameAtCurrentTime(
          capture_->PlaybackMediaTime(elapsed));
    }
    const auto start =
        capture_->AudioStartMediaTime(capture_->CaptureTimeMilliseconds());
    return frames_->TakeDueFrame(start.value_or(MediaTime::Unknown()));
  }

  absl::Status CaptureFrame(const DecodedVideoFrame& frame) {
    const double started_ms = capture_->CaptureTimeMilliseconds();
    const absl::StatusOr<PresentableFrame> prepared =
        PrepareFrameForPresenter(frame, presenter_->Capabilities());
    if (!prepared.ok()) {
      return prepared.status();
    }
    PresentRequest request;
    request.frame = &prepared->frame;
    absl::Status status = presenter_->Present(request);
    if (!status.ok() || !frame.presentation_time.is_finite()) {
      return status;
    }
    const double present_ms = capture_->CaptureTimeMilliseconds();
    const auto image = presenter_->ReadbackTarget();
    if (!image.ok()) {
      return image.status();
    }
    capture_->RecordVideo(frame.presentation_time, image->pixels,
                          image->size.width, image->size.height, present_ms);
    capture_->RecordPresenterCost(capture_->CaptureTimeMilliseconds() -
                                  started_ms);
    return absl::OkStatus();
  }

  void Run() {
    constexpr auto kInterval = std::chrono::milliseconds(2);
    auto deadline = std::chrono::steady_clock::now();
    auto playback_anchor = deadline;
    bool anchored = false;
    while (!stopping_.load(std::memory_order_acquire)) {
      const auto now = std::chrono::steady_clock::now();
      const auto elapsed =
          std::chrono::duration_cast<std::chrono::microseconds>(
              now - playback_anchor);
      const auto due = TakeDueFrame(anchored, elapsed);
      if (due.has_value()) {
        if (!anchored) {
          playback_anchor = now;
          anchored = true;
        }
        if (const absl::Status status = CaptureFrame(*due); !status.ok()) {
          capture_->SetFailure(status.ToString());
          return;
        }
      }
      deadline += kInterval;
      const auto before_sleep = std::chrono::steady_clock::now();
      if (before_sleep < deadline) {
        SleepUntilPrecisely(deadline);
        capture_->RecordPresenterIteration(
            std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - deadline)
                .count());
      } else {
        deadline = before_sleep;
      }
    }
  }

  std::shared_ptr<AvSyncCapture> capture_;
  std::shared_ptr<OverlaySource> overlay_;
  std::shared_ptr<VideoFrameSource> frames_;
  std::unique_ptr<SdlVideoSession> session_;
  std::unique_ptr<GpuPresenter> presenter_;
  std::atomic<bool> stopping_{false};
  std::thread worker_;
  bool started_ = false;
};

class CapturingAudioSink final : public AudioSink {
 public:
  explicit CapturingAudioSink(std::shared_ptr<AvSyncCapture> capture)
      : capture_(std::move(capture)) {}

  CapturingAudioSink(const CapturingAudioSink&) = delete;
  CapturingAudioSink& operator=(const CapturingAudioSink&) = delete;
  ~CapturingAudioSink() override { static_cast<void>(Stop()); }

  absl::Status Start(AudioInfo format,
                     std::shared_ptr<AudioSource> audio) override {
    if (started_ || audio == nullptr || format.sample_rate <= 0 ||
        format.channel_count <= 0 ||
        format.sample_format != SampleFormat::kF32) {
      return absl::InvalidArgumentError("invalid capture audio format");
    }
    format_ = format;
    audio_ = std::move(audio);
    capture_->SetSampleRate(format.sample_rate);
    started_ = true;
    worker_ = std::thread([this] { Run(); });
    return absl::OkStatus();
  }

  absl::StatusOr<TimeDelta> GetOutputLatency() const override {
    return TimeDelta::Zero();
  }

  absl::Status Stop() override {
    stopping_.store(true, std::memory_order_release);
    if (worker_.joinable()) {
      worker_.join();
    }
    audio_.reset();
    return absl::OkStatus();
  }

 private:
  void Run() {
    const auto channels = static_cast<size_t>(format_.channel_count);
    const size_t window_frames =
        std::max(static_cast<size_t>(format_.sample_rate / 100), size_t{1});
    std::vector<float> samples(window_frames * channels);
    int64_t sample_position = 0;
    auto deadline = std::chrono::steady_clock::now();
    while (!stopping_.load(std::memory_order_acquire)) {
      const std::span<uint8_t> destination(
          reinterpret_cast<uint8_t*>(samples.data()),
          samples.size() * sizeof(float));
      const double capture_ms = capture_->CaptureTimeMilliseconds();
      const size_t bytes = audio_->Read(destination);
      const size_t count = std::min(bytes / sizeof(float), samples.size());
      if (count > 0) {
        const size_t frames = count / channels;
        capture_->RecordAudio(
            sample_position,
            std::span<const float>(samples.data(), frames * channels),
            format_.channel_count, capture_ms);
        sample_position += static_cast<int64_t>(frames);
        deadline +=
            std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                std::chrono::duration<double>(static_cast<double>(frames) /
                                              format_.sample_rate));
        SleepUntilPrecisely(deadline);
      } else {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        deadline = std::chrono::steady_clock::now();
      }
    }
  }

  std::shared_ptr<AvSyncCapture> capture_;
  std::shared_ptr<AudioSource> audio_;
  AudioInfo format_;
  std::atomic<bool> stopping_{false};
  std::thread worker_;
  bool started_ = false;
};

bool UsesPacedHeadlessAudio() {
  const char* driver = SDL_GetHint(SDL_HINT_AUDIO_DRIVER);
  return driver == nullptr || std::string_view(driver).empty() ||
         std::string_view(driver) == "dummy";
}

class HttpByteStreamCallbacks final : public HttpTransportCallbacks {
 public:
  explicit HttpByteStreamCallbacks(
      std::shared_ptr<ByteStreamCallbacks> callbacks, uint64_t offset,
      std::optional<uint64_t> output_length,
      std::optional<uint64_t> response_length, bool range_sent)
      : callbacks_(std::move(callbacks)),
        requested_offset_(offset),
        output_length_(output_length),
        response_length_(response_length),
        range_sent_(range_sent) {}

  absl::Status OnResponse(HttpResponseHead head) override {
    const CallbackScope scope;
    if (head.status == 416) {
      return OnUnsatisfiedResponse(std::move(head));
    }
    if (head.status < 200 || head.status >= 300) {
      terminal_ = true;
      if (head.status == 404 || head.status == 410) {
        return callbacks_->OnError(absl::NotFoundError(
            absl::StrCat("HTTP byte stream returned ", head.status)));
      }
      return callbacks_->OnError(absl::UnavailableError(
          absl::StrCat("HTTP byte stream returned ", head.status)));
    }
    for (const HttpHeader& header : head.headers) {
      if (EqualAsciiInsensitive(header.name, "content-encoding") &&
          !EqualAsciiInsensitive(header.value, "identity")) {
        return ReportInvalidResponse(
            "HTTP byte stream response has a content encoding");
      }
    }
    return OnSuccessResponse(std::move(head));
  }

  absl::Status OnChunk(HttpChunk chunk) override {
    const CallbackScope scope;
    if (terminal_) {
      return absl::AbortedError("HTTP byte stream is already terminal");
    }
    const std::span<const uint8_t> bytes = chunk.data.span();
    if (expected_body_bytes_.has_value()) {
      if (response_body_bytes_ > *expected_body_bytes_ ||
          bytes.size() > *expected_body_bytes_ - response_body_bytes_) {
        return ReportInvalidResponse("HTTP 206 body exceeds its Content-Range");
      }
      response_body_bytes_ += bytes.size();
    }
    if (bytes_to_skip_ >= bytes.size()) {
      bytes_to_skip_ -= bytes.size();
      return absl::OkStatus();
    }
    const auto start = static_cast<size_t>(bytes_to_skip_);
    bytes_to_skip_ = 0;
    size_t count = bytes.size() - start;
    if (output_length_.has_value()) {
      count = static_cast<size_t>(std::min<uint64_t>(*output_length_, count));
    }
    if (count == 0) {
      return absl::OkStatus();
    }
    output_length_ = output_length_.has_value()
                         ? std::optional<uint64_t>(*output_length_ - count)
                         : std::nullopt;
    auto data = chunk.data.Slice(start, count);
    if (!data.has_value()) {
      return absl::InternalError("could not slice HTTP byte stream data");
    }
    absl::Status status = callbacks_->OnData(
        {.data = std::move(*data), .arrival_time = chunk.arrival_time});
    if (status.ok() && output_length_ == 0) {
      return FinishEarly();
    }
    return status;
  }

  absl::Status OnComplete(HttpMetrics metrics) override {
    const CallbackScope scope;
    static_cast<void>(metrics);
    if (terminal_) {
      return absl::OkStatus();
    }
    if (expected_body_bytes_.has_value() &&
        response_body_bytes_ != *expected_body_bytes_) {
      return ReportInvalidResponse(
          "HTTP 206 body is shorter than its Content-Range");
    }
    terminal_ = true;
    return callbacks_->OnEnd();
  }

  absl::Status OnError(absl::Status error) override {
    const CallbackScope scope;
    if (terminal_) {
      return absl::OkStatus();
    }
    terminal_ = true;
    return callbacks_->OnError(std::move(error));
  }

 private:
  absl::Status OnUnsatisfiedResponse(HttpResponseHead head) {
    std::optional<ParsedContentRange> content_range;
    std::string content_type;
    for (const HttpHeader& header : head.headers) {
      if (EqualAsciiInsensitive(header.name, "content-range")) {
        content_range = ParseContentRange(header.value);
      } else if (EqualAsciiInsensitive(header.name, "content-type")) {
        content_type = header.value;
      }
    }
    if (content_range.has_value() && content_range->unsatisfied &&
        content_range->total.has_value() &&
        requested_offset_ >= *content_range->total) {
      terminal_ = true;
      ByteStreamInfo info{.seekable = true,
                          .size = content_range->total,
                          .content_type = std::move(content_type),
                          .final_url = std::move(head.final_url)};
      const absl::Status status = callbacks_->OnOpen(std::move(info));
      return status.ok() ? FinishEarly() : status;
    }
    return ReportInvalidResponse(
        "HTTP 416 response has an invalid Content-Range");
  }

  absl::Status OnSuccessResponse(HttpResponseHead head) {
    ByteStreamInfo info;
    info.seekable = head.status == 206;
    info.final_url = std::move(head.final_url);
    std::optional<ParsedContentRange> content_range;
    for (const HttpHeader& header : head.headers) {
      if (EqualAsciiInsensitive(header.name, "content-type")) {
        info.content_type = header.value;
      } else if (EqualAsciiInsensitive(header.name, "content-length")) {
        uint64_t size = 0;
        if (head.status != 206 && absl::SimpleAtoi(header.value, &size)) {
          info.size = size;
        }
      } else if (EqualAsciiInsensitive(header.name, "content-range")) {
        content_range = ParseContentRange(header.value);
      } else if (EqualAsciiInsensitive(header.name, "accept-ranges") &&
                 header.value == "bytes") {
        info.seekable = true;
      }
    }
    if (head.status == 206) {
      if (!range_sent_ || !content_range.has_value() ||
          content_range->unsatisfied ||
          content_range->first != requested_offset_ ||
          (response_length_.has_value() &&
           content_range->last - content_range->first + 1 >
               *response_length_) ||
          (content_range->total.has_value() &&
           content_range->last != ExpectedLastByte(requested_offset_,
                                                   response_length_,
                                                   *content_range->total))) {
        return ReportInvalidResponse(
            "HTTP 206 response has an invalid Content-Range");
      }
      info.seekable = true;
      info.size = content_range->total;
      expected_body_bytes_ = content_range->last - content_range->first + 1;
      if (!output_length_.has_value() ||
          *output_length_ > *expected_body_bytes_) {
        output_length_ = expected_body_bytes_;
      }
      bytes_to_skip_ = 0;
    } else {
      bytes_to_skip_ = requested_offset_;
    }
    absl::Status status = callbacks_->OnOpen(std::move(info));
    if (status.ok() && output_length_ == 0) {
      return FinishEarly();
    }
    return status;
  }

  static uint64_t ExpectedLastByte(uint64_t offset,
                                   std::optional<uint64_t> length,
                                   uint64_t total) {
    if (!length.has_value() || *length >= total - offset) {
      return total - 1;
    }
    return offset + *length - 1;
  }

  absl::Status FinishEarly() {
    terminal_ = true;
    const absl::Status status = callbacks_->OnEnd();
    return status.ok() ? absl::CancelledError("byte stream range is complete")
                       : status;
  }

  absl::Status ReportInvalidResponse(std::string_view message) {
    terminal_ = true;
    const absl::Status error = absl::DataLossError(message);
    const absl::Status status = callbacks_->OnError(error);
    return status.ok() ? error : status;
  }

  static bool EqualAsciiInsensitive(std::string_view left,
                                    std::string_view right) {
    if (left.size() != right.size()) {
      return false;
    }
    for (size_t index = 0; index < left.size(); ++index) {
      const char lhs = left[index] >= 'A' && left[index] <= 'Z'
                           ? static_cast<char>(left[index] - 'A' + 'a')
                           : left[index];
      const char rhs = right[index] >= 'A' && right[index] <= 'Z'
                           ? static_cast<char>(right[index] - 'A' + 'a')
                           : right[index];
      if (lhs != rhs) {
        return false;
      }
    }
    return true;
  }

  std::shared_ptr<ByteStreamCallbacks> callbacks_;
  uint64_t requested_offset_;
  std::optional<uint64_t> output_length_;
  std::optional<uint64_t> response_length_;
  bool range_sent_;
  std::optional<uint64_t> expected_body_bytes_;
  uint64_t response_body_bytes_ = 0;
  uint64_t bytes_to_skip_ = 0;
  bool terminal_ = false;
};

class HttpByteStream final : public ByteStream {
 public:
  explicit HttpByteStream(std::unique_ptr<HttpRequestHandle> handle)
      : handle_(std::move(handle)) {}

  void Cancel() override {
    const PortCallScope scope;
    handle_->Cancel();
  }
  absl::Status Pause() override {
    const PortCallScope scope;
    return handle_->Pause();
  }
  absl::Status Resume() override {
    const PortCallScope scope;
    return handle_->Resume();
  }

 private:
  std::unique_ptr<HttpRequestHandle> handle_;
};

class HttpByteStreamProvider final : public ByteStreamProvider {
 public:
  HttpByteStreamProvider(std::shared_ptr<HttpTransport> transport,
                         const DesktopPortOptions& options)
      : transport_(std::move(transport)),
        connect_timeout_ms_(options.http_connect_timeout_ms),
        max_redirects_(options.http_max_redirects),
        user_agent_(options.http_user_agent.empty() ? "Lux/0.0.0"
                                                    : options.http_user_agent),
        allow_https_downgrade_(options.http_allow_https_to_http_redirect) {}

  [[nodiscard]] std::vector<std::string> Schemes() const override {
    const PortCallScope scope;
    return {"http", "https"};
  }

  absl::StatusOr<std::unique_ptr<ByteStream>> Open(
      ByteStreamRequest request,
      std::shared_ptr<ByteStreamCallbacks> callbacks) override {
    const PortCallScope scope;
    if (callbacks == nullptr || !(request.url.starts_with("http://") ||
                                  request.url.starts_with("https://"))) {
      return absl::InvalidArgumentError(
          "HTTP byte stream requires an HTTP or HTTPS URL and callbacks");
    }
    if (request.credential.has_value()) {
      return absl::UnimplementedError(
          "HTTP byte stream credentials are not supported");
    }
    HttpRequest http_request;
    http_request.url = std::move(request.url);
    http_request.request_class = request.request_class;
    http_request.connect_timeout =
        request.connect_timeout > absl::ZeroDuration()
            ? request.connect_timeout
            : absl::Milliseconds(connect_timeout_ms_);
    http_request.redirects = {.max_redirects = max_redirects_,
                              .allow_https_downgrade = allow_https_downgrade_};
    http_request.headers.push_back(
        {.name = "User-Agent", .value = user_agent_});
    http_request.headers.push_back(
        {.name = "Accept-Encoding", .value = "identity"});
    const bool zero_length = request.length == 0;
    std::optional<uint64_t> response_length =
        zero_length ? std::optional<uint64_t>(1) : request.length;
    if (response_length.has_value() && *response_length != 0 &&
        request.offset >
            std::numeric_limits<uint64_t>::max() - (*response_length - 1)) {
      response_length = std::nullopt;
    }
    if (request.offset != 0 || request.length.has_value()) {
      http_request.range =
          ByteRange{.offset = request.offset, .length = response_length};
    }
    const bool range_sent = http_request.range.has_value();
    auto http_callbacks = std::make_shared<HttpByteStreamCallbacks>(
        std::move(callbacks), request.offset, request.length, response_length,
        range_sent);
    auto handle =
        transport_->Start(std::move(http_request), std::move(http_callbacks));
    if (!handle.ok()) {
      return handle.status();
    }
    return std::unique_ptr<ByteStream>(
        std::make_unique<HttpByteStream>(std::move(*handle)));
  }

 private:
  std::shared_ptr<HttpTransport> transport_;
  int64_t connect_timeout_ms_;
  int32_t max_redirects_;
  std::string user_agent_;
  bool allow_https_downgrade_;
};

class DecodeReport {
 public:
  void SetHardwareOffered(bool offered) {
    const std::scoped_lock lock(mutex_);
    hardware_offered_ = offered;
  }

  void SetVideoDecoder(const DecoderCandidate& candidate) {
    const std::scoped_lock lock(mutex_);
    decoder_ = candidate.name;
    kind_ = candidate.kind;
  }

  [[nodiscard]] std::optional<DesktopDecodeStatistics> Snapshot() const {
    const std::scoped_lock lock(mutex_);
    if (decoder_.empty()) {
      return std::nullopt;
    }
    return DesktopDecodeStatistics{.video_decoder = decoder_,
                                   .video_decoder_kind = kind_,
                                   .surface_paths = paths_->Snapshot()};
  }

  [[nodiscard]] std::optional<std::string> Summary() const {
    const std::optional<DesktopDecodeStatistics> statistics = Snapshot();
    const std::scoped_lock lock(mutex_);
    if (!statistics.has_value() || !hardware_offered_) {
      return std::nullopt;
    }
    const SurfacePathCounters& counters = statistics->surface_paths;
    return absl::StrCat("[decode] video decoder ", statistics->video_decoder,
                        " (", DecoderKindName(statistics->video_decoder_kind),
                        "): frames cpu=", counters.cpu_frames,
                        " imported=", counters.imported_frames,
                        " mapped=", counters.mapped_frames,
                        " refused=", counters.refused_frames);
  }

  [[nodiscard]] const std::shared_ptr<SurfacePathTally>& Paths() const {
    return paths_;
  }

 private:
  const std::shared_ptr<SurfacePathTally> paths_ =
      std::make_shared<SurfacePathTally>();
  mutable std::mutex mutex_;
  std::string decoder_;
  DecoderKind kind_ = DecoderKind::kBundledSoftware;
  bool hardware_offered_ = false;
};

CandidateFilter AllowedBy(DecoderSettings settings) {
  return [settings = std::move(settings)](const DecoderCandidate& candidate,
                                          const StreamInfo& stream) {
    return !SelectDecoderCandidates(
                {candidate}, {.stream = {.info = stream,
                                         .encryption_scheme = std::nullopt,
                                         .output_mode = OutputMode::kTexture},
                              .require_secure = false,
                              .settings = settings,
                              .device = {},
                              .blocklist = kDecoderBlocklist})
                .empty();
  };
}

PresenterCapabilities ExpectedSurfaces(const DesktopPortOptions& options) {
  if (options.video_sink_factory) {
    return {};
  }
  if (options.headless) {
    return SdlGpuSurfaceCapabilities();
  }
  return SurfaceCapabilitiesFor(
      SelectPresenterBackend(options.presenter_preference,
                             DescribePresenterEnvironment(true))
          .backend);
}

class DesktopPort final : public Port,
                          public ReferenceAudioConverterProvider,
                          public DesktopWindowControl {
  struct WindowBinding final : DesktopVideoSinkObserver {
    WindowBinding(SDL_Window* window_in, std::shared_ptr<void> lifetime_in,
                  DesktopWindowObserver& observer_in)
        : window(window_in),
          lifetime(std::move(lifetime_in)),
          observer(&observer_in) {}

    void VideoSinkReleased() noexcept override {
      sink = nullptr;
      presenter = nullptr;
      observer->PresenterReleased();
    }

    SDL_Window* window;
    std::shared_ptr<void> lifetime;
    DesktopWindowObserver* observer;
    WindowPresenter* presenter = nullptr;
    DesktopVideoSink* sink = nullptr;
    PresenterChoice choice;
  };

 public:
  static absl::StatusOr<std::unique_ptr<DesktopPort>> Create(
      DesktopPortOptions options,
      std::unique_ptr<CaptionAppearanceSource> caption_appearance) {
    auto log_sink = std::make_shared<StderrLogSink>();
    std::shared_ptr<HttpTransport> transport = options.http_transport;
    if (transport == nullptr) {
      auto created = CurlHttpTransport::Create(
          {.ca_bundle_path = options.ca_bundle_path,
           .log = [log_sink](LogLevel level, std::string_view message) {
             static_cast<void>(log_sink->Log(level, message));
           }});
      if (!created.ok()) {
        return created.status();
      }
      transport = *std::move(created);
    } else if (options.ca_bundle_path.has_value()) {
      return absl::InvalidArgumentError(
          "a CA bundle applies only to the port's own HTTP transport");
    }
    return std::unique_ptr<DesktopPort>(
        new DesktopPort(std::move(options), std::move(transport),
                        std::move(log_sink), std::move(caption_appearance)));
  }

  ~DesktopPort() override { static_cast<void>(transport_->Stop()); }
  DesktopPort(const DesktopPort&) = delete;
  DesktopPort& operator=(const DesktopPort&) = delete;

  void SetControlRunner(std::shared_ptr<ControlTaskRunner> control) {
    control_runner_ = std::move(control);
  }

  void SetMonotonicClock(std::function<int64_t()> monotonic_micros) {
    monotonic_micros_ = std::move(monotonic_micros);
  }

  bool AttachWindow(SDL_Window* window, std::shared_ptr<void> lifetime,
                    DesktopWindowObserver& observer) override {
    if (window == nullptr || lifetime == nullptr || binding_ != nullptr) {
      return false;
    }
    binding_ =
        std::make_shared<WindowBinding>(window, std::move(lifetime), observer);
    return true;
  }

  [[nodiscard]] std::optional<DesktopDecodeStatistics> GetDecodeStatistics()
      const {
    return decode_report_->Snapshot();
  }

  [[nodiscard]] std::optional<DesktopPresenterStatistics>
  GetPresenterStatistics() const override {
    if (binding_ == nullptr || binding_->presenter == nullptr) {
      return std::nullopt;
    }
    const WindowPresenter& presenter = *binding_->presenter;
    return DesktopPresenterStatistics{
        .choice = binding_->choice,
        .capabilities = presenter.Capabilities(),
        .stats = presenter.Stats(),
        .target_pixels = presenter.TargetPixels(),
        .video_rect = presenter.VideoRect(),
        .pixel_density = presenter.PixelDensity()};
  }

  void DetachWindow(SDL_Window* window) override {
    if (binding_ != nullptr && binding_->window == window) {
      binding_.reset();
    }
  }

  absl::Status PresentWindowFrame(SDL_Window* window, MediaTime media_time,
                                  bool protected_content) {
    if (binding_ == nullptr || binding_->window != window ||
        binding_->sink == nullptr) {
      return absl::FailedPreconditionError("desktop video sink is unavailable");
    }
    return binding_->sink->RunFrame(media_time, protected_content);
  }

  absl::Status SetControlTaskRunner(
      const std::shared_ptr<ControlTaskRunner>& runner) override {
    if (runner == nullptr) {
      return absl::InvalidArgumentError("a port needs a control task runner");
    }
    control_runner_ = runner;
    return absl::OkStatus();
  }

  [[nodiscard]] absl::StatusOr<CaptionPreferences> GetCaptionPreferences()
      const override {
    return caption_preferences_.Get();
  }

  absl::Status SetCaptionPreferencesObserver(
      std::shared_ptr<CaptionPreferencesObserver> observer) override {
    caption_preferences_.SetObserver(std::move(observer));
    return absl::OkStatus();
  }

  [[nodiscard]] absl::StatusOr<AudioPreferences> GetAudioPreferences()
      const override {
    return audio_preferences_->Read();
  }

  absl::StatusOr<PortLimits> GetLimits() const override {
    const PortCallScope scope;
    return PortLimits{.api_version = kApiVersion,
                      .max_players = 1,
                      .truncation_guard = std::nullopt,
                      .may_refuse_start = false,
                      .playback_rates = {}};
  }

  absl::StatusOr<std::unique_ptr<Player>> CreatePlayer(
      PlayerConfig config,
      std::shared_ptr<PlayerCallbacks> callbacks) override {
    const PortCallScope scope;
    if (!active_player_.expired()) {
      return absl::ResourceExhaustedError("desktop player limit reached");
    }
    if (control_runner_ == nullptr) {
      return absl::FailedPreconditionError(
          "create a control task runner before creating a player");
    }
    DecoderSettings decoder = options_.decoder_settings;
    if (config.decoder.prefer_hardware != HardwarePreference::kAuto) {
      decoder.prefer_hardware = config.decoder.prefer_hardware;
    }
    decoder.fallback_enabled =
        decoder.fallback_enabled && config.decoder.fallback_enabled;
    decoder.blocklist_extra_decoders.insert(
        decoder.blocklist_extra_decoders.end(),
        config.decoder.blocklist_extra_decoders.begin(),
        config.decoder.blocklist_extra_decoders.end());
    decoder.blocklist_ignored_entries.insert(
        decoder.blocklist_ignored_entries.end(),
        config.decoder.blocklist_ignored_entries.begin(),
        config.decoder.blocklist_ignored_entries.end());
    config.decoder = decoder;
    auto display_policy = std::make_shared<const DisplayPolicy>(
        DeviceProfile{.port = "desktop",
                      .os_version = options_.device.os_version,
                      .device_model = options_.device.device_model,
                      .gpu_vendor = options_.device.gpu_vendor,
                      .gpu_device = options_.device.gpu_device,
                      .driver_version = options_.device.driver_version},
        decoder.blocklist_ignored_entries);
    if (display_policy->RateMatchBlock() != nullptr) {
      static_cast<void>(log_sink_->Log(
          LogLevel::kWarning,
          absl::StrCat("[render] ", display_policy->DescribeRateMatchBlock())));
    }
    config.display = display_policy->Apply(config.display);
    decoder_settings_ = std::move(decoder);
    audio_converters_.clear();
    decode_report_ = std::make_shared<DecodeReport>();
    ApplyDecodePolicy();
    auto probe = std::make_shared<PlayerClockProbe>();
    clock_probe_ = probe;
    auto player =
        CreateReferencePlayer(std::move(config), std::move(callbacks), *this,
                              control_runner_, monotonic_micros_);
    if (!player.ok()) {
      clock_probe_.reset();
      return player.status();
    }
    auto lease = std::make_shared<int>(0);
    active_player_ = lease;
    return std::unique_ptr<Player>(
        new LeasedPlayer(std::move(*player), std::move(lease), std::move(probe),
                         decode_report_, log_sink_, std::move(display_policy)));
  }

  absl::StatusOr<DecodingCapability> QueryDecoding(
      const CapabilityRequest& request) const override {
    const PortCallScope scope;
    return capabilities_.QueryDecoding(request);
  }

  absl::StatusOr<bool> CanChangeType(const StreamConfig& from,
                                     const StreamConfig& to) const override {
    const PortCallScope scope;
    return capabilities_.CanChangeType(from, to);
  }

  absl::StatusOr<std::vector<DecoderCandidate>> GetDecoderCandidates(
      StreamType type) const override {
    const PortCallScope scope;
    auto candidates = components_.GetDecoderCandidates(type);
    if (candidates.ok() && !hardware_offered_) {
      std::erase_if(*candidates, [](const DecoderCandidate& candidate) {
        return candidate.kind == DecoderKind::kHardware;
      });
    }
    return candidates;
  }

  absl::StatusOr<std::unique_ptr<Decoder>> CreateDecoder(
      const DecoderCandidate& candidate, StreamConfig config, SeekTicket ticket,
      std::shared_ptr<DecoderCallbacks> callbacks) override {
    const PortCallScope scope;
    const bool video = config.info.type() == StreamType::kVideo;
    auto decoder = components_.CreateDecoder(candidate, std::move(config),
                                             ticket, std::move(callbacks));
    if (video && decoder.ok()) {
      decode_report_->SetVideoDecoder(candidate);
    }
    return decoder;
  }

  absl::StatusOr<std::unique_ptr<VideoSink>> CreateVideoSink(
      OutputMode mode) override {
    const PortCallScope scope;
    if (options_.video_sink_factory) {
      return options_.video_sink_factory(mode);
    }
    if (mode != OutputMode::kTexture) {
      return absl::UnimplementedError(
          "the desktop port supports texture video output only");
    }
    if (options_.headless) {
      if (options_.av_sync_capture != nullptr) {
        return std::unique_ptr<VideoSink>(std::make_unique<CapturingVideoSink>(
            options_.av_sync_capture, options_.av_sync_overlay));
      }
      return std::unique_ptr<VideoSink>(std::make_unique<HeadlessVideoSink>(
          control_runner_,
          [probe = clock_probe_]() -> std::optional<MediaTime> {
            if (probe == nullptr || probe->player == nullptr) {
              return std::nullopt;
            }
            const absl::StatusOr<PlaybackSnapshot> snapshot =
                probe->player->GetSnapshot();
            if (!snapshot.ok()) {
              return std::nullopt;
            }
            return snapshot->media_time;
          },
          decode_report_->Paths(), options_.headless_display));
    }
    if (binding_ == nullptr) {
      return absl::FailedPreconditionError(
          "a desktop window must be attached before loading video");
    }
    if (binding_->presenter != nullptr) {
      return absl::FailedPreconditionError(
          "the desktop window already has a video sink");
    }
    absl::StatusOr<CreatedPresenter> created = CreateDesktopPresenter(
        {.window = binding_->window,
         .preference = options_.presenter_preference,
         .offscreen_logical_size = {.width = 640, .height = 360},
         .ambient = options_.ambient});
    if (!created.ok()) {
      return created.status();
    }
    if (!created->choice.preference_honoured && !presenter_warning_logged_) {
      presenter_warning_logged_ = true;
      static_cast<void>(log_sink_->Log(
          LogLevel::kWarning,
          absl::StrCat("[render] the requested presenter was not used: ",
                       created->choice.reason)));
    }
    created->presenter->SetWindowLifetime(binding_->lifetime);
    WindowPresenter* const presenter_ptr = created->presenter.get();
    binding_->presenter = presenter_ptr;
    binding_->choice = created->choice;
    binding_->observer->PresenterAttached(*presenter_ptr);
    std::shared_ptr<Presenter> shared_presenter(std::move(created->presenter));
    surfaces_ = shared_presenter->Capabilities();
    ApplyDecodePolicy();
    auto sink = std::make_unique<DesktopVideoSink>(
        std::move(shared_presenter), binding_, decode_report_->Paths());
    binding_->sink = sink.get();
    return std::unique_ptr<VideoSink>(std::move(sink));
  }

  absl::StatusOr<std::unique_ptr<AudioSink>> CreateAudioSink() override {
    const PortCallScope scope;
    if (options_.audio_sink_factory) {
      return options_.audio_sink_factory();
    }
    AudioSinkOptions sink_options;
    sink_options.device_name = options_.audio_output_device;
    if (options_.headless) {
      if (options_.av_sync_capture != nullptr) {
        return std::unique_ptr<AudioSink>(
            std::make_unique<CapturingAudioSink>(options_.av_sync_capture));
      }
      if (UsesPacedHeadlessAudio()) {
        PacedAudioSinkOptions paced_options;
        paced_options.log = log_sink_;
        paced_options.wait = [](std::chrono::nanoseconds duration) {
          SDL_DelayNS(static_cast<Uint64>(duration.count()));
        };
        return std::unique_ptr<AudioSink>(
            std::make_unique<PacedAudioSink>(std::move(paced_options)));
      }
      sink_options.driver = "dummy";
    }
    sink_options.log = log_sink_;
    return std::unique_ptr<AudioSink>(
        std::make_unique<DesktopAudioSink>(std::move(sink_options)));
  }

  absl::StatusOr<std::shared_ptr<ControlTaskRunner>> CreateTaskRunner(
      TaskPriority priority, BlockingPolicy blocking) override {
    const PortCallScope scope;
    static_cast<void>(priority);
    static_cast<void>(blocking);
    if (control_runner_ == nullptr) {
      control_runner_ = std::make_shared<DesktopTaskRunner>();
    }
    return control_runner_;
  }

  absl::StatusOr<std::shared_ptr<HttpTransport>> GetHttpTransport() override {
    const PortCallScope scope;
    return transport_;
  }

  std::shared_ptr<CryptoProvider> GetCryptoProvider() override {
    const PortCallScope scope;
    return crypto_;
  }

  [[nodiscard]] std::shared_ptr<const SubtitleCharsetConverter>
  GetSubtitleCharsetConverter() const override {
    return subtitle_charset_converter_;
  }

  [[nodiscard]] std::shared_ptr<const SystemFontProvider>
  GetSystemFontProvider() const override {
    return system_font_provider_;
  }

  std::vector<std::shared_ptr<ByteStreamProvider>> ByteStreamProviders()
      const override {
    const PortCallScope scope;
    return {file_provider_, http_provider_, udp_provider_, rtmp_provider_,
            srt_provider_};
  }

  std::vector<std::shared_ptr<ElementaryStreamProvider>>
  ElementaryStreamProviders() const override {
    const PortCallScope scope;
    return {rtsp_provider_};
  }

  absl::StatusOr<FallbackProbe> ProbeFallbackDemuxer(
      std::span<const uint8_t> window,
      std::string_view name_hint) const override {
    const PortCallScope scope;
    return fallback_provider_.ProbeFallbackDemuxer(window, name_hint);
  }

  absl::StatusOr<std::unique_ptr<FallbackDemuxer>> OpenFallbackDemuxer(
      FallbackDemuxerRequest request,
      std::shared_ptr<FallbackByteSource> source,
      std::shared_ptr<FallbackDemuxerCallbacks> callbacks) override {
    const PortCallScope scope;
    return fallback_provider_.OpenFallbackDemuxer(
        std::move(request), std::move(source), std::move(callbacks));
  }

  absl::Status Log(LogLevel level, std::string_view redacted_message) override {
    const PortCallScope scope;
    return log_sink_->Log(level, redacted_message);
  }

  BufferBudgets GetBufferBudgets() const override {
    const PortCallScope scope;
    return options_.buffer_budgets;
  }

  absl::Status SetMemoryPressureObserver(
      std::shared_ptr<MemoryPressureObserver> observer) override {
    const PortCallScope scope;
    memory_pressure_observer_ = std::move(observer);
    return absl::OkStatus();
  }

  absl::StatusOr<std::vector<float>> ConvertAudio(
      const StreamConfig& stream, const DecodedAudioBuffer& buffer) override {
    auto block = ConvertAudioBlock(stream, buffer);
    if (!block.ok()) {
      return block.status();
    }
    return std::move(block->samples);
  }

  absl::StatusOr<ConvertedAudioBlock> ConvertAudioBlock(
      const StreamConfig& stream, const DecodedAudioBuffer& buffer) override {
    auto converter = AudioConverterFor(stream);
    if (!converter.ok()) {
      return converter.status();
    }
    const auto* format = std::get_if<AudioInfo>(&stream.info.format);
    auto converted = (*converter)->Convert(buffer, format->channel_mask);
    if (!converted.ok()) {
      return converted.status();
    }
    return ConvertedAudioBlock{.samples = std::move(converted->samples),
                               .content_start = converted->presentation_time,
                               .content_duration = converted->content_duration};
  }

  absl::StatusOr<ConvertedAudioBlock> DrainAudio(const StreamConfig& stream,
                                                 AudioDrainMode mode) override {
    const auto found = audio_converters_.find(stream.info.track_id);
    if (found == audio_converters_.end()) {
      return ConvertedAudioBlock{.samples = {},
                                 .content_start = MediaTime::Unknown(),
                                 .content_duration = TimeDelta::Zero()};
    }
    auto drained = found->second->Drain();
    if (!drained.ok()) {
      return drained.status();
    }
    if (mode == AudioDrainMode::kDiscontinuity) {
      found->second->Reset();
    }
    return ConvertedAudioBlock{.samples = std::move(drained->samples),
                               .content_start = drained->presentation_time,
                               .content_duration = drained->content_duration};
  }

  absl::Status SetAudioVolume(double volume) override {
    audio_volume_ = volume;
    for (auto& [track_id, converter] : audio_converters_) {
      static_cast<void>(track_id);
      auto status = converter->SetVolume(static_cast<float>(volume));
      if (!status.ok()) {
        return status;
      }
    }
    return absl::OkStatus();
  }

  absl::Status SetAudioRate(double rate) override {
    if (rate == 0) {
      return absl::OkStatus();
    }
    audio_rate_ = rate;
    for (auto& [track_id, converter] : audio_converters_) {
      static_cast<void>(track_id);
      auto status = converter->SetTimeStretchRatio(rate);
      if (!status.ok()) {
        return status;
      }
    }
    return absl::OkStatus();
  }

  absl::Status SetAudioPreservesPitch(bool preserves_pitch) override {
    audio_preserves_pitch_ = preserves_pitch;
    for (auto& [track_id, converter] : audio_converters_) {
      static_cast<void>(track_id);
      converter->SetPreservesPitch(preserves_pitch);
    }
    return absl::OkStatus();
  }

  absl::Status ConfigureAudioRateRange(double minimum_rate,
                                       double maximum_rate) override {
    if (!std::isfinite(minimum_rate) || !std::isfinite(maximum_rate) ||
        minimum_rate < 0.25 || minimum_rate > maximum_rate ||
        maximum_rate > 4.0) {
      return absl::InvalidArgumentError("audio playback rate bounds invalid");
    }
    minimum_audible_rate_ = minimum_rate;
    maximum_audible_rate_ = maximum_rate;
    return absl::OkStatus();
  }

  void ResetAudioConverters() override {
    for (auto& [track_id, converter] : audio_converters_) {
      static_cast<void>(track_id);
      converter->Reset();
    }
  }

 private:
  absl::StatusOr<AudioConverter*> AudioConverterFor(
      const StreamConfig& stream) {
    const auto* format = std::get_if<AudioInfo>(&stream.info.format);
    if (format == nullptr) {
      return absl::InvalidArgumentError(
          "audio conversion needs an audio track");
    }
    auto found = audio_converters_.find(stream.info.track_id);
    if (found != audio_converters_.end()) {
      return found->second.get();
    }
    AudioConversionConfig conversion;
    conversion.output_sample_rate = format->sample_rate;
    conversion.output_channel_count = format->channel_count;
    conversion.output_channel_mask = format->channel_mask;
    conversion.preserves_pitch = audio_preserves_pitch_;
    conversion.minimum_audible_rate = minimum_audible_rate_;
    conversion.maximum_audible_rate = maximum_audible_rate_;
    auto converter = AudioConverter::Create(conversion);
    if (!converter.ok()) {
      return converter.status();
    }
    auto status = (*converter)->SetVolume(static_cast<float>(audio_volume_));
    if (!status.ok()) {
      return status;
    }
    if (audio_rate_ > 0) {
      status = (*converter)->SetTimeStretchRatio(audio_rate_);
      if (!status.ok()) {
        return status;
      }
    }
    return audio_converters_
        .emplace(stream.info.track_id, std::move(*converter))
        .first->second.get();
  }

  class LeasedPlayer final : public Player, public ReferencePlayerTestHooks {
   public:
    LeasedPlayer(std::unique_ptr<Player> player, std::shared_ptr<int> lease,
                 std::shared_ptr<PlayerClockProbe> probe,
                 std::shared_ptr<DecodeReport> report,
                 std::shared_ptr<StderrLogSink> log_sink,
                 std::shared_ptr<const DisplayPolicy> display_policy)
        : player_(std::move(player)),
          lease_(std::move(lease)),
          probe_(std::move(probe)),
          report_(std::move(report)),
          log_sink_(std::move(log_sink)),
          display_policy_(std::move(display_policy)) {
      probe_->player = player_.get();
    }
    LeasedPlayer(const LeasedPlayer&) = delete;
    LeasedPlayer& operator=(const LeasedPlayer&) = delete;
    ~LeasedPlayer() override {
      probe_->player = nullptr;
      if (const std::optional<std::string> summary = report_->Summary()) {
        static_cast<void>(log_sink_->Log(LogLevel::kInfo, *summary));
      }
    }
    absl::Status WriteSamples(SeekTicket ticket, uint32_t track_id,
                              std::span<const EncodedSample> samples) override {
      return player_->WriteSamples(ticket, track_id, samples);
    }
    absl::Status WriteFragment(SeekTicket ticket, uint32_t requested_track,
                               const MediaFragment& fragment) override {
      return player_->WriteFragment(ticket, requested_track, fragment);
    }
    absl::Status EndOfStream(SeekTicket ticket, uint32_t track_id) override {
      return player_->EndOfStream(ticket, track_id);
    }
    absl::Status Seek(SeekTicket ticket, MediaTime position) override {
      return player_->Seek(ticket, position);
    }
    absl::Status Flush(SeekTicket ticket) override {
      return player_->Flush(ticket);
    }
    absl::Status SetPlaybackRate(double rate) override {
      return player_->SetPlaybackRate(rate);
    }
    absl::Status SetPreservesPitch(bool preserves_pitch) override {
      return player_->SetPreservesPitch(preserves_pitch);
    }
    absl::Status SetTimeline(const Timeline& timeline) override {
      return player_->SetTimeline(timeline);
    }
    absl::Status SetDisplaySettings(const DisplaySettings& display) override {
      return player_->SetDisplaySettings(display_policy_->Apply(display));
    }
    absl::Status SetVolume(double volume) override {
      return player_->SetVolume(volume);
    }
    absl::Status SetBounds(uint32_t track_id, OutputBounds bounds) override {
      return player_->SetBounds(track_id, bounds);
    }
    absl::StatusOr<PlaybackSnapshot> GetSnapshot() const override {
      return player_->GetSnapshot();
    }
    absl::StatusOr<std::optional<DecodedVideoFrame>> GetCurrentFrame(
        uint32_t track_id) const override {
      return player_->GetCurrentFrame(track_id);
    }
    absl::Status Stop() override { return player_->Stop(); }
    absl::Status InjectError(PortError error) override {
      auto* hooks = dynamic_cast<ReferencePlayerTestHooks*>(player_.get());
      if (hooks == nullptr) {
        return absl::UnimplementedError("the player has no error injection");
      }
      return hooks->InjectError(std::move(error));
    }

   private:
    std::unique_ptr<Player> player_;
    std::shared_ptr<int> lease_;
    std::shared_ptr<PlayerClockProbe> probe_;
    std::shared_ptr<DecodeReport> report_;
    std::shared_ptr<StderrLogSink> log_sink_;
    std::shared_ptr<const DisplayPolicy> display_policy_;
  };

  DesktopPort(DesktopPortOptions options,
              std::shared_ptr<HttpTransport> transport,
              std::shared_ptr<StderrLogSink> log_sink,
              std::unique_ptr<CaptionAppearanceSource> caption_appearance)
      : options_(std::move(options)),
        transport_(std::move(transport)),
        log_sink_(std::move(log_sink)),
        file_provider_(std::make_shared<FileByteStreamProvider>()),
        http_provider_(
            std::make_shared<HttpByteStreamProvider>(transport_, options_)),
        udp_provider_(
            std::make_shared<UdpByteStreamProvider>(UdpProviderOptions{
                .multicast_interface = options_.udp_multicast_interface,
                .source_filter = options_.udp_multicast_source_filter,
                .receive_buffer_bytes = options_.udp_receive_buffer_bytes,
                .jitter_buffer_ms = options_.udp_jitter_buffer_ms})),
        rtmp_provider_(
            std::make_shared<RtmpByteStreamProvider>(RtmpProviderOptions{
                .connect_timeout_ms = options_.rtmp_connect_timeout_ms,
                .ca_bundle_path = options_.ca_bundle_path})),
        rtsp_provider_(
            std::make_shared<RtspElementaryStreamProvider>(RtspProviderOptions{
                .connect_timeout_ms = options_.rtsp_connect_timeout_ms,
                .jitter_buffer_ms = options_.rtsp_jitter_buffer_ms,
                .crypto = crypto_})),
        srt_provider_(std::make_shared<SrtByteStreamProvider>(options_.srt)),
        capabilities_({.disabled_decoders = options_.disabled_decoders,
                       .max_video_height = options_.max_video_height,
                       .hardware_decode_offered = false,
                       .candidate_allowed = {}},
                      MakeDecoderProbe()),
        components_({.video_threads = options_.video_threads,
                     .av1_apply_film_grain = options_.av1_apply_film_grain,
                     .av1_max_frame_delay = options_.av1_max_frame_delay,
                     .av1_operating_point = options_.av1_operating_point,
                     .max_video_pixels = kDefaultMaxVideoPixels,
                     .videotoolbox_frame_wrapper = MakeHardwareFrameWrapper()},
                    MakeDecoderProbe()),
        decoder_settings_(options_.decoder_settings),
        surfaces_(ExpectedSurfaces(options_)),
        caption_preferences_(caption_appearance
                                 ? std::move(caption_appearance)
                                 : CreateCaptionAppearanceSource()) {
    ApplyDecodePolicy();
  }

  void ApplyDecodePolicy() {
    hardware_offered_ =
        HardwareDecodeOffered(decoder_settings_.prefer_hardware, surfaces_);
    decode_report_->SetHardwareOffered(hardware_offered_);
    capabilities_.SetDecodePolicy(hardware_offered_,
                                  AllowedBy(decoder_settings_));
  }

  DesktopPortOptions options_;
  std::shared_ptr<WindowBinding> binding_;
  bool presenter_warning_logged_ = false;
  std::shared_ptr<HttpTransport> transport_;
  std::shared_ptr<StderrLogSink> log_sink_;
  std::shared_ptr<CryptoProvider> crypto_ =
      std::make_shared<OpenSslCryptoProvider>();
  std::shared_ptr<const SubtitleCharsetConverter> subtitle_charset_converter_ =
      CreatePlatformSubtitleCharsetConverter();
  std::shared_ptr<FileByteStreamProvider> file_provider_;
  std::shared_ptr<HttpByteStreamProvider> http_provider_;
  std::shared_ptr<UdpByteStreamProvider> udp_provider_;
  std::shared_ptr<RtmpByteStreamProvider> rtmp_provider_;
  std::shared_ptr<RtspElementaryStreamProvider> rtsp_provider_;
  std::shared_ptr<SrtByteStreamProvider> srt_provider_;
  DesktopCapabilityProvider capabilities_;
  DesktopComponentFactory components_;
  DecoderSettings decoder_settings_;
  PresenterCapabilities surfaces_;
  std::atomic<bool> hardware_offered_{false};
  std::shared_ptr<DecodeReport> decode_report_ =
      std::make_shared<DecodeReport>();
  DesktopCaptionPreferences caption_preferences_;
  std::shared_ptr<const SystemFontProvider> system_font_provider_ =
      CreateSystemFontProvider();
  std::unique_ptr<AudioPreferenceSource> audio_preferences_ =
      CreateAudioPreferenceSource();
  FfmpegFallbackProvider fallback_provider_;
  std::shared_ptr<MemoryPressureObserver> memory_pressure_observer_;
  std::shared_ptr<ControlTaskRunner> control_runner_;
  std::function<int64_t()> monotonic_micros_;
  std::weak_ptr<int> active_player_;
  std::shared_ptr<PlayerClockProbe> clock_probe_;
  std::unordered_map<uint32_t, std::unique_ptr<AudioConverter>>
      audio_converters_;
  double audio_volume_ = 1.0;
  double audio_rate_ = 1.0;
  bool audio_preserves_pitch_ = true;
  double minimum_audible_rate_ = 0.25;
  double maximum_audible_rate_ = 4.0;
};

}

absl::StatusOr<std::unique_ptr<Port>> CreatePort(DesktopPortOptions options) {
  return CreatePort(std::move(options), nullptr);
}

absl::StatusOr<std::unique_ptr<Port>> CreatePort(
    DesktopPortOptions options,
    std::unique_ptr<CaptionAppearanceSource> caption_appearance) {
  auto port =
      DesktopPort::Create(std::move(options), std::move(caption_appearance));
  if (!port.ok()) {
    return port.status();
  }
  return std::unique_ptr<Port>(std::move(*port));
}

std::optional<DesktopDecodeStatistics> GetDesktopDecodeStatistics(
    const Port& port) {
  const auto* desktop = dynamic_cast<const DesktopPort*>(&port);
  if (desktop == nullptr) {
    return std::nullopt;
  }
  return desktop->GetDecodeStatistics();
}

DesktopWindowControl* GetDesktopWindowControl(Port& port) {
  return dynamic_cast<DesktopWindowControl*>(&port);
}

absl::Status PresentDesktopWindowFrame(Port& port, SDL_Window* window,
                                       MediaTime media_time,
                                       bool protected_content) {
  auto* desktop = dynamic_cast<DesktopPort*>(&port);
  if (desktop == nullptr) {
    return absl::FailedPreconditionError("not a desktop port");
  }
  return desktop->PresentWindowFrame(window, media_time, protected_content);
}

}

namespace penumbra {

absl::StatusOr<std::unique_ptr<Port>> CreateDefaultPort(
    bool headless, const std::optional<std::string>& ca_bundle_path,
    DisplayBox headless_display, PortServices services) {
  desktop::DesktopPortOptions options;
  options.http_transport = std::move(services.http_transport);
  options.headless = headless;
  options.headless_display = headless_display;
  options.ca_bundle_path = ca_bundle_path;
  {
    auto& factories = desktop::DefaultSinkFactoriesState();
    const std::scoped_lock lock(factories.mutex);
    options.audio_sink_factory = factories.audio;
    options.video_sink_factory = factories.video;
  }
  return desktop::CreatePort(std::move(options));
}

absl::Status desktop::SetControlTaskRunnerForTesting(
    Port& port, std::shared_ptr<ControlTaskRunner> control) {
  auto* desktop_port = dynamic_cast<desktop::DesktopPort*>(&port);
  if (desktop_port == nullptr || control == nullptr) {
    return absl::InvalidArgumentError("invalid desktop control runner");
  }
  desktop_port->SetControlRunner(std::move(control));
  return absl::OkStatus();
}

absl::Status desktop::SetMonotonicClockForTesting(
    Port& port, std::function<int64_t()> monotonic_micros) {
  auto* desktop_port = dynamic_cast<desktop::DesktopPort*>(&port);
  if (desktop_port == nullptr || monotonic_micros == nullptr) {
    return absl::InvalidArgumentError("invalid desktop clock");
  }
  desktop_port->SetMonotonicClock(std::move(monotonic_micros));
  return absl::OkStatus();
}

absl::Status desktop::InjectPlayerErrorForTesting(Player& player,
                                                  PortError error) {
  auto* hooks = dynamic_cast<ReferencePlayerTestHooks*>(&player);
  if (hooks == nullptr) {
    return absl::InvalidArgumentError("not a desktop player");
  }
  return hooks->InjectError(std::move(error));
}

void desktop::SetDefaultAudioSinkFactoryForTesting(
    std::function<absl::StatusOr<std::unique_ptr<AudioSink>>()> factory) {
  auto& factories = desktop::DefaultSinkFactoriesState();
  const std::scoped_lock lock(factories.mutex);
  factories.audio = std::move(factory);
}

void desktop::SetDefaultVideoSinkFactoryForTesting(
    std::function<absl::StatusOr<std::unique_ptr<VideoSink>>(OutputMode)>
        factory) {
  auto& factories = desktop::DefaultSinkFactoriesState();
  const std::scoped_lock lock(factories.mutex);
  factories.video = std::move(factory);
}

}
