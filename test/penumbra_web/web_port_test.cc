#include "penumbra/web/port/web_port.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "fake_media_source.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "penumbra/interface/encryption_info.h"
#include "penumbra/interface/http_transport.h"
#include "penumbra/interface/interface.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/interface/subtitle_charset.h"
#include "penumbra/interface/task_runner.h"
#include "penumbra/web/mse/media_source_driver.h"

namespace penumbra::web {
namespace {

using ::testing::ElementsAre;
using ::testing::IsEmpty;

constexpr std::string_view kAvcCHex =
    "01640028ffe1001b67640028acd940780227e5c044000003000400000300c03c60c65801"
    "000668ebe3cb22c0fdf8f800";

std::vector<uint8_t> FromHex(std::string_view hex) {
  std::vector<uint8_t> bytes;
  for (size_t i = 0; i + 1 < hex.size(); i += 2) {
    bytes.push_back(static_cast<uint8_t>(
        std::stoi(std::string(hex.substr(i, 2)), nullptr, 16)));
  }
  return bytes;
}

class FakeOutput final : public MediaOutput {
 public:
  explicit FakeOutput(test::FakeMediaSource* source) : source_(source) {}

  [[nodiscard]] bool IsTypeSupported(
      std::string_view mime_type) const override {
    return !source_->unsupported_types.contains(std::string(mime_type));
  }
  [[nodiscard]] bool SupportsChangeType() const override {
    return source_->supports_change_type;
  }
  std::unique_ptr<MediaSourceDriver> CreateDriver() override {
    ++drivers;
    return source_->CreateDriver();
  }

  int drivers = 0;

 private:
  test::FakeMediaSource* source_;
};

class ManualRunner final : public ControlTaskRunner {
 public:
  absl::Status PostTask(Task task,
                        [[maybe_unused]] absl::Duration delay) override {
    tasks.push_back(std::move(task));
    return absl::OkStatus();
  }
  [[nodiscard]] bool RunsTasksInCurrentSequence() const override {
    return true;
  }
  std::vector<Task> tasks;
};

class Recorder final : public PlayerCallbacks {
 public:
  absl::Status OnEvent(PlayerEvent event) override {
    events.push_back(std::move(event));
    return absl::OkStatus();
  }
  std::vector<PlayerEvent> events;
};

class NullTransport final : public HttpTransport {
 public:
  absl::StatusOr<std::unique_ptr<HttpRequestHandle>> Start(
      HttpRequest request,
      std::shared_ptr<HttpTransportCallbacks> callbacks) override {
    static_cast<void>(request);
    static_cast<void>(callbacks);
    return absl::UnavailableError("offline");
  }
  absl::Status Stop() override { return absl::OkStatus(); }
};

class PressureObserver final : public MemoryPressureObserver {
 public:
  absl::Status OnMemoryPressure(MemoryPressure pressure) override {
    static_cast<void>(pressure);
    return absl::OkStatus();
  }
};

class CaptionObserver final : public CaptionPreferencesObserver {
 public:
  void OnCaptionPreferencesChanged(
      const CaptionPreferences& preferences) override {
    static_cast<void>(preferences);
  }
};

StreamConfig VideoConfig(uint32_t id = 1) {
  StreamConfig config;
  config.info.track_id = id;
  config.info.codec = CodecId::kH264;
  config.info.codec_string = "avc1.640028";
  config.info.codec_config = SharedBytes::Adopt(FromHex(kAvcCHex));
  config.info.nal_unit_framing = NalUnitFraming::kAnnexB;
  config.info.nal_length_size = 4;
  config.info.time_base = Rational::Of(1, 90000);
  config.info.format = VideoInfo{.coded_width = 1920,
                                 .coded_height = 1080,
                                 .display_width = 1920,
                                 .display_height = 1080,
                                 .sample_aspect_ratio = Rational::Of(1, 1),
                                 .frame_rate = Rational::Of(30, 1),
                                 .color = {},
                                 .hdr_static_metadata = {},
                                 .dolby_vision = std::nullopt,
                                 .rotation = VideoRotation::kNone};
  config.output_mode = OutputMode::kTexture;
  return config;
}

StreamConfig AudioConfig(uint32_t id = 2) {
  StreamConfig config;
  config.info.track_id = id;
  config.info.codec = CodecId::kAac;
  config.info.codec_string = "mp4a.40.2";
  config.info.codec_config = SharedBytes::Adopt({0x12, 0x10});
  config.info.aac_framing = AacFraming::kRaw;
  config.info.time_base = Rational::Of(1, 44100);
  config.info.format = AudioInfo{.sample_rate = 44100,
                                 .channel_count = 2,
                                 .channel_mask = 0,
                                 .sample_format = SampleFormat::kUnknown};
  return config;
}

CapabilityRequest Request(const StreamConfig& config) {
  CapabilityRequest request;
  request.stream = config.info;
  return request;
}

class WebPortTest : public ::testing::Test {
 protected:
  void SetUp() override { Build(); }

