#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <ios>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/numbers.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "gtest/gtest.h"
#include "http_test_server.h"
#include "penumbra/desktop/decode_test_util.h"
#include "penumbra/desktop/desktop_port.h"
#include "penumbra/desktop/video/presentation_timing.h"
#include "penumbra/desktop/video/video_sink.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/http_transport.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/interface/task_runner.h"
#include "penumbra_conformance/conformance.h"
#include "penumbra_conformance/control_runner_adapter.h"
#include "penumbra_conformance/port_harness.h"
#include "recording_presenter.h"
#include "umbra/base/task_runner.h"
#include "umbra/base/test_support/test_task_environment.h"
#include "umbra/source/file_url.h"

namespace penumbra::desktop::test {
namespace {

class DesktopHarness final : public conformance::PortHarness {
 public:
  explicit DesktopHarness(std::shared_ptr<ControlTaskRunner> control) {
    auto result = CreatePort({.headless = true,
                              .av_sync_capture = {},
                              .display_rate_match = DisplayRateMatch::kSeamless,
                              .audio_output_device = {},
                              .video_threads = 1,
                              .av1_apply_film_grain = true,
                              .av1_max_frame_delay = 0,
                              .av1_operating_point = 0,
                              .disabled_decoders = {},
                              .max_video_height = 0,
                              .decoder_settings = {},
                              .http_connect_timeout_ms = 10000,
                              .http_read_timeout_ms = 20000,
                              .http_max_redirects = 20,
                              .http_user_agent = {},
                              .http_allow_https_to_http_redirect = false,
                              .buffer_budgets = {},
                              .ca_bundle_path = {},
                              .audio_sink_factory = {},
                              .video_sink_factory = [this](OutputMode mode) {
                                return CreateRecordingVideoSink(mode);
                              }});
    if (result.ok()) {
      port_ = std::move(*result);
      static_cast<void>(
          SetControlTaskRunnerForTesting(*port_, std::move(control)));
      static_cast<void>(SetMonotonicClockForTesting(
          *port_,
          [now = now_micros_, start = std::chrono::steady_clock::now()] {
            return now->load() +
                   std::chrono::duration_cast<std::chrono::microseconds>(
                       std::chrono::steady_clock::now() - start)
                       .count();
          }));
    }
  }

  Port& UnderTest() override { return *port_; }

  absl::Status InjectError(Player& player, const PortError& error) override {
    return InjectPlayerErrorForTesting(player, error);
  }

  absl::Status AdvancePlayback(Player& player,
                               absl::Duration elapsed) override {
    static_cast<void>(player);
    now_micros_->fetch_add(absl::ToInt64Microseconds(elapsed));
    return absl::OkStatus();
  }

  absl::StatusOr<conformance::DecoderVideoFixture> LoadDecoderVideoFixture()
      override {
    auto stream = decode_test::ReadFirstStream("h264_high_bframes.mp4",
                                               StreamType::kVideo);
    if (!stream.ok()) {
      return stream.status();
    }
    const auto times = decode_test::SortedPresentationMicros(*stream);
    const auto& video = std::get<VideoInfo>(stream->info.format);
    conformance::DecoderVideoFixture fixture;
    fixture.config.info = stream->info;
    fixture.config.output_mode = OutputMode::kTexture;
    fixture.samples = std::move(stream->samples);
    for (const int64_t time : times) {
      fixture.presentation_times.push_back(MediaTime::FromMicroseconds(time));
    }
    fixture.width = video.coded_width;
    fixture.height = video.coded_height;
    fixture.frame_digests =
        decode_test::ReadFrameMd5("h264_high_bframes.mp4.framemd5");
    if (fixture.frame_digests.empty()) {
      return absl::NotFoundError("decoder reference frame digests are missing");
    }
    fixture.digest_frame = decode_test::DigestVideoFrame;
    return fixture;
  }

