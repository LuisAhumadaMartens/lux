#include "penumbra/desktop/desktop_port.h"

#include <chrono>
#include <condition_variable>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/time/time.h"
#include "gtest/gtest.h"
#include "penumbra/desktop/av_sync_capture.h"
#include "penumbra/interface/decoder_types.h"
#include "penumbra/interface/interface.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/interface/task_runner.h"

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
  EXPECT_EQ(status.message(),
            "no decoder remains after filtering for the stream");

  options.decoder_settings.blocklist_extra_decoders = {"ffmpeg.h264:vp9"};
  incoming.blocklist_extra_decoders = {"ffmpeg.h264:h264"};
  status = CreateVideoPlayer(options, incoming);
  EXPECT_EQ(status.code(), absl::StatusCode::kUnimplemented);
  EXPECT_EQ(status.message(),
            "no decoder remains after filtering for the stream");
}

TEST(DesktopPortTest,
     KeepsOptionHardwarePreferenceInsteadOfIncomingPreference) {
  DesktopPortOptions options = HeadlessOptions();
  DecoderSettings incoming;
  incoming.prefer_hardware = HardwarePreference::kAlways;
  EXPECT_TRUE(CreateVideoPlayer(options, incoming).ok());

  options.decoder_settings.prefer_hardware = HardwarePreference::kAlways;
  incoming.prefer_hardware = HardwarePreference::kNever;
  const auto status = CreateVideoPlayer(options, incoming);
  EXPECT_EQ(status.code(), absl::StatusCode::kUnimplemented);
  EXPECT_EQ(status.message(),
            "no decoder remains after filtering for the stream");
}

}
}