  void Build(bool with_output = true, bool with_transport = true) {
    output_ = std::make_shared<FakeOutput>(&source_);
    WebPortOptions options;
    if (with_output) {
      options.output = output_;
    }
    if (with_transport) {
      options.transport = std::make_shared<NullTransport>();
    }
    options.now = [this] { return clock_; };
    options.log = [this](LogLevel level, std::string_view message) {
      logs_.push_back(std::string(message) + ":" +
                      std::to_string(static_cast<int>(level)));
    };
    options.buffer_budgets = {.video_max_bytes = 100, .audio_max_bytes = 50};
    auto created = CreateWebPort(std::move(options));
    ASSERT_TRUE(created.ok());
    port_ = *std::move(created);
  }

  absl::StatusOr<std::unique_ptr<Player>> CreatePlayer(
      std::vector<StreamConfig> streams) {
    PlayerConfig config;
    config.streams = std::move(streams);
    config.initial_ticket = 3;
    return port_->CreatePlayer(config, recorder_);
  }

  absl::Duration clock_ = absl::ZeroDuration();
  test::FakeMediaSource source_{&clock_};
  std::shared_ptr<FakeOutput> output_;
  std::unique_ptr<Port> port_;
  std::shared_ptr<ManualRunner> runner_ = std::make_shared<ManualRunner>();
  std::shared_ptr<Recorder> recorder_ = std::make_shared<Recorder>();
  std::vector<std::string> logs_;
};

TEST_F(WebPortTest, ReportsOneMediaElement) {
  const auto limits = port_->GetLimits();
  ASSERT_TRUE(limits.ok());
  EXPECT_EQ(limits->api_version, kApiVersion);
  EXPECT_EQ(limits->max_players, 1U);
  EXPECT_EQ(limits->truncation_guard, TimeDelta::FromSeconds(1));
  EXPECT_TRUE(limits->may_refuse_start);
}

TEST_F(WebPortTest, ReportsTheBrowserMemoryEstimate) {
  EXPECT_EQ(port_->GetDeviceMemorySignals(), DeviceMemorySignals{});
  WebPortOptions options;
  options.now = [] { return absl::ZeroDuration(); };
  options.device_memory.device_memory_gib = 0.5;
  auto created = CreateWebPort(std::move(options));
  ASSERT_TRUE(created.ok());
  EXPECT_EQ((*created)->GetDeviceMemorySignals().device_memory_gib, 0.5);
}

TEST_F(WebPortTest, ProvidesTheSubtitleCharsetConverter) {
  const auto converter = port_->GetSubtitleCharsetConverter();
  ASSERT_NE(converter, nullptr);
  EXPECT_EQ(converter->Decode(SubtitleCharset::kShiftJis, "\x82\xa0"), "あ");
  EXPECT_EQ(converter->Decode(SubtitleCharset::kGb18030, "\xc4\xe3"), "你");
  EXPECT_FALSE(
      converter->Decode(SubtitleCharset::kShiftJis, "\x82").has_value());
}

TEST_F(WebPortTest, NeedsAClockToBeCreated) {
  EXPECT_EQ(CreateWebPort({}).status().code(),
            absl::StatusCode::kInvalidArgument);
}

TEST_F(WebPortTest, DeclaresSupportedFragmentedMp4Codecs) {
  const auto video = port_->QueryDecoding(Request(VideoConfig()));
  ASSERT_TRUE(video.ok());
  EXPECT_TRUE(video->supported);
  EXPECT_TRUE(video->smooth);
  EXPECT_EQ(video->preferred_output_mode, OutputMode::kPunchOut);
  EXPECT_FALSE(video->accepts_fragments);
  const auto audio = port_->QueryDecoding(Request(AudioConfig()));
  ASSERT_TRUE(audio.ok());
  EXPECT_TRUE(audio->supported);
}

TEST_F(WebPortTest, ConsultsTheBrowserForTheMimeType) {
  source_.unsupported_types.insert("video/mp4; codecs=\"avc1.640028\"");
  const auto video = port_->QueryDecoding(Request(VideoConfig()));
  ASSERT_TRUE(video.ok());
  EXPECT_FALSE(video->supported);
  EXPECT_FALSE(video->smooth);
  EXPECT_TRUE(port_->QueryDecoding(Request(AudioConfig()))->supported);
}

TEST_F(WebPortTest, Mp3IsQueriedByItsMp4CodecString) {
  StreamConfig mp3 = AudioConfig();
  mp3.info.codec = CodecId::kMp3;
  mp3.info.codec_string = "mp3";
  mp3.info.codec_config = SharedBytes{};
  EXPECT_TRUE(port_->QueryDecoding(Request(mp3))->supported);
  source_.unsupported_types.insert("audio/mp4; codecs=\"mp4a.6B\"");
  EXPECT_FALSE(port_->QueryDecoding(Request(mp3))->supported);
  mp3.info.format = AudioInfo{.sample_rate = 22050,
                              .channel_count = 1,
                              .channel_mask = 0,
                              .sample_format = SampleFormat::kUnknown};
  EXPECT_TRUE(port_->QueryDecoding(Request(mp3))->supported);
  source_.unsupported_types.insert("audio/mp4; codecs=\"mp4a.69\"");
  EXPECT_FALSE(port_->QueryDecoding(Request(mp3))->supported);
}

TEST_F(WebPortTest, QueriesWithoutACodecStringUseTheBareType) {
  StreamConfig video = VideoConfig();
  video.info.codec_string.clear();
  source_.unsupported_types.insert("video/mp4");
  EXPECT_FALSE(port_->QueryDecoding(Request(video))->supported);
}

TEST_F(WebPortTest, RejectsCodecsTheMuxerCannotCarry) {
  for (const CodecId codec :
       {CodecId::kVp8, CodecId::kVorbis, CodecId::kTheora, CodecId::kUnknown}) {
    StreamConfig audio = AudioConfig();
    audio.info.codec = codec;
    EXPECT_FALSE(port_->QueryDecoding(Request(audio))->supported);
  }
  for (const CodecId codec :
       {CodecId::kH264, CodecId::kHevc, CodecId::kVp9, CodecId::kAv1,
        CodecId::kAac, CodecId::kOpus, CodecId::kAc3, CodecId::kEac3,
        CodecId::kFlac, CodecId::kMp3}) {
    StreamConfig audio = AudioConfig();
    audio.info.codec = codec;
    EXPECT_TRUE(port_->QueryDecoding(Request(audio))->supported);
  }
}

TEST_F(WebPortTest, ProtectedAndTextStreamsAreNotDecodable) {
  CapabilityRequest keyed = Request(VideoConfig());
  keyed.key_system = "com.widevine.alpha";
  EXPECT_FALSE(port_->QueryDecoding(keyed)->supported);
  CapabilityRequest encrypted = Request(VideoConfig());
  encrypted.encryption_scheme = EncryptionScheme::kCenc;
  EXPECT_FALSE(port_->QueryDecoding(encrypted)->supported);
  CapabilityRequest text;
  text.stream.codec = CodecId::kH264;
  text.stream.format = TextInfo{};
  EXPECT_FALSE(port_->QueryDecoding(text)->supported);
}

TEST_F(WebPortTest, WithoutAMediaElementNothingIsDecodable) {
  Build(false);
  EXPECT_FALSE(port_->QueryDecoding(Request(VideoConfig()))->supported);
  EXPECT_FALSE(*port_->CanChangeType(VideoConfig(), VideoConfig()));
  EXPECT_EQ(CreatePlayer({VideoConfig()}).status().code(),
            absl::StatusCode::kFailedPrecondition);
}

TEST_F(WebPortTest, ChangeTypeFollowsTheBrowser) {
  StreamConfig other = VideoConfig();
  other.info.codec = CodecId::kHevc;
  other.info.codec_string = "hvc1.1.6.L93.B0";
  EXPECT_TRUE(*port_->CanChangeType(VideoConfig(), VideoConfig()));
  EXPECT_TRUE(*port_->CanChangeType(VideoConfig(), other));
  source_.supports_change_type = false;
  EXPECT_FALSE(*port_->CanChangeType(VideoConfig(), other));
  EXPECT_TRUE(*port_->CanChangeType(VideoConfig(), VideoConfig()));
  source_.supports_change_type = true;
  source_.unsupported_types.insert("video/mp4; codecs=\"hvc1.1.6.L93.B0\"");
  EXPECT_FALSE(*port_->CanChangeType(VideoConfig(), other));
  EXPECT_FALSE(*port_->CanChangeType(VideoConfig(), AudioConfig()));
  StreamConfig vorbis = AudioConfig();
  vorbis.info.codec = CodecId::kVorbis;
  EXPECT_FALSE(*port_->CanChangeType(AudioConfig(), vorbis));
}

TEST_F(WebPortTest, PlayersNeedAControlRunner) {
  EXPECT_EQ(CreatePlayer({VideoConfig()}).status().code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(output_->drivers, 0);
  EXPECT_EQ(port_->SetControlTaskRunner(nullptr).code(),
            absl::StatusCode::kInvalidArgument);
}

TEST_F(WebPortTest, CreatesAMediaSourcePlayerForTheStreams) {
  ASSERT_TRUE(port_->SetControlTaskRunner(runner_).ok());
  auto player = CreatePlayer({VideoConfig(), AudioConfig()});
  ASSERT_TRUE(player.ok());
  EXPECT_EQ(output_->drivers, 1);
  const OpenRequest& request = source_.Request();
  EXPECT_EQ(request.epoch, 3U);
  ASSERT_EQ(request.buffers.size(), 2U);
  EXPECT_EQ(request.buffers[0].track_id, 1U);
  EXPECT_EQ(request.buffers[0].mime_type, "video/mp4; codecs=\"avc1.640028\"");
  EXPECT_EQ(request.buffers[1].mime_type, "audio/mp4; codecs=\"mp4a.40.2\"");
  EXPECT_FALSE(source_.Closed());
  EXPECT_THAT(logs_,
              ElementsAre("web_output_selected path=mse reason=preferred:2"));
}

TEST_F(WebPortTest, MediaElementAloneChecksTheMuxersOutputType) {
  ASSERT_TRUE(port_->SetControlTaskRunner(runner_).ok());
  source_.unsupported_types.insert("video/mp4; codecs=\"avc1.640028\"");
  EXPECT_EQ(CreatePlayer({VideoConfig()}).status().code(),
            absl::StatusCode::kUnimplemented);
  EXPECT_EQ(output_->drivers, 1);
  EXPECT_THAT(logs_, IsEmpty());
}

TEST_F(WebPortTest, AllowsOnePlayerUntilItIsDestroyed) {
  ASSERT_TRUE(port_->SetControlTaskRunner(runner_).ok());
  auto first = CreatePlayer({VideoConfig()});
  ASSERT_TRUE(first.ok());
  EXPECT_EQ(CreatePlayer({VideoConfig()}).status().code(),
            absl::StatusCode::kResourceExhausted);
  first->reset();
  EXPECT_TRUE(source_.Closed());
  EXPECT_TRUE(CreatePlayer({VideoConfig()}).ok());
}

TEST_F(WebPortTest, RejectedStreamsDoNotHoldTheMediaElement) {
  ASSERT_TRUE(port_->SetControlTaskRunner(runner_).ok());
  StreamConfig text = VideoConfig(9);
  text.info.format = TextInfo{};
  EXPECT_EQ(CreatePlayer({text}).status().code(),
            absl::StatusCode::kUnimplemented);
  EXPECT_THAT(logs_, IsEmpty());
  EXPECT_TRUE(CreatePlayer({VideoConfig()}).ok());
}

TEST_F(WebPortTest, ForwardsPlayerOperations) {
  ASSERT_TRUE(port_->SetControlTaskRunner(runner_).ok());
  auto created = CreatePlayer({VideoConfig(), AudioConfig()});
  ASSERT_TRUE(created.ok());
  Player& player = **created;
  EXPECT_TRUE(player.SetPlaybackRate(1.0).ok());
  EXPECT_TRUE(player.SetPreservesPitch(false).ok());
  EXPECT_TRUE(player.SetVolume(0.5).ok());
  EXPECT_FALSE(player.SetVolume(2.0).ok());
  EXPECT_TRUE(player.SetBounds(1, {}).ok());
  EXPECT_TRUE(player.GetSnapshot().ok());
  EXPECT_FALSE(player.GetCurrentFrame(1).ok());
  EXPECT_TRUE(player.Seek(4, MediaTime::FromSeconds(2)).ok());
  EXPECT_TRUE(player.Flush(5).ok());
  EXPECT_TRUE(player.TruncateTrack(5, 1, MediaTime::FromSeconds(9)).ok());
  EXPECT_EQ(player.TruncateTrack(5, 99, MediaTime::FromSeconds(9)).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_FALSE(player.WriteFragment(5, 1, {}).ok());
  EXPECT_EQ(player.WriteSamples(5, 99, {}).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_TRUE(player.Stop().ok());
}

TEST_F(WebPortTest, ForwardsTimelineChangesToTheMediaSource) {
  ASSERT_TRUE(port_->SetControlTaskRunner(runner_).ok());
  auto created = CreatePlayer({VideoConfig(), AudioConfig()});
  ASSERT_TRUE(created.ok());
  const Timeline updated{
      .duration = MediaTime::Unknown(),
      .seekable = TimeRange{.start = MediaTime::FromSeconds(1),
                            .end = MediaTime::FromSeconds(25)}};
  ASSERT_TRUE((*created)->SetTimeline(updated).ok());
  EXPECT_EQ(source_.AppliedTimeline(), updated);
}

TEST_F(WebPortTest, ProvidesTheHttpByteStreamProvider) {
  const auto providers = port_->ByteStreamProviders();
  ASSERT_EQ(providers.size(), 1U);
  EXPECT_THAT(providers[0]->Schemes(), ElementsAre("http", "https"));
  EXPECT_THAT(port_->ElementaryStreamProviders(), IsEmpty());
  EXPECT_TRUE(port_->GetHttpTransport().ok());
  Build(true, false);
  EXPECT_EQ(port_->GetHttpTransport().status().code(),
            absl::StatusCode::kFailedPrecondition);
}

TEST_F(WebPortTest, DecodesInTheBrowser) {
  const auto candidates = port_->GetDecoderCandidates(StreamType::kVideo);
  ASSERT_TRUE(candidates.ok());
  EXPECT_THAT(*candidates, IsEmpty());
  EXPECT_EQ(port_->CreateVideoSink(OutputMode::kPunchOut).status().code(),
            absl::StatusCode::kUnimplemented);
  EXPECT_EQ(port_->CreateAudioSink().status().code(),
            absl::StatusCode::kUnimplemented);
  EXPECT_EQ(port_->CreateDecoder({}, VideoConfig(), 1, nullptr).status().code(),
            absl::StatusCode::kUnimplemented);
  EXPECT_EQ(port_
                ->CreateTaskRunner(TaskPriority::kControl,
                                   BlockingPolicy::kNonBlocking)
                .status()
                .code(),
            absl::StatusCode::kUnimplemented);
}

TEST_F(WebPortTest, HasNoFallbackDemuxer) {
  const auto probe = port_->ProbeFallbackDemuxer({}, "clip.avi");
  ASSERT_TRUE(probe.ok());
  EXPECT_FALSE(probe->supported);
  EXPECT_EQ(port_->OpenFallbackDemuxer({}, nullptr, nullptr).status().code(),
            absl::StatusCode::kUnimplemented);
}

TEST_F(WebPortTest, ForwardsLogsAndReportsBudgets) {
  EXPECT_TRUE(port_->Log(LogLevel::kWarning, "slow").ok());
  EXPECT_THAT(logs_, ElementsAre("slow:3"));
  const BufferBudgets budgets = port_->GetBufferBudgets();
  EXPECT_EQ(budgets.video_max_bytes, std::optional<uint64_t>(100));
  EXPECT_EQ(budgets.audio_max_bytes, std::optional<uint64_t>(50));
  WebPortOptions quiet;
  quiet.now = [] { return absl::ZeroDuration(); };
  auto port = CreateWebPort(std::move(quiet));
  ASSERT_TRUE(port.ok());
  EXPECT_TRUE((*port)->Log(LogLevel::kError, "ignored").ok());
}

TEST_F(WebPortTest, AcceptsObservers) {
  EXPECT_TRUE(port_->GetCaptionPreferences().ok());
  EXPECT_TRUE(
      port_->SetCaptionPreferencesObserver(std::make_shared<CaptionObserver>())
          .ok());
  EXPECT_TRUE(
      port_->SetMemoryPressureObserver(std::make_shared<PressureObserver>())
          .ok());
}

}
}