  absl::StatusOr<conformance::DecoderAudioFixture> LoadDecoderAudioFixture()
      override {
    auto stream = decode_test::ReadFirstStream("flac.flac", StreamType::kAudio);
    if (!stream.ok()) {
      return stream.status();
    }
    auto reference = decode_test::ReferenceDecode(*stream);
    if (!reference.ok()) {
      return reference.status();
    }
    if (reference->audio.empty()) {
      return absl::InvalidArgumentError("audio fixture has no decoded output");
    }
    conformance::DecoderAudioFixture fixture;
    fixture.config.info = stream->info;
    fixture.samples = std::move(stream->samples);
    fixture.sample_rate = reference->audio.front().sample_rate;
    fixture.channel_count = reference->audio.front().channel_count;
    fixture.format = reference->audio.front().format;
    for (const auto& buffer : reference->audio) {
      fixture.presentation_times.push_back(buffer.presentation_time);
      fixture.frame_counts.push_back(buffer.frame_count);
      fixture.buffer_digests.push_back(decode_test::DigestAudioBuffer(buffer));
    }
    fixture.digest_buffer = decode_test::DigestAudioBuffer;
    return fixture;
  }

  absl::StatusOr<conformance::PresentationFixture> LoadPresentationFixture()
      override {
    constexpr uint32_t kVideoTrackId = 1;
    constexpr uint32_t kAudioTrackId = 2;
    constexpr size_t kVideoFrames = 12;
    auto video = decode_test::ReadFirstStream("h264_high_bframes.mp4",
                                              StreamType::kVideo);
    if (!video.ok()) {
      return video.status();
    }
    auto audio = decode_test::ReadFirstStream("flac.flac", StreamType::kAudio);
    if (!audio.ok()) {
      return audio.status();
    }
    auto reference = decode_test::ReferenceDecode(*audio);
    if (!reference.ok()) {
      return reference.status();
    }
    if (video->samples.size() < kVideoFrames || reference->audio.empty()) {
      return absl::InvalidArgumentError("presentation fixture is too short");
    }
    video->samples.resize(kVideoFrames);
    const auto times = decode_test::SortedPresentationMicros(*video);
    const int64_t frame_micros = times.size() > 1 ? times[1] - times[0] : 0;
    conformance::PresentationFixture fixture;
    video->info.track_id = kVideoTrackId;
    audio->info.track_id = kAudioTrackId;
    fixture.video.info = video->info;
    fixture.video.output_mode = OutputMode::kTexture;
    fixture.audio.info = audio->info;
    fixture.video_samples = std::move(video->samples);
    fixture.audio_samples = std::move(audio->samples);
    for (auto& sample : fixture.video_samples) {
      sample.track_id = kVideoTrackId;
    }
    for (auto& sample : fixture.audio_samples) {
      sample.track_id = kAudioTrackId;
    }
    const auto& last = reference->audio.back();
    fixture.video_preroll_samples = 6;
    fixture.audio_preroll_samples = 3;
    fixture.video_end =
        MediaTime::FromMicroseconds(times.back() + frame_micros);
    fixture.audio_end =
        last.presentation_time +
        TimeDelta::FromMicroseconds(int64_t{last.frame_count} * 1'000'000 /
                                    last.sample_rate);
    fixture.steppable_clock = false;
    return fixture;
  }

  absl::StatusOr<std::string> ServeHttp(
      const conformance::HttpFixture& fixture) override {
    const bool unreachable = fixture.unreachable;
    auto server = HttpTestServer::Start(
        false, [fixture = conformance::HttpFixture(fixture)](
                   ServerConnection& connection, const ServerRequest& request) {
          static_cast<void>(request);
          size_t length = 0;
          for (const std::string& chunk : fixture.chunks) {
            length += chunk.size();
          }
          if (!SendHead(connection, fixture.status,
                        {{.name = "Content-Type",
                          .value = "application/octet-stream"},
                         {.name = "Content-Length",
                          .value = absl::StrCat(length)}})) {
            return;
          }
          for (const std::string& chunk : fixture.chunks) {
            if (!connection.Open() || !connection.Write(chunk)) {
              return;
            }
          }
        });
    if (!server.ok()) {
      return server.status();
    }
    std::string url = absl::StrCat((*server)->BaseUrl(), "/fixture");
    if (unreachable) {
      (*server)->Stop();
    } else {
      servers_.push_back(std::move(*server));
    }
    return url;
  }

  absl::StatusOr<conformance::FallbackClip> LoadFallbackClip() override {
    const std::string name = "h264_mp3.avi";
    std::ifstream file(absl::StrCat(LUX_FALLBACK_FIXTURE_DIR, "/", name),
                       std::ios::binary);
    if (!file.good()) {
      return absl::NotFoundError("the fallback demuxer clip is missing");
    }
    return conformance::FallbackClip{
        .bytes = std::vector<uint8_t>(std::istreambuf_iterator<char>(file),
                                      std::istreambuf_iterator<char>()),
        .name_hint = name};
  }

