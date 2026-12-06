#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <ios>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "gtest/gtest.h"
#include "http_test_server.h"
#include "penumbra/desktop/desktop_port.h"
#include "penumbra/desktop/video/presentation_timing.h"
#include "penumbra/interface/http_transport.h"
#include "penumbra/interface/port.h"
#include "penumbra/interface/task_runner.h"
#include "penumbra_conformance/conformance.h"
#include "penumbra_conformance/control_runner_adapter.h"
#include "penumbra_conformance/port_harness.h"
#include "umbra/base/task_runner.h"
#include "umbra/base/test_support/test_task_environment.h"

namespace penumbra::desktop::test {
namespace {

class DesktopHarness final : public conformance::PortHarness {
 public:
  explicit DesktopHarness(std::shared_ptr<ControlTaskRunner> control) {
    auto result = CreatePort({.headless = true,
                              .av_sync_capture = {},
                              .display_rate_match = DisplayRateMatch::kSeamless,
                              .audio_output_device = {},
                              .video_threads = 0,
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
                              .video_sink_factory = {}});
    if (result.ok()) {
      port_ = std::move(*result);
      static_cast<void>(
          SetControlTaskRunnerForTesting(*port_, std::move(control)));
    }
  }

  Port& UnderTest() override { return *port_; }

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

 private:
  std::vector<std::unique_ptr<HttpTestServer>> servers_;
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
                        conformance::Capability::kComponents,
                        conformance::Capability::kHttpFixture,
                        conformance::Capability::kFallbackDemuxer},
       .capability_query_budget = absl::Milliseconds(1)}};
  return cases;
}

class StopBarrierRecorder final : public HttpTransportCallbacks {
 public:
  absl::Status OnResponse([[maybe_unused]] HttpResponseHead head) override {
    RecordCallback();
    return absl::OkStatus();
  }

  absl::Status OnChunk([[maybe_unused]] HttpChunk chunk) override {
    std::unique_lock lock(mutex_);
    ++chunks_;
    after_barrier_ += barrier_ ? 1 : 0;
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
    RecordTerminal();
    return absl::OkStatus();
  }

  absl::Status OnError([[maybe_unused]] absl::Status error) override {
    RecordTerminal();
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

  void MarkBarrier() {
    const std::scoped_lock lock(mutex_);
    barrier_ = true;
  }

  size_t CallbacksAfterBarrier() const {
    const std::scoped_lock lock(mutex_);
    return after_barrier_;
  }

  size_t TerminalCallbacks() const {
    const std::scoped_lock lock(mutex_);
    return terminals_;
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

  void RecordTerminal() {
    {
      const std::scoped_lock lock(mutex_);
      ++terminals_;
      after_barrier_ += barrier_ ? 1 : 0;
    }
    changed_.notify_all();
  }

  mutable std::mutex mutex_;
  std::condition_variable changed_;
  size_t chunks_ = 0;
  size_t terminals_ = 0;
  size_t after_barrier_ = 0;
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
  const std::string first_chunk(4096, 'a');
  const std::string second_chunk(4096, 'b');
  auto server = HttpTestServer::Start(
      false, [&](ServerConnection& connection, const ServerRequest&) {
        if (!SendHead(connection, 200,
                      {{.name = "Content-Length", .value = "8192"}}) ||
            !connection.Write(first_chunk)) {
          return;
        }
        std::unique_lock lock(gate_mutex);
        gate_changed.wait(lock, [&] { return released; });
        lock.unlock();
        connection.Write(second_chunk);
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
  release.Release();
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

}
