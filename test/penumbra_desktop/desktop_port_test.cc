#include "penumbra/desktop/desktop_port.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <future>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

#ifdef __APPLE__
#include <CoreMedia/CMFormatDescription.h>
#include <VideoToolbox/VTDecompressionSession.h>
#endif

#include "absl/status/status.h"
#include "absl/time/time.h"
#include "gtest/gtest.h"
#include "http_test_server.h"
#include "penumbra/desktop/av_sync_capture.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/decoder_types.h"
#include "penumbra/interface/default_port.h"
#include "penumbra/interface/interface.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/interface/stream_provider.h"
#include "penumbra/interface/task_runner.h"
#include "penumbra/reference_player/audio_converter_provider.h"

namespace penumbra::desktop {
namespace {

DesktopPortOptions HeadlessOptions() {
  DesktopPortOptions options;
  options.headless = true;
  return options;
}

class TestPlayerCallbacks final : public PlayerCallbacks {
 public:
  absl::Status OnEvent(PlayerEvent event) override {
    static_cast<void>(event);
    return absl::OkStatus();
  }
};

class TestByteStreamCallbacks final : public ByteStreamCallbacks {
 public:
  explicit TestByteStreamCallbacks(absl::Status error_result)
      : error_result_(std::move(error_result)) {}

  absl::Status OnOpen([[maybe_unused]] ByteStreamInfo info) override {
    const std::scoped_lock lock(mutex_);
    ++opens_;
    return absl::OkStatus();
  }
  absl::Status OnData([[maybe_unused]] ByteStreamChunk chunk) override {
    const std::scoped_lock lock(mutex_);
    ++chunks_;
    return absl::OkStatus();
  }
  absl::Status OnEnd() override {
    const std::scoped_lock lock(mutex_);
    ++ends_;
    condition_.notify_all();
    return absl::OkStatus();
  }
  absl::Status OnError(absl::Status error) override {
    const std::scoped_lock lock(mutex_);
    errors_.push_back(std::move(error));
    condition_.notify_all();
    return error_result_;
  }

  bool WaitForError() {
    std::unique_lock lock(mutex_);
    return condition_.wait_for(lock, std::chrono::seconds(3),
                               [this] { return !errors_.empty(); });
  }

  bool WaitForEnd() {
    std::unique_lock lock(mutex_);
    return condition_.wait_for(lock, std::chrono::seconds(3),
                               [this] { return ends_ != 0; });
  }

  void ExpectOnlyError(absl::StatusCode code) {
    const std::scoped_lock lock(mutex_);
    EXPECT_EQ(opens_, 0);
    EXPECT_EQ(chunks_, 0);
    EXPECT_EQ(ends_, 0);
    ASSERT_EQ(errors_.size(), 1U);
    EXPECT_EQ(errors_[0].code(), code);
  }

  void ExpectSuccess() {
    const std::scoped_lock lock(mutex_);
    EXPECT_EQ(opens_, 1);
    EXPECT_GT(chunks_, 0);
    EXPECT_EQ(ends_, 1);
    EXPECT_TRUE(errors_.empty());
  }

 private:
  std::mutex mutex_;
  std::condition_variable condition_;
  int opens_ = 0;
  int chunks_ = 0;
  int ends_ = 0;
  std::vector<absl::Status> errors_;
  absl::Status error_result_;
};

struct ByteStreamRecord {
  std::optional<ByteStreamInfo> info;
  std::vector<uint8_t> bytes;
  std::optional<absl::Status> error;
  bool ended = false;
};

class RecordingByteStreamCallbacks final : public ByteStreamCallbacks {
 public:
  absl::Status OnOpen(ByteStreamInfo info) override {
    const std::scoped_lock lock(mutex_);
    record_.info = std::move(info);
    condition_.notify_all();
    return absl::OkStatus();
  }

  absl::Status OnData(ByteStreamChunk chunk) override {
    const std::scoped_lock lock(mutex_);
    const auto bytes = chunk.data.span();
    record_.bytes.insert(record_.bytes.end(), bytes.begin(), bytes.end());
    condition_.notify_all();
    return absl::OkStatus();
  }

  absl::Status OnEnd() override {
    const std::scoped_lock lock(mutex_);
    record_.ended = true;
    condition_.notify_all();
    return absl::OkStatus();
  }

  absl::Status OnError(absl::Status error) override {
    const std::scoped_lock lock(mutex_);
    record_.error = std::move(error);
    condition_.notify_all();
    return absl::OkStatus();
  }

  bool WaitForTerminal() {
    std::unique_lock lock(mutex_);
    return condition_.wait_for(lock, std::chrono::seconds(3), [this] {
      return record_.ended || record_.error.has_value();
    });
  }

  ByteStreamRecord Snapshot() const {
    const std::scoped_lock lock(mutex_);
    return record_;
  }