  absl::StatusOr<conformance::ByteStreamFixture> LoadByteStreamFixture()
      override {
    conformance::HttpFixture response;
    response.chunks = {"conformance byte stream"};
    auto url = ServeHttp(response);
    if (!url.ok()) {
      return url.status();
    }
    const std::string& body = response.chunks.front();
    return conformance::ByteStreamFixture{.url = std::move(*url),
                                          .bytes = {body.begin(), body.end()},
                                          .seekable = false};
  }

  absl::StatusOr<conformance::ByteStreamFixture> LoadByteStreamRangeFixture()
      override {
    auto clip = LoadFallbackClip();
    if (!clip.ok()) {
      return clip.status();
    }
    auto url = umbra::source::FileUrlFromPath(
        absl::StrCat(LUX_FALLBACK_FIXTURE_DIR, "/", clip->name_hint));
    if (!url.ok()) {
      return url.status();
    }
    return conformance::ByteStreamFixture{.url = std::move(*url),
                                          .bytes = std::move(clip->bytes),
                                          .seekable = true};
  }

  absl::StatusOr<conformance::ByteStreamFixture>
  LoadByteStreamHttpRangeFixture() override {
    auto clip = LoadFallbackClip();
    if (!clip.ok()) {
      return clip.status();
    }
    const auto content_ptr = std::make_shared<const std::string>(
        clip->bytes.begin(), clip->bytes.end());
    auto server = HttpTestServer::Start(
        false, [content_ptr](ServerConnection& connection,
                             const ServerRequest& request) {
          const std::string& content = *content_ptr;
          std::vector<ServerHeader> headers = {
              {.name = "Accept-Ranges", .value = "bytes"},
              {.name = "Content-Type", .value = "application/octet-stream"}};
          const auto range_header = request.headers.find("range");
          if (range_header == request.headers.end() ||
              !std::string_view(range_header->second).starts_with("bytes=")) {
            headers.push_back({.name = "Content-Length",
                               .value = absl::StrCat(content.size())});
            test::SendHead(connection, 200, headers);
            connection.Write(content);
            return;
          }
          const std::string_view range(range_header->second);
          const std::string_view spec = range.substr(6);
          const size_t dash = spec.find('-');
          uint64_t first = 0;
          uint64_t last =
              content.empty() ? 0 : static_cast<uint64_t>(content.size() - 1);
          if (dash == std::string_view::npos ||
              !absl::SimpleAtoi(spec.substr(0, dash), &first) ||
              (dash + 1 < spec.size() &&
               !absl::SimpleAtoi(spec.substr(dash + 1), &last)) ||
              content.empty() || first >= content.size() || last < first) {
            test::SendResponse(
                connection, 416,
                {{.name = "Content-Range",
                  .value = absl::StrCat("bytes */", content.size())}},
                "");
            return;
          }
          last = std::min<uint64_t>(last, content.size() - 1);
          headers.push_back({.name = "Content-Range",
                             .value = absl::StrCat("bytes ", first, "-", last,
                                                   "/", content.size())});
          headers.push_back({.name = "Content-Length",
                             .value = absl::StrCat(last - first + 1)});
          test::SendHead(connection, 206, headers);
          connection.Write(std::string_view(content).substr(
              static_cast<size_t>(first),
              static_cast<size_t>(last - first + 1)));
        });
    if (!server.ok()) {
      return server.status();
    }
    std::string url = absl::StrCat((*server)->BaseUrl(), "/range");
    servers_.push_back(std::move(*server));
    return conformance::ByteStreamFixture{.url = std::move(url),
                                          .bytes = std::move(clip->bytes),
                                          .seekable = true};
  }

  std::optional<DecodedVideoFrame> DriveVsync(VideoSink& sink,
                                              MediaTime time) override {
    auto* const desktop_sink = dynamic_cast<DesktopVideoSink*>(&sink);
    const auto found = presenters_.find(&sink);
    if (desktop_sink == nullptr || found == presenters_.end()) {
      return std::nullopt;
    }
    static_cast<void>(found->second->TakeLastFrame());
    if (!desktop_sink->RunFrame(time).ok()) {
      return std::nullopt;
    }
    return found->second->TakeLastFrame();
  }