 private:
  mutable std::mutex mutex_;
  std::condition_variable condition_;
  ByteStreamRecord record_;
};

TEST(DesktopPortTest, HttpErrorStopsBodyWhileStreamIsRetained) {
  for (const auto& [status, code, callback_failure] :
       std::vector<std::tuple<int, absl::StatusCode, bool>>{
           {404, absl::StatusCode::kNotFound, false},
           {410, absl::StatusCode::kNotFound, false},
           {503, absl::StatusCode::kUnavailable, false},
           {503, absl::StatusCode::kUnavailable, true}}) {
    SCOPED_TRACE(status);
    SCOPED_TRACE(callback_failure);
    std::atomic<bool> stop = false;
    std::mutex mutex;
    std::condition_variable condition;
    bool disconnected = false;
    auto server = test::HttpTestServer::Start(
        false,
        [&](test::ServerConnection& connection, const test::ServerRequest&) {
          if (!test::SendHead(connection, status, {})) {
            return;
          }
          while (!stop.load()) {
            if (!connection.Write("error body")) {
              const std::scoped_lock lock(mutex);
              disconnected = true;
              condition.notify_all();
              return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
          }
        });
    ASSERT_TRUE(server.ok()) << server.status();
    auto port = CreatePort(HeadlessOptions());
    ASSERT_TRUE(port.ok()) << port.status();
    auto callbacks = std::make_shared<TestByteStreamCallbacks>(
        callback_failure ? absl::InternalError("callback failed")
                         : absl::OkStatus());
    ByteStreamRequest request;
    request.url = (*server)->BaseUrl() + "/error";
    auto stream =
        (*port)->ByteStreamProviders()[1]->Open(std::move(request), callbacks);
    ASSERT_TRUE(stream.ok()) << stream.status();
    EXPECT_TRUE(callbacks->WaitForError());
    {
      std::unique_lock lock(mutex);
      EXPECT_TRUE(condition.wait_for(lock, std::chrono::seconds(3),
                                     [&] { return disconnected; }));
    }
    stop = true;
    (*server)->Stop();
    callbacks->ExpectOnlyError(code);
  }
}

TEST(DesktopPortTest, HttpByteStreamDeliversSuccessAndEmptyError) {
  for (const int status : {200, 404}) {
    SCOPED_TRACE(status);
    auto server = test::HttpTestServer::Start(
        false, [status](test::ServerConnection& connection,
                        const test::ServerRequest&) {
          test::SendResponse(connection, status, {},
                             status == 200 ? "body" : "");
        });
    ASSERT_TRUE(server.ok()) << server.status();
    auto port = CreatePort(HeadlessOptions());
    ASSERT_TRUE(port.ok()) << port.status();
    auto callbacks =
        std::make_shared<TestByteStreamCallbacks>(absl::OkStatus());
    ByteStreamRequest request;
    request.url = (*server)->BaseUrl() + "/test";
    auto stream =
        (*port)->ByteStreamProviders()[1]->Open(std::move(request), callbacks);
    ASSERT_TRUE(stream.ok()) << stream.status();
    if (status == 200) {
      ASSERT_TRUE(callbacks->WaitForEnd());
      callbacks->ExpectSuccess();
    } else {
      ASSERT_TRUE(callbacks->WaitForError());
      (*server)->Stop();
      callbacks->ExpectOnlyError(absl::StatusCode::kNotFound);
    }
  }
}

TEST(DesktopPortTest, RejectsMalformedAndMismatchedPartialContentRanges) {
  struct InvalidPartialRange {
    std::string content_range;
    uint64_t offset;
    std::optional<uint64_t> length;
    std::string body;
  };
  for (const auto& test_case : std::vector<InvalidPartialRange>{
           {"not-a-range/4", 2, 2, "xy"},
           {"bytes 1-2/4", 2, 2, "xy"},
           {"bytes 2-4/4", 2, 2, "xy"},
           {"bytes +2-3/4", 2, 2, "xy"},
           {"bytes 0-18446744073709551615/*", 0,
            std::numeric_limits<uint64_t>::max(), "xy"},
           {"bytes 2-2/10", 2, 3, "x"},
           {"bytes 2-2/10", 2, std::nullopt, "x"}}) {
    SCOPED_TRACE(test_case.content_range);
    auto server = test::HttpTestServer::Start(
        false, [&test_case](test::ServerConnection& connection,
                            const test::ServerRequest&) {
          test::SendResponse(
              connection, 206,
              {{.name = "Content-Range", .value = test_case.content_range}},
              test_case.body);
        });
    ASSERT_TRUE(server.ok()) << server.status();
    auto port = CreatePort(HeadlessOptions());
    ASSERT_TRUE(port.ok()) << port.status();
    auto callbacks = std::make_shared<RecordingByteStreamCallbacks>();
    ByteStreamRequest request;
    request.url = (*server)->BaseUrl() + "/invalid-range";
    request.offset = test_case.offset;
    request.length = test_case.length;
    auto stream =
        (*port)->ByteStreamProviders()[1]->Open(std::move(request), callbacks);
    ASSERT_TRUE(stream.ok()) << stream.status();
    ASSERT_TRUE(callbacks->WaitForTerminal());
    const ByteStreamRecord record = callbacks->Snapshot();
    EXPECT_FALSE(record.info.has_value());
    EXPECT_TRUE(record.bytes.empty());
    ASSERT_TRUE(record.error.has_value());
    EXPECT_EQ(record.error->code(), absl::StatusCode::kDataLoss);
    EXPECT_FALSE(record.ended);
  }
}

TEST(DesktopPortTest, RejectsPartialContentWithoutRequestingARange) {
  auto server = test::HttpTestServer::Start(
      false,
      [](test::ServerConnection& connection, const test::ServerRequest&) {
        test::SendResponse(connection, 206,
                           {{.name = "Content-Range", .value = "bytes 0-2/10"}},
                           "abc");
      });
  ASSERT_TRUE(server.ok()) << server.status();
  auto port = CreatePort(HeadlessOptions());
  ASSERT_TRUE(port.ok()) << port.status();
  auto callbacks = std::make_shared<RecordingByteStreamCallbacks>();
  ByteStreamRequest request;
  request.url = (*server)->BaseUrl() + "/unsolicited-range";
  auto stream =
      (*port)->ByteStreamProviders()[1]->Open(std::move(request), callbacks);
  ASSERT_TRUE(stream.ok()) << stream.status();
  ASSERT_TRUE(callbacks->WaitForTerminal());
  const ByteStreamRecord record = callbacks->Snapshot();
  EXPECT_FALSE(record.info.has_value());
  EXPECT_TRUE(record.bytes.empty());
  ASSERT_TRUE(record.error.has_value());
  EXPECT_EQ(record.error->code(), absl::StatusCode::kDataLoss);
  EXPECT_FALSE(record.ended);
}

TEST(DesktopPortTest, RejectsMalformedAndInconsistentUnsatisfiedRanges) {
  for (const auto& [offset, content_range] :
       std::vector<std::pair<uint64_t, std::string>>{{1, "bytes */4"},
                                                     {5, "bytes */*"},
                                                     {5, "bytes */bad"},
                                                     {5, "bytes 0-1/4"}}) {
    SCOPED_TRACE(offset);
    SCOPED_TRACE(content_range);
    auto server = test::HttpTestServer::Start(
        false, [&content_range](test::ServerConnection& connection,
                                const test::ServerRequest&) {
          test::SendResponse(
              connection, 416,
              {{.name = "Content-Range", .value = content_range}}, "");
        });
    ASSERT_TRUE(server.ok()) << server.status();
    auto port = CreatePort(HeadlessOptions());
    ASSERT_TRUE(port.ok()) << port.status();
    auto callbacks = std::make_shared<RecordingByteStreamCallbacks>();
    ByteStreamRequest request;
    request.url = (*server)->BaseUrl() + "/invalid-range";
    request.offset = offset;
    request.length = 1;
    auto stream =
        (*port)->ByteStreamProviders()[1]->Open(std::move(request), callbacks);
    ASSERT_TRUE(stream.ok()) << stream.status();
    ASSERT_TRUE(callbacks->WaitForTerminal());
    const ByteStreamRecord record = callbacks->Snapshot();
    EXPECT_FALSE(record.info.has_value());
    EXPECT_TRUE(record.bytes.empty());
    ASSERT_TRUE(record.error.has_value());
    EXPECT_EQ(record.error->code(), absl::StatusCode::kDataLoss);
    EXPECT_FALSE(record.ended);
  }
}

TEST(DesktopPortTest, AcceptsPartialContentWithUnknownTotalSize) {
  auto server = test::HttpTestServer::Start(
      false,
      [](test::ServerConnection& connection, const test::ServerRequest&) {
        test::SendResponse(connection, 206,
                           {{.name = "Content-Range", .value = "bytes 1-3/*"}},
                           "abc");
      });
  ASSERT_TRUE(server.ok()) << server.status();
  auto port = CreatePort(HeadlessOptions());
  ASSERT_TRUE(port.ok()) << port.status();
  auto callbacks = std::make_shared<RecordingByteStreamCallbacks>();
  ByteStreamRequest request;
  request.url = (*server)->BaseUrl() + "/unknown-total";
  request.offset = 1;
  request.length = 3;
  auto stream =
      (*port)->ByteStreamProviders()[1]->Open(std::move(request), callbacks);
  ASSERT_TRUE(stream.ok()) << stream.status();
  ASSERT_TRUE(callbacks->WaitForTerminal());
  const ByteStreamRecord record = callbacks->Snapshot();
  ASSERT_TRUE(record.info.has_value());
  EXPECT_TRUE(record.info->seekable);
  EXPECT_FALSE(record.info->size.has_value());
  EXPECT_EQ(record.bytes, (std::vector<uint8_t>{'a', 'b', 'c'}));
  EXPECT_TRUE(record.ended);
  EXPECT_FALSE(record.error.has_value());
}

TEST(DesktopPortTest, ByteStreamRequestsIdentityEncoding) {
  auto server = test::HttpTestServer::Start(
      false,
      [](test::ServerConnection& connection, const test::ServerRequest&) {
        test::SendResponse(connection, 200, {}, "0123456789");
      });
  ASSERT_TRUE(server.ok()) << server.status();
  auto port = CreatePort(HeadlessOptions());
  ASSERT_TRUE(port.ok()) << port.status();
  for (const uint64_t offset : {0, 2}) {
    auto callbacks = std::make_shared<RecordingByteStreamCallbacks>();
    ByteStreamRequest request;
    request.url = (*server)->BaseUrl() + "/encoding";
    request.offset = offset;
    auto stream =
        (*port)->ByteStreamProviders()[1]->Open(std::move(request), callbacks);
    ASSERT_TRUE(stream.ok()) << stream.status();
    ASSERT_TRUE(callbacks->WaitForTerminal());
    EXPECT_TRUE(callbacks->Snapshot().ended);
  }
  const auto requests = (*server)->Requests();
  ASSERT_EQ(requests.size(), 2U);
  for (const auto& request : requests) {
    const auto encoding = request.headers.find("accept-encoding");
    ASSERT_NE(encoding, request.headers.end());
    EXPECT_EQ(encoding->second, "identity");
  }
}

TEST(DesktopPortTest, RejectsEncodedByteStreamResponses) {
  for (const int status : {200, 206}) {
    SCOPED_TRACE(status);
    auto server = test::HttpTestServer::Start(
        false, [status](test::ServerConnection& connection,
                        const test::ServerRequest&) {
          test::SendResponse(
              connection, status,
              {{.name = "Content-Encoding", .value = "gzip"},
               {.name = "Content-Range", .value = "bytes 1-3/4"}},
              "abc");
        });
    ASSERT_TRUE(server.ok()) << server.status();
    auto port = CreatePort(HeadlessOptions());
    ASSERT_TRUE(port.ok()) << port.status();
    auto callbacks = std::make_shared<RecordingByteStreamCallbacks>();
    ByteStreamRequest request;
    request.url = (*server)->BaseUrl() + "/encoded";
    request.offset = 1;
    request.length = 3;
    auto stream =
        (*port)->ByteStreamProviders()[1]->Open(std::move(request), callbacks);
    ASSERT_TRUE(stream.ok()) << stream.status();
    ASSERT_TRUE(callbacks->WaitForTerminal());
    const ByteStreamRecord record = callbacks->Snapshot();
    EXPECT_FALSE(record.info.has_value());
    EXPECT_TRUE(record.bytes.empty());
    ASSERT_TRUE(record.error.has_value());
    EXPECT_EQ(record.error->code(), absl::StatusCode::kDataLoss);
    EXPECT_FALSE(record.ended);
  }
}

TEST(DesktopPortTest, IgnoredRangeResponsesAreSlicedAndCapped) {
  auto server = test::HttpTestServer::Start(
      false,
      [](test::ServerConnection& connection, const test::ServerRequest&) {
        test::SendResponse(
            connection, 200,
            {{.name = "Content-Type", .value = "application/octet-stream"}},
            "0123456789");
      });
  ASSERT_TRUE(server.ok()) << server.status();
  auto port = CreatePort(HeadlessOptions());
  ASSERT_TRUE(port.ok()) << port.status();

  for (const auto& [length, expected] :
       std::vector<std::pair<uint64_t, std::vector<uint8_t>>>{
           {3, {'2', '3', '4'}}, {0, {}}}) {
    SCOPED_TRACE(length);
    auto callbacks = std::make_shared<RecordingByteStreamCallbacks>();
    ByteStreamRequest request;
    request.url = (*server)->BaseUrl() + "/ignored-range";
    request.offset = 2;
    request.length = length;
    auto stream =
        (*port)->ByteStreamProviders()[1]->Open(std::move(request), callbacks);
    ASSERT_TRUE(stream.ok()) << stream.status();
    ASSERT_TRUE(callbacks->WaitForTerminal());
    const ByteStreamRecord record = callbacks->Snapshot();
    ASSERT_TRUE(record.info.has_value());
    EXPECT_EQ(record.info->size, 10U);
    EXPECT_EQ(record.bytes, expected);
    EXPECT_TRUE(record.ended);
    EXPECT_FALSE(record.error.has_value());
  }
}

TEST(DesktopPortTest, StopsIgnoredRangeResponsesAfterRequestedBytesArrive) {
  auto port = CreatePort(HeadlessOptions());
  ASSERT_TRUE(port.ok()) << port.status();
  for (const uint64_t length : {3, 0}) {
    SCOPED_TRACE(length);
    std::mutex mutex;
    std::condition_variable condition;
    bool release = false;
    auto server = test::HttpTestServer::Start(
        false,
        [&](test::ServerConnection& connection, const test::ServerRequest&) {
          if (!test::SendHead(
                  connection, 200,
                  {{.name = "Content-Length", .value = "1000000000"}})) {
            return;
          }
          connection.Write("0123456789");
          std::unique_lock lock(mutex);
          condition.wait(lock, [&] { return release; });
        });
    ASSERT_TRUE(server.ok()) << server.status();
    auto callbacks = std::make_shared<RecordingByteStreamCallbacks>();
    ByteStreamRequest request;
    request.url = (*server)->BaseUrl() + "/long-response";
    request.offset = 2;
    request.length = length;
    auto stream =
        (*port)->ByteStreamProviders()[1]->Open(std::move(request), callbacks);
    ASSERT_TRUE(stream.ok()) << stream.status();
    const bool ended = callbacks->WaitForTerminal();
    {
      const std::scoped_lock lock(mutex);
      release = true;
    }
    condition.notify_all();
    (*server)->Stop();
    ASSERT_TRUE(ended);
    const ByteStreamRecord record = callbacks->Snapshot();
    ASSERT_TRUE(record.info.has_value());
    EXPECT_EQ(record.info->size, 1000000000U);
    const std::vector<uint8_t> expected =
        length == 0 ? std::vector<uint8_t>{}
                    : std::vector<uint8_t>{'2', '3', '4'};
    EXPECT_EQ(record.bytes, expected);
    EXPECT_TRUE(record.ended);
    EXPECT_FALSE(record.error.has_value());
  }
}

TEST(DesktopPortTest, OverflowingRangeEndIsSentAsOpenEndedRange) {
  auto server = test::HttpTestServer::Start(
      false,
      [](test::ServerConnection& connection, const test::ServerRequest&) {
        test::SendResponse(connection, 416,
                           {{.name = "Content-Range", .value = "bytes */10"}},
                           "");
      });
  ASSERT_TRUE(server.ok()) << server.status();
  auto port = CreatePort(HeadlessOptions());
  ASSERT_TRUE(port.ok()) << port.status();
  auto callbacks = std::make_shared<RecordingByteStreamCallbacks>();
  ByteStreamRequest request;
  request.url = (*server)->BaseUrl() + "/overflowing-range";
  request.offset = std::numeric_limits<uint64_t>::max();
  request.length = 2;
  auto stream =
      (*port)->ByteStreamProviders()[1]->Open(std::move(request), callbacks);
  ASSERT_TRUE(stream.ok()) << stream.status();
  ASSERT_TRUE(callbacks->WaitForTerminal());
  const ByteStreamRecord record = callbacks->Snapshot();
  ASSERT_TRUE(record.info.has_value());
  EXPECT_EQ(record.info->size, 10U);
  EXPECT_TRUE(record.bytes.empty());
  EXPECT_TRUE(record.ended);
  EXPECT_FALSE(record.error.has_value());
  const auto requests = (*server)->Requests();
  ASSERT_EQ(requests.size(), 1U);
  EXPECT_EQ(requests.front().headers.at("range"),
            "bytes=18446744073709551615-");
}

bool HardwareH264Available() {
#ifdef __APPLE__
  return VTIsHardwareDecodeSupported(kCMVideoCodecType_H264) != 0;
#else
  return false;
#endif
}

bool HardwareHevcAvailable() {
#ifdef __APPLE__
  return VTIsHardwareDecodeSupported(kCMVideoCodecType_HEVC) != 0;
#else
  return false;
#endif
}

struct DecodeObservation {
  absl::Status created;
  std::vector<std::string> video_candidates;
  std::vector<std::string> audio_candidates;
  DecodingCapability h264;
  DecodingCapability vp9;
  DecodingCapability aac;
  std::optional<DesktopDecodeStatistics> statistics;
};

StreamInfo CapabilityStream(CodecId codec, const char* codec_string) {
  StreamInfo stream;
  stream.codec = codec;
  stream.codec_string = codec_string;
  if (codec == CodecId::kAac) {
    AudioInfo audio;
    audio.sample_rate = 48000;
    audio.channel_count = 2;
    stream.format = audio;
    return stream;
  }
  VideoInfo video;
  video.coded_width = 640;
  video.coded_height = 360;
  video.display_width = 640;
  video.display_height = 360;
  stream.format = video;
  return stream;
}

std::vector<std::string> CandidateNames(const Port& port, StreamType type) {
  std::vector<std::string> names;
  const auto candidates = port.GetDecoderCandidates(type);
  EXPECT_TRUE(candidates.ok());
  if (candidates.ok()) {
    for (const DecoderCandidate& candidate : *candidates) {
      names.push_back(candidate.name);
    }
  }
  return names;
}

DecodingCapability Query(const Port& port, CodecId codec,
                         const char* codec_string) {
  CapabilityRequest request;
  request.stream = CapabilityStream(codec, codec_string);
  const auto capability = port.QueryDecoding(request);
  EXPECT_TRUE(capability.ok());
  return capability.ok() ? *capability : DecodingCapability{};
}

DecodeObservation ObserveVideoPlayer(DesktopPortOptions options,
                                     DecoderSettings incoming) {
  DecodeObservation observation;
  auto port = CreatePort(std::move(options));
  if (!port.ok()) {
    observation.created = port.status();
    return observation;
  }
  auto runner = (*port)->CreateTaskRunner(TaskPriority::kControl,
                                          BlockingPolicy::kNonBlocking);
  if (!runner.ok()) {
    observation.created = runner.status();
    return observation;
  }
  StreamConfig stream;
  stream.info.track_id = 1;
  stream.info.codec = CodecId::kH264;
  stream.info.codec_string = "avc1.64001e";
  stream.info.time_base = Rational::Of(1, 90000);
  VideoInfo video;
  video.coded_width = 640;
  video.coded_height = 368;
  video.display_width = 640;
  video.display_height = 368;
  stream.info.format = video;
  PlayerConfig config;
  config.streams = {stream};
  config.decoder = std::move(incoming);

  std::promise<void> done;
  auto future = done.get_future();
  const auto posted = (*runner)->PostTask(
      [&port, &observation, config = std::move(config),
       done = std::move(done)]() mutable {
        auto player = (*port)->CreatePlayer(
            std::move(config), std::make_shared<TestPlayerCallbacks>());
        observation.created = player.status();
        observation.video_candidates =
            CandidateNames(**port, StreamType::kVideo);
        observation.audio_candidates =
            CandidateNames(**port, StreamType::kAudio);
        observation.h264 = Query(**port, CodecId::kH264, "avc1.64001e");
        observation.vp9 = Query(**port, CodecId::kVp9, "vp09.00.30.08");
        observation.aac = Query(**port, CodecId::kAac, "mp4a.40.2");
        observation.statistics = GetDesktopDecodeStatistics(**port);
        if (player.ok()) {
          static_cast<void>((*player)->Stop());
          player->reset();
        }
        done.set_value();
      },
      absl::ZeroDuration());
  if (!posted.ok()) {
    observation.created = posted;
    return observation;
  }
  future.get();
  return observation;
}

bool IsHardwareName(const std::string& name) {
  return name.starts_with("videotoolbox.");
}

absl::Status CreateVideoPlayer(DesktopPortOptions options,
                               DecoderSettings incoming) {
  auto port = CreatePort(std::move(options));
  if (!port.ok()) {
    return port.status();
  }
  auto runner = (*port)->CreateTaskRunner(TaskPriority::kControl,
                                          BlockingPolicy::kNonBlocking);
  if (!runner.ok()) {
    return runner.status();
  }
  StreamConfig stream;
  stream.info.track_id = 1;
  stream.info.codec = CodecId::kH264;
  stream.info.codec_string = "avc1.64001e";
  stream.info.time_base = Rational::Of(1, 90000);
  VideoInfo video;
  video.coded_width = 16;
  video.coded_height = 16;
  video.display_width = 16;
  video.display_height = 16;
  stream.info.format = video;
  PlayerConfig config;
  config.streams = {stream};
  config.decoder = std::move(incoming);

  std::promise<absl::Status> result;
  auto future = result.get_future();
  auto posted = (*runner)->PostTask(
      [&port, config = std::move(config),
       result = std::move(result)]() mutable {
        auto player = (*port)->CreatePlayer(
            std::move(config), std::make_shared<TestPlayerCallbacks>());
        if (!player.ok()) {
          result.set_value(player.status());
          return;
        }
        auto status = (*player)->Stop();
        player->reset();
        result.set_value(std::move(status));
      },
      absl::ZeroDuration());
  if (!posted.ok()) {
    return posted;
  }
  return future.get();
}

TEST(DesktopPortTest, CreatesHeadlessPortWithCurrentContractVersion) {
  auto port = CreatePort(HeadlessOptions());
  ASSERT_TRUE(port.ok()) << port.status();
  auto limits = (*port)->GetLimits();
  ASSERT_TRUE(limits.ok()) << limits.status();
  EXPECT_EQ(limits->api_version, kApiVersion);
  EXPECT_EQ(limits->max_players, 1U);
}

TEST(DesktopPortTest, CapturePresentationClockUsesPlaybackRate) {
  const auto elapsed = std::chrono::seconds(4);
  EXPECT_EQ(AvSyncCapture(0.5).PlaybackMediaTime(elapsed),
            MediaTime::FromSeconds(2));
  EXPECT_EQ(AvSyncCapture(2.0).PlaybackMediaTime(elapsed),
            MediaTime::FromSeconds(8));
}

TEST(DesktopPortTest, CaptureClockStartsWhenTheFirstAudioWindowIsRead) {
  const std::vector<float> window(960, 0.25F);
  AvSyncCapture capture(2.0);
  EXPECT_EQ(capture.AudioStartMediaTime(500.0), std::nullopt);
  capture.RecordAudio(0, window, 2, 120.0);
  capture.RecordAudio(480, window, 2, 130.0);
  EXPECT_EQ(capture.AudioStartMediaTime(120.0), MediaTime::Zero());
  EXPECT_EQ(capture.AudioStartMediaTime(100.0), MediaTime::Zero());
  EXPECT_EQ(capture.AudioStartMediaTime(170.0),
            MediaTime::FromMilliseconds(100));
}

TEST(DesktopPortTest, CapturePresenterTimingSummarisesIterationsAndCosts) {
  AvSyncCapture capture;
  EXPECT_EQ(capture.PresenterTiming().iterations, 0U);
  for (int index = 1; index <= 100; ++index) {
    capture.RecordPresenterIteration(static_cast<double>(index));
  }
  capture.RecordPresenterIteration(-3.0);
  capture.RecordPresenterCost(4.0);
  capture.RecordPresenterCost(30.0);
  const AvSyncPresenterTiming timing = capture.PresenterTiming();
  EXPECT_EQ(timing.iterations, 101U);
  EXPECT_EQ(timing.presented, 2U);
  EXPECT_DOUBLE_EQ(timing.oversleep_p95_ms, 95.0);
  EXPECT_DOUBLE_EQ(timing.oversleep_max_ms, 100.0);
  EXPECT_DOUBLE_EQ(timing.present_cost_p95_ms, 30.0);
  EXPECT_DOUBLE_EQ(timing.present_cost_max_ms, 30.0);
}

TEST(DesktopPortTest, PausingTheAudioRateKeepsTheStretchRateForNewConverters) {
  auto port = CreatePort(HeadlessOptions());
  ASSERT_TRUE(port.ok()) << port.status();
  auto* const provider =
      dynamic_cast<ReferenceAudioConverterProvider*>(port->get());
  ASSERT_NE(provider, nullptr);
  ASSERT_TRUE(provider->ConfigureAudioRateRange(0.25, 4.0).ok());
  ASSERT_TRUE(provider->SetAudioRate(0.5).ok());
  ASSERT_TRUE(provider->SetAudioRate(0.0).ok());

  constexpr int32_t kFrames = 4800;
  const std::vector<float> samples(static_cast<size_t>(kFrames) * 2U, 0.25F);
  DecodedAudioBuffer buffer;
  buffer.presentation_time = MediaTime::Zero();
  buffer.frame_count = kFrames;
  buffer.sample_rate = 48000;
  buffer.channel_count = 2;
  buffer.format = SampleFormat::kF32;
  buffer.planes[0] = reinterpret_cast<const uint8_t*>(samples.data());
  StreamConfig stream;
  stream.info.track_id = 1;
  stream.info.codec = CodecId::kAac;
  stream.info.format = AudioInfo{.sample_rate = 48000,
                                 .channel_count = 2,
                                 .channel_mask = 0,
                                 .sample_format = SampleFormat::kF32};

  auto converted = provider->ConvertAudioBlock(stream, buffer);
  ASSERT_TRUE(converted.ok()) << converted.status();
  auto drained = provider->DrainAudio(stream, AudioDrainMode::kEndOfStream);
  ASSERT_TRUE(drained.ok()) << drained.status();
  const size_t frames =
      (converted->samples.size() + drained->samples.size()) / 2U;
  EXPECT_NEAR(static_cast<double>(frames), kFrames * 2.0, 2.0);
}

absl::Status CreateAndReleasePlayer(Port& port, ControlTaskRunner& runner) {
  StreamConfig stream;
  stream.info.track_id = 2;
  stream.info.codec = CodecId::kH264;
  stream.info.codec_string = "avc1.64001e";
  stream.info.time_base = Rational::Of(1, 90000);
  VideoInfo video;
  video.coded_width = 16;
  video.coded_height = 16;
  video.display_width = 16;
  video.display_height = 16;
  stream.info.format = video;
  PlayerConfig config;
  config.streams = {stream};
  std::promise<absl::Status> result;
  auto future = result.get_future();
  absl::Status posted = runner.PostTask(
      [&port, config = std::move(config),
       result = std::move(result)]() mutable {
        auto player = port.CreatePlayer(
            std::move(config), std::make_shared<TestPlayerCallbacks>());
        if (!player.ok()) {
          result.set_value(player.status());
          return;
        }
        auto status = (*player)->Stop();
        player->reset();
        result.set_value(std::move(status));
      },
      absl::ZeroDuration());
  if (!posted.ok()) {
    return posted;
  }
  return future.get();
}

TEST(DesktopPortTest, ANewPlayerDoesNotInheritAudioStateOfThePreviousOne) {
  auto port = CreatePort(HeadlessOptions());
  ASSERT_TRUE(port.ok()) << port.status();
  auto runner = (*port)->CreateTaskRunner(TaskPriority::kControl,
                                          BlockingPolicy::kNonBlocking);
  ASSERT_TRUE(runner.ok()) << runner.status();
  auto* const provider =
      dynamic_cast<ReferenceAudioConverterProvider*>(port->get());
  ASSERT_NE(provider, nullptr);

  constexpr int32_t kFrames = 4800;
  const std::vector<float> samples(static_cast<size_t>(kFrames) * 2U, 0.25F);
  DecodedAudioBuffer buffer;
  buffer.frame_count = kFrames;
  buffer.sample_rate = 48000;
  buffer.channel_count = 2;
  buffer.format = SampleFormat::kF32;
  buffer.planes[0] = reinterpret_cast<const uint8_t*>(samples.data());
  StreamConfig stream;
  stream.info.track_id = 1;
  stream.info.codec = CodecId::kAac;
  stream.info.format = AudioInfo{.sample_rate = 48000,
                                 .channel_count = 2,
                                 .channel_mask = 0,
                                 .sample_format = SampleFormat::kF32};

  ASSERT_TRUE(CreateAndReleasePlayer(**port, **runner).ok());
  ASSERT_TRUE(provider->SetAudioRate(0.5).ok());
  buffer.presentation_time = MediaTime::Zero();
  auto first = provider->ConvertAudioBlock(stream, buffer);
  ASSERT_TRUE(first.ok()) << first.status();
  ASSERT_GT(first->samples.size(), 0U);

  ASSERT_TRUE(CreateAndReleasePlayer(**port, **runner).ok());
  ASSERT_TRUE(provider->SetAudioRate(0.5).ok());
  buffer.presentation_time = MediaTime::FromSeconds(30);
  auto second = provider->ConvertAudioBlock(stream, buffer);
  ASSERT_TRUE(second.ok()) << second.status();
  ASSERT_GT(second->samples.size(), 0U);
  EXPECT_EQ(second->content_start, MediaTime::FromSeconds(30));
  auto drained = provider->DrainAudio(stream, AudioDrainMode::kEndOfStream);
  ASSERT_TRUE(drained.ok()) << drained.status();
  const MediaTime end =
      drained->samples.empty()
          ? second->content_start + second->content_duration
          : drained->content_start + drained->content_duration;
  EXPECT_EQ(end, MediaTime::FromSeconds(30) + TimeDelta::FromMilliseconds(100));
  EXPECT_NEAR(
      static_cast<double>(second->samples.size() + drained->samples.size()) /
          2.0,
      kFrames * 2.0, 2.0);
}

TEST(DesktopPortTest, ExposesFileAndHttpByteStreamProviders) {
  auto port = CreatePort(HeadlessOptions());
  ASSERT_TRUE(port.ok()) << port.status();
  const auto providers = (*port)->ByteStreamProviders();
  ASSERT_EQ(providers.size(), 2U);
  EXPECT_EQ(providers[0]->Schemes(), (std::vector<std::string>{"file"}));
  EXPECT_EQ(providers[1]->Schemes(),
            (std::vector<std::string>{"http", "https"}));
  EXPECT_TRUE((*port)->ElementaryStreamProviders().empty());
}

TEST(DesktopPortTest, ExposesFallbackDemuxerProvider) {
  auto port = CreatePort(HeadlessOptions());
  ASSERT_TRUE(port.ok()) << port.status();
  const auto probe = (*port)->ProbeFallbackDemuxer({}, "");
  ASSERT_TRUE(probe.ok()) << probe.status();
  EXPECT_FALSE(probe->supported);
}

TEST(DesktopPortTest, AnswersAudioPreferenceQueries) {
  auto port = CreatePort(HeadlessOptions());
  ASSERT_TRUE(port.ok()) << port.status();
  const auto preferences = (*port)->GetAudioPreferences();
  ASSERT_TRUE(preferences.ok()) << preferences.status();
  for (const std::string& tag : preferences->preferred_languages) {
    EXPECT_FALSE(tag.empty());
  }
}

TEST(DesktopPortTest, RunsPostedTasksOnItsTaskRunnerSequence) {
  auto port = CreatePort(HeadlessOptions());
  ASSERT_TRUE(port.ok()) << port.status();
  std::mutex mutex;
  std::condition_variable condition;
  bool completed = false;
  bool on_sequence = false;
  auto runner = (*port)->CreateTaskRunner(TaskPriority::kControl,
                                          BlockingPolicy::kNonBlocking);
  ASSERT_TRUE(runner.ok()) << runner.status();
  ASSERT_TRUE((*runner)
                  ->PostTask(
                      [&] {
                        {
                          const std::scoped_lock lock(mutex);
                          completed = true;
                          on_sequence = (*runner)->RunsTasksInCurrentSequence();
                          condition.notify_one();
                        }
                      },
                      absl::ZeroDuration())
                  .ok());
  std::unique_lock lock(mutex);
  condition.wait(lock, [&] { return completed; });
  EXPECT_TRUE(on_sequence);
}

TEST(DesktopPortTest, ReturnsConfiguredBufferBudgets) {
  BufferBudgets expected;
  expected.video_max_bytes = 32U * 1024U * 1024U;
  expected.audio_max_bytes = 4U * 1024U * 1024U;
  DesktopPortOptions options = HeadlessOptions();
  options.buffer_budgets = expected;
  auto port = CreatePort(std::move(options));
  ASSERT_TRUE(port.ok()) << port.status();
  const BufferBudgets actual = (*port)->GetBufferBudgets();
  EXPECT_EQ(actual.video_max_bytes, expected.video_max_bytes);
  EXPECT_EQ(actual.audio_max_bytes, expected.audio_max_bytes);
}

TEST(DesktopPortTest, CombinesOptionAndIncomingDecoderExclusions) {
  DesktopPortOptions options = HeadlessOptions();
  options.decoder_settings.blocklist_extra_decoders = {"ffmpeg.h264:vp9"};
  DecoderSettings incoming;
  incoming.blocklist_extra_decoders = {"ffmpeg.h264:vp9"};
  EXPECT_TRUE(CreateVideoPlayer(options, incoming).ok());

  options.decoder_settings.blocklist_extra_decoders = {"ffmpeg.h264:h264"};
  auto status = CreateVideoPlayer(options, incoming);
  EXPECT_EQ(status.code(), absl::StatusCode::kUnimplemented);
  EXPECT_EQ(status.message(), "stream codec is unsupported");

  options.decoder_settings.blocklist_extra_decoders = {"ffmpeg.h264:vp9"};
  incoming.blocklist_extra_decoders = {"ffmpeg.h264:h264"};
  status = CreateVideoPlayer(options, incoming);
  EXPECT_EQ(status.code(), absl::StatusCode::kUnimplemented);
  EXPECT_EQ(status.message(), "stream codec is unsupported");
}

TEST(DesktopPortTest, CapabilityAnswersFollowThePlayersDecoderExclusions) {
  DecoderSettings incoming;
  incoming.blocklist_extra_decoders = {"ffmpeg.vp9", "ffmpeg.aac"};
  const DecodeObservation observation =
      ObserveVideoPlayer(HeadlessOptions(), incoming);
  ASSERT_TRUE(observation.created.ok()) << observation.created;
  EXPECT_TRUE(observation.h264.supported);
  EXPECT_FALSE(observation.vp9.supported);
  EXPECT_FALSE(observation.aac.supported);
}

TEST(DesktopPortTest, HeadlessAutoOffersNoHardwareCandidate) {
  const DecodeObservation observation =
      ObserveVideoPlayer(HeadlessOptions(), DecoderSettings{});
  ASSERT_TRUE(observation.created.ok()) << observation.created;
  EXPECT_TRUE(
      std::ranges::none_of(observation.video_candidates, IsHardwareName));
  EXPECT_FALSE(observation.h264.power_efficient);
  ASSERT_TRUE(observation.statistics.has_value());
  EXPECT_EQ(observation.statistics->video_decoder, "ffmpeg.h264");
  EXPECT_EQ(observation.statistics->video_decoder_kind,
            DecoderKind::kBundledSoftware);
}

TEST(DesktopPortTest, AlwaysFromThePlayerPrefersHardwareVideoDecoders) {
  DecoderSettings incoming;
  incoming.prefer_hardware = HardwarePreference::kAlways;
  const DecodeObservation observation =
      ObserveVideoPlayer(HeadlessOptions(), incoming);
  EXPECT_TRUE(observation.aac.supported);
  EXPECT_TRUE(observation.vp9.supported);
  EXPECT_FALSE(observation.audio_candidates.empty());
  ASSERT_TRUE(observation.created.ok()) << observation.created;
  EXPECT_EQ(observation.h264.power_efficient, HardwareH264Available());
  ASSERT_TRUE(observation.statistics.has_value());
  EXPECT_EQ(observation.statistics->video_decoder,
            HardwareH264Available() ? "videotoolbox.h264" : "ffmpeg.h264");
  EXPECT_EQ(observation.statistics->video_decoder_kind,
            HardwareH264Available() ? DecoderKind::kHardware
                                    : DecoderKind::kBundledSoftware);
}

TEST(DesktopPortTest, ThePlayersExplicitPreferenceOverridesTheOption) {
  DesktopPortOptions options = HeadlessOptions();
  options.decoder_settings.prefer_hardware = HardwarePreference::kAlways;
  DecoderSettings incoming;
  incoming.prefer_hardware = HardwarePreference::kNever;
  const DecodeObservation observation = ObserveVideoPlayer(options, incoming);
  ASSERT_TRUE(observation.created.ok()) << observation.created;
  EXPECT_TRUE(
      std::ranges::none_of(observation.video_candidates, IsHardwareName));
  ASSERT_TRUE(observation.statistics.has_value());
  EXPECT_EQ(observation.statistics->video_decoder, "ffmpeg.h264");
}

TEST(DesktopPortTest, AutoFromThePlayerKeepsTheOptionPreference) {
  DesktopPortOptions options = HeadlessOptions();
  options.decoder_settings.prefer_hardware = HardwarePreference::kAlways;
  const DecodeObservation observation =
      ObserveVideoPlayer(options, DecoderSettings{});
  ASSERT_TRUE(observation.created.ok()) << observation.created;
  EXPECT_EQ(observation.h264.power_efficient, HardwareH264Available());
}

DecodingCapability QueryUhdHevc(const DesktopPortOptions& options) {
  auto port = CreatePort(options);
  EXPECT_TRUE(port.ok());
  CapabilityRequest request;
  request.stream.codec = CodecId::kHevc;
  request.stream.codec_string = "hvc1.2.4.L153.B0";
  VideoInfo video;
  video.coded_width = 3840;
  video.coded_height = 2160;
  video.display_width = 3840;
  video.display_height = 2160;
  video.frame_rate = Rational::Of(30, 1);
  request.stream.format = video;
  request.mime_type = "video/mp4";
  auto capability = (*port)->QueryDecoding(request);
  EXPECT_TRUE(capability.ok());
  return capability.ok() ? *capability : DecodingCapability{};
}

TEST(DesktopPortTest, OffersHardwareDecodingOnlyWhenTheSurfacePathAllowsIt) {
  DesktopPortOptions options = HeadlessOptions();
  options.decoder_settings.prefer_hardware = HardwarePreference::kAuto;
  EXPECT_FALSE(QueryUhdHevc(options).power_efficient);
  options.decoder_settings.prefer_hardware = HardwarePreference::kNever;
  EXPECT_FALSE(QueryUhdHevc(options).power_efficient);
  options.decoder_settings.prefer_hardware = HardwarePreference::kAlways;
  EXPECT_EQ(QueryUhdHevc(options).power_efficient, HardwareHevcAvailable());
}

TEST(DesktopPortTest, AHeadlessPortReportsTheDisplayItWasCreatedWith) {
  DesktopPortOptions options = HeadlessOptions();
  options.headless_display = DisplayBox{.width = 640, .height = 360};
  auto port = CreatePort(options);
  ASSERT_TRUE(port.ok());
  auto sink = (*port)->CreateVideoSink(OutputMode::kTexture);
  ASSERT_TRUE(sink.ok());
  EXPECT_EQ((*sink)->GetDisplayBox(),
            (DisplayBox{.width = 640, .height = 360}));
}

TEST(DesktopPortTest, AHeadlessPortWithoutADisplayReportsItAsUnknown) {
  auto port = CreatePort(HeadlessOptions());
  ASSERT_TRUE(port.ok());
  auto sink = (*port)->CreateVideoSink(OutputMode::kTexture);
  ASSERT_TRUE(sink.ok());
  EXPECT_EQ((*sink)->GetDisplayBox(), DisplayBox{});
}

TEST(DesktopPortTest, TheDefaultPortPassesTheHeadlessDisplayOn) {
  auto port = penumbra::CreateDefaultPort(
      true, std::nullopt, DisplayBox{.width = 640, .height = 360});
  ASSERT_TRUE(port.ok());
  auto sink = (*port)->CreateVideoSink(OutputMode::kTexture);
  ASSERT_TRUE(sink.ok());
  EXPECT_EQ((*sink)->GetDisplayBox(),
            (DisplayBox{.width = 640, .height = 360}));
}

}
}