  std::optional<MediaTime> DriveVideoOutput(
      Player& player, MediaTime time, conformance::FrameFate fate) override {
    static_cast<void>(player);
    const auto found = presenters_.find(player_sink_);
    if (player_sink_ == nullptr || found == presenters_.end()) {
      return std::nullopt;
    }
    RecordingPresenter& presenter = *found->second;
    static_cast<void>(presenter.TakeLastFrame());
    static_cast<void>(presenter.TakeLastRefused());
    const bool refuse = fate == conformance::FrameFate::kRefuse;
    if (refuse) {
      presenter.RefuseFrames(absl::InternalError("the presenter refuses"));
    }
    static_cast<void>(player_sink_->RunFrame(time));
    presenter.RefuseFrames(absl::OkStatus());
    const std::optional<DecodedVideoFrame> frame =
        refuse ? presenter.TakeLastRefused() : presenter.TakeLastFrame();
    return frame.has_value()
               ? std::optional<MediaTime>(frame->presentation_time)
               : std::nullopt;
  }

  absl::StatusOr<std::string> LoadByteStreamErrorFixture() override {
    conformance::HttpFixture response;
    response.status = 404;
    response.chunks = {"not found"};
    return ServeHttp(response);
  }

 private:
  absl::StatusOr<std::unique_ptr<VideoSink>> CreateRecordingVideoSink(
      OutputMode mode) {
    if (mode != OutputMode::kTexture) {
      return absl::UnimplementedError(
          "the desktop port supports texture video output only");
    }
    auto presenter = std::make_shared<RecordingPresenter>();
    auto sink = std::make_unique<DesktopVideoSink>(presenter);
    presenters_[sink.get()] = std::move(presenter);
    player_sink_ = sink.get();
    return std::unique_ptr<VideoSink>(std::move(sink));
  }

  std::map<const VideoSink*, std::shared_ptr<RecordingPresenter>> presenters_;
  DesktopVideoSink* player_sink_ = nullptr;
  std::vector<std::unique_ptr<HttpTestServer>> servers_;
  std::shared_ptr<std::atomic<int64_t>> now_micros_ =
      std::make_shared<std::atomic<int64_t>>(1'000'000);
  std::unique_ptr<Port> port_;
};

const std::vector<conformance::PortCase>& Cases() {
  static const std::vector<conformance::PortCase> cases = {
      {.name = "desktop",
       .factory =
           [](std::shared_ptr<ControlTaskRunner> control) {
             return std::make_unique<DesktopHarness>(std::move(control));
           },
       .capabilities = {conformance::Capability::kTextureOutput,
                        conformance::Capability::kErrorInjection,
                        conformance::Capability::kAsyncGrants,
                        conformance::Capability::kComponents,
                        conformance::Capability::kVsyncDrive,
                        conformance::Capability::kDecoderVideoFixture,
                        conformance::Capability::kDecoderAudioFixture,
                        conformance::Capability::kHttpFixture,
                        conformance::Capability::kFallbackDemuxer,
                        conformance::Capability::kByteStreamFixture,
                        conformance::Capability::kByteStreamRangeFixture,
                        conformance::Capability::kByteStreamHttpRangeFixture,
                        conformance::Capability::kByteStreamErrorFixture,
                        conformance::Capability::kPresentationFixture,
                        conformance::Capability::kEvidence,
                        conformance::Capability::kVideoOutputDrive},
       .capability_query_budget = absl::Milliseconds(1)}};
  return cases;
}

class StopBarrierRecorder final : public HttpTransportCallbacks {
 public:
  absl::Status OnResponse([[maybe_unused]] HttpResponseHead head) override {
    RecordCallback();
    return absl::OkStatus();
  }

  absl::Status OnChunk(HttpChunk chunk) override {
    std::unique_lock lock(mutex_);
    ++chunks_;
    after_barrier_ += barrier_ ? 1 : 0;
    const auto bytes = chunk.data.span();
    body_.append(bytes.begin(), bytes.end());
    const bool hold = chunks_ == 1;
    if (hold) {
      held_ = true;
    }
    changed_.notify_all();
    if (hold) {
      changed_.wait(lock, [this] { return callback_released_; });
      held_ = false;
      changed_.notify_all();
    }
    return absl::OkStatus();
  }

  absl::Status OnComplete([[maybe_unused]] HttpMetrics metrics) override {
    RecordTerminal(false);
    return absl::OkStatus();
  }

  absl::Status OnError([[maybe_unused]] absl::Status error) override {
    RecordTerminal(true);
    return absl::OkStatus();
  }

  bool WaitForHeldCallback() {
    std::unique_lock lock(mutex_);
    return changed_.wait_for(lock, std::chrono::seconds(30),
                             [this] { return held_ || terminals_ != 0; });
  }

  void ReleaseCallback() {
    {
      const std::scoped_lock lock(mutex_);
      callback_released_ = true;
    }
    changed_.notify_all();
  }

  bool WaitForCallbackExit() {
    std::unique_lock lock(mutex_);
    return changed_.wait_for(lock, std::chrono::seconds(30),
                             [this] { return !held_; });
  }

  bool WaitForTerminal() {
    std::unique_lock lock(mutex_);
    return changed_.wait_for(lock, std::chrono::seconds(30),
                             [this] { return terminals_ != 0; });
  }

  void MarkBarrier() {
    const std::scoped_lock lock(mutex_);
    barrier_ = true;
  }

  void ClearBarrier() {
    const std::scoped_lock lock(mutex_);
    barrier_ = false;
  }

  std::string Body() const {
    const std::scoped_lock lock(mutex_);
    return body_;
  }

  size_t CallbacksAfterBarrier() const {
    const std::scoped_lock lock(mutex_);
    return after_barrier_;
  }

  size_t TerminalCallbacks() const {
    const std::scoped_lock lock(mutex_);
    return terminals_;
  }

  size_t Errors() const {
    const std::scoped_lock lock(mutex_);
    return errors_;
  }

  size_t Chunks() const {
    const std::scoped_lock lock(mutex_);
    return chunks_;
  }

 private:
  void RecordCallback() {
    const std::scoped_lock lock(mutex_);
    after_barrier_ += barrier_ ? 1 : 0;
  }

  void RecordTerminal(bool error) {
    {
      const std::scoped_lock lock(mutex_);
      ++terminals_;
      errors_ += error ? 1 : 0;
      after_barrier_ += barrier_ ? 1 : 0;
    }
    changed_.notify_all();
  }

  mutable std::mutex mutex_;
  std::condition_variable changed_;
  size_t chunks_ = 0;
  size_t terminals_ = 0;
  size_t errors_ = 0;
  size_t after_barrier_ = 0;
  std::string body_;
  bool barrier_ = false;
  bool held_ = false;
  bool callback_released_ = false;
};

class CallbackRelease {
 public:
  explicit CallbackRelease(StopBarrierRecorder& recorder)
      : recorder_(&recorder) {}
  CallbackRelease(const CallbackRelease&) = delete;
  CallbackRelease& operator=(const CallbackRelease&) = delete;
  CallbackRelease(CallbackRelease&&) = delete;
  CallbackRelease& operator=(CallbackRelease&&) = delete;
  ~CallbackRelease() { recorder_->ReleaseCallback(); }

 private:
  StopBarrierRecorder* recorder_;
};

class BodyRelease {
 public:
  explicit BodyRelease(std::condition_variable& changed, bool& released,
                       std::mutex& mutex)
      : changed_(&changed), released_(&released), mutex_(&mutex) {}
  BodyRelease(const BodyRelease&) = delete;
  BodyRelease& operator=(const BodyRelease&) = delete;
  BodyRelease(BodyRelease&&) = delete;
  BodyRelease& operator=(BodyRelease&&) = delete;
  ~BodyRelease() { Release(); }

  void Release() {
    {
      const std::scoped_lock lock(*mutex_);
      *released_ = true;
    }
    changed_->notify_all();
  }

 private:
  std::condition_variable* changed_;
  bool* released_;
  std::mutex* mutex_;
};

absl::Status StopOnControl(HttpTransport& transport, ControlTaskRunner& control,
                           umbra::base::TestTaskEnvironment& environment) {
  absl::Status status;
  absl::Status posted = control.PostTask([&] { status = transport.Stop(); },
                                         absl::ZeroDuration());
  if (!posted.ok()) {
    return posted;
  }
  environment.RunUntilIdle();
  return status;
}

absl::Status StopTransport(HttpTransport& transport, ControlTaskRunner& control,
                           umbra::base::TestTaskEnvironment& environment) {
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(30);
  while (true) {
    absl::Status status = StopOnControl(transport, control, environment);
    if (status.code() != absl::StatusCode::kUnavailable ||
        std::chrono::steady_clock::now() >= deadline) {
      return status;
    }
    std::this_thread::yield();
  }
}

}

LUX_INSTANTIATE_PORT_CONFORMANCE(DesktopConformance, Cases());

TEST(DesktopHttpTransportConformance, StopWaitsForAnInFlightCallback) {
  umbra::base::TestTaskEnvironment environment;
  auto control = std::make_shared<conformance::ControlRunnerAdapter>(
      environment.CreateSequencedTaskRunner(
          umbra::base::TaskPriority::kControl));
  auto harness = std::make_unique<DesktopHarness>(control);

  absl::StatusOr<std::shared_ptr<HttpTransport>> transport;
  ASSERT_TRUE(
      control
          ->PostTask(
              [&] { transport = harness->UnderTest().GetHttpTransport(); },
              absl::ZeroDuration())
          .ok());
  environment.RunUntilIdle();
  ASSERT_TRUE(transport.ok()) << transport.status();
  ASSERT_NE(*transport, nullptr);

  std::mutex gate_mutex;
  std::condition_variable gate_changed;
  bool released = false;
  bool second_written = false;
  const std::string first_chunk(4096, 'a');
  const std::string second_chunk(4096, 'b');
  const std::vector<ServerHeader> head_headers = {
      {.name = "Content-Length", .value = "8192"}};
  auto server = HttpTestServer::Start(
      false, [&](ServerConnection& connection, const ServerRequest&) {
        if (!SendHead(connection, 200, head_headers) ||
            !connection.Write(first_chunk)) {
          return;
        }
        std::unique_lock lock(gate_mutex);
        gate_changed.wait(lock, [&] { return released; });
        lock.unlock();
        const bool written = connection.Write(second_chunk);
        {
          const std::scoped_lock guard(gate_mutex);
          second_written = written;
        }
        gate_changed.notify_all();
      });
  ASSERT_TRUE(server.ok()) << server.status();
  BodyRelease release(gate_changed, released, gate_mutex);

  auto recorder = std::make_shared<StopBarrierRecorder>();
  const CallbackRelease callback_release(*recorder);
  HttpRequest request;
  request.url = absl::StrCat((*server)->BaseUrl(), "/live");
  auto handle = (*transport)->Start(std::move(request), recorder);
  ASSERT_TRUE(handle.ok()) << handle.status();
  ASSERT_TRUE(recorder->WaitForHeldCallback());
  ASSERT_EQ(recorder->Chunks(), 1U);
  EXPECT_EQ(recorder->TerminalCallbacks(), 0U);

  release.Release();
  {
    std::unique_lock lock(gate_mutex);
    ASSERT_TRUE(gate_changed.wait_for(lock, std::chrono::seconds(30),
                                      [&] { return second_written; }));
  }
  const absl::Status in_flight =
      StopOnControl(**transport, *control, environment);
  EXPECT_EQ(in_flight.code(), absl::StatusCode::kUnavailable) << in_flight;
  recorder->ReleaseCallback();
  ASSERT_TRUE(recorder->WaitForCallbackExit());
  const absl::Status stop = StopTransport(**transport, *control, environment);
  ASSERT_TRUE(stop.ok()) << stop;
  recorder->MarkBarrier();
  HttpRequest late_request;
  late_request.url = absl::StrCat((*server)->BaseUrl(), "/late");
  EXPECT_EQ(
      (*transport)->Start(std::move(late_request), recorder).status().code(),
      absl::StatusCode::kFailedPrecondition);
  const auto deadline =
      std::chrono::steady_clock::now() + std::chrono::seconds(30);
  while (recorder.use_count() != 1 &&
         std::chrono::steady_clock::now() < deadline) {
    std::this_thread::yield();
  }
  EXPECT_EQ(recorder.use_count(), 1);
  EXPECT_EQ(recorder->CallbacksAfterBarrier(), 0U);
  EXPECT_EQ(recorder->Chunks(), 1U);
  EXPECT_EQ(recorder->TerminalCallbacks(), 0U);

  const std::weak_ptr<HttpTransport> transport_lifetime = *transport;
  handle->reset();
  transport->reset();
  harness.reset();
  ASSERT_TRUE(transport_lifetime.expired());
  (*server)->Stop();

  EXPECT_EQ(recorder->CallbacksAfterBarrier(), 0U);
  EXPECT_EQ(recorder->TerminalCallbacks(), 0U);
  EXPECT_EQ(recorder.use_count(), 1);
}

TEST(DesktopHttpTransportConformance,
     CancelDuringCallbackSuppressesLaterEvents) {
  umbra::base::TestTaskEnvironment environment;
  auto control = std::make_shared<conformance::ControlRunnerAdapter>(
      environment.CreateSequencedTaskRunner(
          umbra::base::TaskPriority::kControl));
  auto harness = std::make_unique<DesktopHarness>(control);
  absl::StatusOr<std::shared_ptr<HttpTransport>> transport;
  ASSERT_TRUE(
      control
          ->PostTask(
              [&] { transport = harness->UnderTest().GetHttpTransport(); },
              absl::ZeroDuration())
          .ok());
  environment.RunUntilIdle();
  ASSERT_TRUE(transport.ok()) << transport.status();
  ASSERT_NE(*transport, nullptr);

  std::mutex gate_mutex;
  std::condition_variable gate_changed;
  bool released = false;
  bool second_written = false;
  const std::string first_chunk(4096, 'a');
  const std::string second_chunk(4096, 'b');
  const std::vector<ServerHeader> headers = {
      {.name = "Content-Length", .value = "8192"}};
  auto server = HttpTestServer::Start(false, [&](ServerConnection& connection,
                                                 const ServerRequest& request) {
    if (request.target == "/marker") {
      SendResponse(connection, 200, {}, "");
      return;
    }
    if (!SendHead(connection, 200, headers) || !connection.Write(first_chunk)) {
      return;
    }
    std::unique_lock lock(gate_mutex);
    gate_changed.wait(lock, [&] { return released; });
    lock.unlock();
    const bool written = connection.Write(second_chunk);
    {
      const std::scoped_lock guard(gate_mutex);
      second_written = written;
    }
    gate_changed.notify_all();
  });
  ASSERT_TRUE(server.ok()) << server.status();
  BodyRelease body_release(gate_changed, released, gate_mutex);

  auto recorder = std::make_shared<StopBarrierRecorder>();
  const CallbackRelease callback_release(*recorder);
  HttpRequest request;
  request.url = absl::StrCat((*server)->BaseUrl(), "/live");
  auto handle = (*transport)->Start(std::move(request), recorder);
  ASSERT_TRUE(handle.ok()) << handle.status();
  ASSERT_TRUE(recorder->WaitForHeldCallback());
  ASSERT_EQ(recorder->Chunks(), 1U);
  EXPECT_EQ(recorder->TerminalCallbacks(), 0U);

  body_release.Release();
  {
    std::unique_lock lock(gate_mutex);
    ASSERT_TRUE(gate_changed.wait_for(lock, std::chrono::seconds(30),
                                      [&] { return second_written; }));
  }
  (*handle)->Cancel();
  (*handle)->Cancel();
  EXPECT_EQ((*handle)->Pause().code(), absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ((*handle)->Resume().code(), absl::StatusCode::kFailedPrecondition);
  recorder->MarkBarrier();
  recorder->ReleaseCallback();
  ASSERT_TRUE(recorder->WaitForCallbackExit());
  auto marker = std::make_shared<StopBarrierRecorder>();
  const CallbackRelease marker_release(*marker);
  marker->ReleaseCallback();
  HttpRequest marker_request;
  marker_request.url = absl::StrCat((*server)->BaseUrl(), "/marker");
  auto marker_handle = (*transport)->Start(std::move(marker_request), marker);
  ASSERT_TRUE(marker_handle.ok()) << marker_handle.status();
  ASSERT_TRUE(marker->WaitForTerminal());
  EXPECT_EQ(marker->Errors(), 0U);
  ASSERT_TRUE(StopTransport(**transport, *control, environment).ok());
  handle->reset();
  marker_handle->reset();
  transport->reset();
  harness.reset();
  (*server)->Stop();

  EXPECT_EQ(recorder->CallbacksAfterBarrier(), 0U);
  EXPECT_EQ(recorder->Chunks(), 1U);
  EXPECT_EQ(recorder->TerminalCallbacks(), 0U);
  EXPECT_EQ(recorder.use_count(), 1);
}

TEST(DesktopHttpTransportConformance, PauseDuringCallbackPreservesBody) {
  umbra::base::TestTaskEnvironment environment;
  auto control = std::make_shared<conformance::ControlRunnerAdapter>(
      environment.CreateSequencedTaskRunner(
          umbra::base::TaskPriority::kControl));
  auto harness = std::make_unique<DesktopHarness>(control);
  absl::StatusOr<std::shared_ptr<HttpTransport>> transport;
  ASSERT_TRUE(
      control
          ->PostTask(
              [&] { transport = harness->UnderTest().GetHttpTransport(); },
              absl::ZeroDuration())
          .ok());
  environment.RunUntilIdle();
  ASSERT_TRUE(transport.ok()) << transport.status();
  ASSERT_NE(*transport, nullptr);

  std::mutex gate_mutex;
  std::condition_variable gate_changed;
  bool released = false;
  bool second_written = false;
  const std::string first_chunk(1, 'a');
  const std::string second_chunk(4096, 'b');
  const std::vector<ServerHeader> headers = {
      {.name = "Content-Length", .value = "4097"}};
  auto server = HttpTestServer::Start(false, [&](ServerConnection& connection,
                                                 const ServerRequest& request) {
    if (request.target == "/marker") {
      SendResponse(connection, 200, {}, "");
      return;
    }
    if (!SendHead(connection, 200, headers) || !connection.Write(first_chunk)) {
      return;
    }
    std::unique_lock lock(gate_mutex);
    gate_changed.wait(lock, [&] { return released; });
    lock.unlock();
    const bool written = connection.Write(second_chunk);
    {
      const std::scoped_lock guard(gate_mutex);
      second_written = written;
    }
    gate_changed.notify_all();
  });
  ASSERT_TRUE(server.ok()) << server.status();
  BodyRelease body_release(gate_changed, released, gate_mutex);

  auto recorder = std::make_shared<StopBarrierRecorder>();
  const CallbackRelease callback_release(*recorder);
  HttpRequest request;
  request.url = absl::StrCat((*server)->BaseUrl(), "/live");
  auto handle = (*transport)->Start(std::move(request), recorder);
  ASSERT_TRUE(handle.ok()) << handle.status();
  ASSERT_TRUE(recorder->WaitForHeldCallback());
  ASSERT_EQ(recorder->Body(), first_chunk);
  ASSERT_TRUE((*handle)->Pause().ok());
  recorder->MarkBarrier();
  body_release.Release();
  {
    std::unique_lock lock(gate_mutex);
    ASSERT_TRUE(gate_changed.wait_for(lock, std::chrono::seconds(30),
                                      [&] { return second_written; }));
  }
  recorder->ReleaseCallback();
  ASSERT_TRUE(recorder->WaitForCallbackExit());

  auto marker = std::make_shared<StopBarrierRecorder>();
  const CallbackRelease marker_release(*marker);
  marker->ReleaseCallback();
  HttpRequest marker_request;
  marker_request.url = absl::StrCat((*server)->BaseUrl(), "/marker");
  auto marker_handle = (*transport)->Start(std::move(marker_request), marker);
  ASSERT_TRUE(marker_handle.ok()) << marker_handle.status();
  ASSERT_TRUE(marker->WaitForTerminal());
  ASSERT_EQ(marker->Errors(), 0U);
  EXPECT_EQ(recorder->CallbacksAfterBarrier(), 0U);
  EXPECT_EQ(recorder->Body(), first_chunk);
  EXPECT_EQ(recorder->TerminalCallbacks(), 0U);

  recorder->ClearBarrier();
  ASSERT_TRUE((*handle)->Resume().ok());
  ASSERT_TRUE(recorder->WaitForTerminal());
  EXPECT_EQ(recorder->Errors(), 0U);
  EXPECT_EQ(recorder->TerminalCallbacks(), 1U);
  EXPECT_EQ(recorder->CallbacksAfterBarrier(), 0U);
  EXPECT_EQ(recorder->Body(), first_chunk + second_chunk);
  ASSERT_TRUE(StopTransport(**transport, *control, environment).ok());
  handle->reset();
  marker_handle->reset();
  transport->reset();
  harness.reset();
  (*server)->Stop();
}

}
