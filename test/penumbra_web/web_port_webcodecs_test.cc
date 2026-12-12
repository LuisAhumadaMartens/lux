#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/time/time.h"
#include "fake_frame_output.h"
#include "fake_media_source.h"
#include "gmock/gmock.h"
#include "gtest/gtest.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/encryption_info.h"
#include "penumbra/interface/http_transport.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/interface/task_runner.h"
#include "penumbra/web/mse/media_source_driver.h"
#include "penumbra/web/port/web_port.h"
#include "penumbra/web/webcodecs/frame_output.h"
#include "penumbra/web/webcodecs/output_path.h"
#include "penumbra_conformance/control_runner_adapter.h"
#include "umbra/base/task_runner.h"
#include "umbra/base/test_support/test_task_environment.h"

namespace penumbra::web {
namespace {

using ::testing::IsEmpty;

constexpr uint32_t kVideoTrack = 1;
constexpr uint32_t kAudioTrack = 2;
constexpr SeekTicket kTicket = 3;
constexpr size_t kOpenFrameBound = 12;
constexpr int kSampleRate = 48000;
constexpr int kAudioPacketFrames = 960;
constexpr int64_t kPacketMicros = 20000;

class FakeOutput final : public MediaOutput {
 public:
  explicit FakeOutput(test::FakeMediaSource* source) : source_(source) {}

  [[nodiscard]] bool IsTypeSupported(
      std::string_view mime_type) const override {
    return !source_->unsupported_types.contains(std::string(mime_type));
  }
  [[nodiscard]] bool SupportsChangeType() const override { return true; }
  std::unique_ptr<MediaSourceDriver> CreateDriver() override {
    ++drivers;
    return source_->CreateDriver();
  }
  [[nodiscard]] OutputPathPreference PreferredOutputPath() const override {
    return preference;
  }
  [[nodiscard]] bool DeviceRequiresMse() const override { return requires_mse; }

  int drivers = 0;
  OutputPathPreference preference = OutputPathPreference::kAuto;
  bool requires_mse = false;

 private:
  test::FakeMediaSource* source_;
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

class Recorder final : public PlayerCallbacks {
 public:
  absl::Status OnEvent(PlayerEvent event) override {
    events.push_back(std::move(event));
    return absl::OkStatus();
  }

  [[nodiscard]] std::vector<PortError> Errors() const {
    std::vector<PortError> errors;
    for (const PlayerEvent& event : events) {
      if (const auto* error = std::get_if<PortError>(&event.detail)) {
        errors.push_back(*error);
      }
    }
    return errors;
  }

  [[nodiscard]] bool Ended() const {
    return std::ranges::any_of(events, [](const PlayerEvent& event) {
      const auto* changed = std::get_if<StateChanged>(&event.detail);
      return changed != nullptr && !changed->track_id.has_value() &&
             changed->state == PlayerState::kEndOfStream;
    });
  }

  std::vector<PlayerEvent> events;
};

StreamConfig H264Video(uint32_t id = kVideoTrack) {
  StreamConfig config;
  config.info.track_id = id;
  config.info.codec = CodecId::kH264;
  config.info.codec_string = "avc1.640028";
  config.info.codec_config = SharedBytes::Adopt(
      {1, 0x64, 0x00, 0x28, 0xFF, 0xE1, 0x00, 0x00, 0x01, 0x00, 0x00});
  config.info.nal_unit_framing = NalUnitFraming::kLengthPrefixed;
  config.info.nal_length_size = 4;
  config.info.time_base = Rational::Of(1, 90000);
  config.info.format = VideoInfo{.coded_width = 1280,
                                 .coded_height = 720,
                                 .display_width = 1280,
                                 .display_height = 720,
                                 .sample_aspect_ratio = Rational::Of(1, 1),
                                 .frame_rate = Rational::Of(30, 1),
                                 .color = {},
                                 .hdr_static_metadata = {},
                                 .dolby_vision = std::nullopt};
  config.output_mode = OutputMode::kPunchOut;
  return config;
}

StreamConfig AacAudio(uint32_t id = kAudioTrack) {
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

StreamConfig Vp8Video(uint32_t id = kVideoTrack) {
  StreamConfig config = H264Video(id);
  config.info.codec = CodecId::kVp8;
  config.info.codec_string = "vp8";
  config.info.codec_config = SharedBytes();
  config.info.nal_unit_framing = NalUnitFraming::kUnspecified;
  config.info.nal_length_size = 0;
  config.info.format = VideoInfo{.coded_width = 640,
                                 .coded_height = 360,
                                 .display_width = 640,
                                 .display_height = 360,
                                 .sample_aspect_ratio = Rational::Of(1, 1),
                                 .frame_rate = Rational::Of(30, 1),
                                 .color = {},
                                 .hdr_static_metadata = {},
                                 .dolby_vision = std::nullopt};
  return config;
}

StreamConfig VorbisAudio(uint32_t id = kAudioTrack) {
  StreamConfig config = AacAudio(id);
  config.info.codec = CodecId::kVorbis;
  config.info.codec_string = "vorbis";
  config.info.codec_config = SharedBytes::Adopt({1, 2, 3, 4});
  config.info.aac_framing = AacFraming::kUnspecified;
  config.info.time_base = Rational::Of(1, kSampleRate);
  config.info.format = AudioInfo{.sample_rate = kSampleRate,
                                 .channel_count = 2,
                                 .channel_mask = 0x3,
                                 .sample_format = SampleFormat::kUnknown};
  return config;
}

CapabilityRequest Request(const StreamConfig& config) {
  CapabilityRequest request;
  request.stream = config.info;
  return request;
}

EncodedSample Packet(uint32_t track, int64_t timestamp) {
  EncodedSample sample;
  sample.track_id = track;
  sample.data = SharedBytes::Adopt({1, 2, 3, 4});
  sample.pts = {.value = timestamp, .time_base = kMicrosecondTimeBase};
  sample.dts = sample.pts;
  sample.duration = {.value = kPacketMicros, .time_base = kMicrosecondTimeBase};
  sample.key_frame = true;
  return sample;
}

class WebCodecsPortTest : public ::testing::Test {
 protected:
  WebCodecsPortTest()
      : control_(std::make_shared<conformance::ControlRunnerAdapter>(
            environment_.CreateSequencedTaskRunner(
                umbra::base::TaskPriority::kControl))) {}

  void SetUp() override {
    frame_output_->SetSupport(StreamType::kVideo, "vp8",
                              CodecSupport::kSupported);
    frame_output_->SetSupport(StreamType::kAudio, "vorbis",
                              CodecSupport::kSupported);
    Build();
  }

  void Build(bool with_frame_output = true) {
    output_ = std::make_shared<FakeOutput>(&source_);
    WebPortOptions options;
    options.output = output_;
    if (with_frame_output) {
      options.frame_output = frame_output_;
    }
    options.transport = std::make_shared<NullTransport>();
    options.now = [this] { return clock_; };
    options.log = [this](LogLevel level, std::string_view message) {
      logs_.emplace_back(level, std::string(message));
    };
    auto created = CreateWebPort(std::move(options));
    ASSERT_TRUE(created.ok());
    port_ = *std::move(created);
    ASSERT_TRUE(port_->SetControlTaskRunner(control_).ok());
  }

  absl::StatusOr<std::unique_ptr<Player>> CreatePlayer(
      std::vector<StreamConfig> streams) {
    PlayerConfig config;
    config.streams = std::move(streams);
    config.initial_ticket = kTicket;
    absl::StatusOr<std::unique_ptr<Player>> result =
        absl::InternalError("the creation task did not run");
    Run([&] { result = port_->CreatePlayer(config, recorder_); });
    return result;
  }

  void Run(const std::function<void()>& task) {
    ASSERT_TRUE(control_->PostTask(task, absl::ZeroDuration()).ok());
    environment_.RunUntilIdle();
  }

  [[nodiscard]] std::shared_ptr<test::FakeCodecState> Codec(
      StreamType type) const {
    for (const auto& codec : frame_output_->Codecs()) {
      if (codec->type == type) {
        return codec;
      }
    }
    return nullptr;
  }

  [[nodiscard]] bool HasWarning() const {
    return std::ranges::any_of(logs_, [](const auto& entry) {
      return entry.first == LogLevel::kWarning;
    });
  }

  umbra::base::TestTaskEnvironment environment_;
  std::shared_ptr<conformance::ControlRunnerAdapter> control_;
  absl::Duration clock_ = absl::ZeroDuration();
  test::FakeMediaSource source_{&clock_};
  std::shared_ptr<FakeOutput> output_;
  std::shared_ptr<test::FakeFrameOutput> frame_output_ =
      std::make_shared<test::FakeFrameOutput>();
  std::unique_ptr<Port> port_;
  std::shared_ptr<Recorder> recorder_ = std::make_shared<Recorder>();
  std::vector<std::pair<LogLevel, std::string>> logs_;
};

TEST_F(WebCodecsPortTest, BuildsAMediaSourcePlayerForH264AndAac) {
  frame_output_->SetSupport(StreamType::kVideo, "avc1.640028",
                            CodecSupport::kSupported);
  frame_output_->SetSupport(StreamType::kAudio, "mp4a.40.2",
                            CodecSupport::kSupported);
  auto player = CreatePlayer({H264Video(), AacAudio()});
  ASSERT_TRUE(player.ok()) << player.status();
  EXPECT_EQ(output_->drivers, 1);
  EXPECT_THAT(frame_output_->Codecs(), IsEmpty());
  EXPECT_THAT(frame_output_->Canvases(), IsEmpty());
  EXPECT_THAT(frame_output_->Audio(), IsEmpty());
}

TEST_F(WebCodecsPortTest, BuildsTheReferencePlayerForVp8AndVorbis) {
  auto player = CreatePlayer({Vp8Video(), VorbisAudio()});
  ASSERT_TRUE(player.ok()) << player.status();
  EXPECT_EQ(output_->drivers, 0);
  ASSERT_EQ(frame_output_->Codecs().size(), 2U);
  ASSERT_NE(Codec(StreamType::kVideo), nullptr);
  ASSERT_NE(Codec(StreamType::kAudio), nullptr);
  ASSERT_EQ(frame_output_->Canvases().size(), 1U);
  EXPECT_TRUE(frame_output_->Canvases()[0]->started);
  ASSERT_EQ(frame_output_->Audio().size(), 1U);
  ASSERT_TRUE(frame_output_->Audio()[0]->format.has_value());
  EXPECT_EQ(frame_output_->Audio()[0]->format->sample_rate, kSampleRate);
  EXPECT_EQ(frame_output_->Audio()[0]->format->channel_count, 2);
  EXPECT_THAT(recorder_->Errors(), IsEmpty());
}

TEST_F(WebCodecsPortTest, WebCodecsPreferenceBuildsTheReferencePlayerForH264) {
  frame_output_->SetSupport(StreamType::kVideo, "avc1.640028",
                            CodecSupport::kSupported);
  frame_output_->SetSupport(StreamType::kAudio, "mp4a.40.2",
                            CodecSupport::kSupported);
  output_->preference = OutputPathPreference::kWebCodecs;
  auto player = CreatePlayer({H264Video(), AacAudio()});
  ASSERT_TRUE(player.ok()) << player.status();
  EXPECT_EQ(output_->drivers, 0);
  EXPECT_EQ(frame_output_->Codecs().size(), 2U);
  EXPECT_FALSE(HasWarning());
}

TEST_F(WebCodecsPortTest, ThePreferenceIsReadForEachPlayer) {
  frame_output_->SetSupport(StreamType::kVideo, "avc1.640028",
                            CodecSupport::kSupported);
  output_->preference = OutputPathPreference::kWebCodecs;
  {
    auto first = CreatePlayer({H264Video()});
    ASSERT_TRUE(first.ok()) << first.status();
    EXPECT_EQ(output_->drivers, 0);
  }
  output_->preference = OutputPathPreference::kMse;
  auto second = CreatePlayer({H264Video()});
  ASSERT_TRUE(second.ok()) << second.status();
  EXPECT_EQ(output_->drivers, 1);
}

TEST_F(WebCodecsPortTest, AnUnavailablePreferenceFallsBackWithAWarning) {
  output_->preference = OutputPathPreference::kMse;
  auto player = CreatePlayer({Vp8Video(), VorbisAudio()});
  ASSERT_TRUE(player.ok()) << player.status();
  EXPECT_EQ(output_->drivers, 0);
  EXPECT_TRUE(HasWarning());
}

TEST_F(WebCodecsPortTest, AnEncryptedStreamNeverTakesTheWebCodecsPath) {
  frame_output_->SetSupport(StreamType::kVideo, "avc1.640028",
                            CodecSupport::kSupported);
  output_->preference = OutputPathPreference::kWebCodecs;
  StreamConfig video = H264Video();
  video.encryption_scheme = EncryptionScheme::kCenc;
  auto player = CreatePlayer({video});
  EXPECT_EQ(player.status().code(), absl::StatusCode::kUnimplemented);
  EXPECT_EQ(output_->drivers, 1);
  EXPECT_THAT(frame_output_->Codecs(), IsEmpty());
  EXPECT_TRUE(HasWarning());
}

TEST_F(WebCodecsPortTest, AnEncryptedStreamMediaSourceCannotPlayHasNoPath) {
  StreamConfig video = Vp8Video();
  video.encryption_scheme = EncryptionScheme::kCenc;
  EXPECT_EQ(CreatePlayer({video}).status().code(),
            absl::StatusCode::kUnimplemented);
  EXPECT_THAT(frame_output_->Codecs(), IsEmpty());
}

TEST_F(WebCodecsPortTest, ADeviceWithOnlyManagedMediaSourcePlaysThroughIt) {
  output_->requires_mse = true;
  const auto capability = port_->QueryDecoding(Request(Vp8Video()));
  ASSERT_TRUE(capability.ok()) << capability.status();
  EXPECT_FALSE(capability->supported);
  EXPECT_EQ(CreatePlayer({Vp8Video(), VorbisAudio()}).status().code(),
            absl::StatusCode::kUnimplemented);
  frame_output_->SetSupport(StreamType::kVideo, "avc1.640028",
                            CodecSupport::kSupported);
  output_->preference = OutputPathPreference::kWebCodecs;
  auto player = CreatePlayer({H264Video()});
  ASSERT_TRUE(player.ok()) << player.status();
  EXPECT_EQ(output_->drivers, 1);
}

TEST_F(WebCodecsPortTest, NoPathPlaysAStreamNeitherOutputSupports) {
  frame_output_->SetSupport(StreamType::kAudio, "vorbis",
                            CodecSupport::kUnsupported);
  EXPECT_EQ(CreatePlayer({Vp8Video(), VorbisAudio()}).status().code(),
            absl::StatusCode::kUnimplemented);
  EXPECT_EQ(output_->drivers, 0);
  EXPECT_THAT(frame_output_->Canvases(), IsEmpty());
}

TEST_F(WebCodecsPortTest, AudioAndVideoNeverTakeDifferentPaths) {
  frame_output_->SetSupport(StreamType::kVideo, "avc1.640028",
                            CodecSupport::kSupported);
  auto player = CreatePlayer({H264Video(), VorbisAudio()});
  ASSERT_TRUE(player.ok()) << player.status();
  EXPECT_EQ(output_->drivers, 0);
  EXPECT_EQ(frame_output_->Codecs().size(), 2U);
}

TEST_F(WebCodecsPortTest,
       WithoutAFrameOutputTheMediaSourceStillPlaysH264AndAac) {
  Build(false);
  auto player = CreatePlayer({H264Video(), AacAudio()});
  ASSERT_TRUE(player.ok()) << player.status();
  EXPECT_EQ(output_->drivers, 1);
  EXPECT_FALSE(HasWarning());
}

TEST_F(WebCodecsPortTest, AForcedWebCodecsPreferenceWarnsWithoutAFrameOutput) {
  Build(false);
  output_->preference = OutputPathPreference::kWebCodecs;
  auto player = CreatePlayer({H264Video(), AacAudio()});
  ASSERT_TRUE(player.ok()) << player.status();
  EXPECT_EQ(output_->drivers, 1);
  EXPECT_TRUE(HasWarning());
}

TEST_F(WebCodecsPortTest, RejectsDuplicateMediaTypesBeforeAllocatingSinks) {
  EXPECT_EQ(
      CreatePlayer({Vp8Video(), Vp8Video(31), VorbisAudio()}).status().code(),
      absl::StatusCode::kUnimplemented);
  EXPECT_EQ(CreatePlayer({Vp8Video(), VorbisAudio(), VorbisAudio(31)})
                .status()
                .code(),
            absl::StatusCode::kUnimplemented);
  EXPECT_EQ(output_->drivers, 0);
  EXPECT_THAT(frame_output_->Canvases(), IsEmpty());
  EXPECT_THAT(frame_output_->Audio(), IsEmpty());
  EXPECT_THAT(frame_output_->Codecs(), IsEmpty());
  EXPECT_TRUE(CreatePlayer({Vp8Video(), VorbisAudio()}).ok());
}

TEST_F(WebCodecsPortTest, ReportsTheDecodingPathOfEachStream) {
  frame_output_->SetSupport(StreamType::kVideo, "avc1.640028",
                            CodecSupport::kSupported);
  const auto h264 = port_->QueryDecoding(Request(H264Video()));
  ASSERT_TRUE(h264.ok());
  EXPECT_TRUE(h264->supported);
  EXPECT_EQ(h264->preferred_output_mode, OutputMode::kPunchOut);
  const auto vp8 = port_->QueryDecoding(Request(Vp8Video()));
  ASSERT_TRUE(vp8.ok());
  EXPECT_TRUE(vp8->supported);
  EXPECT_TRUE(vp8->smooth);
  EXPECT_EQ(vp8->preferred_output_mode, OutputMode::kTexture);
  EXPECT_FALSE(vp8->accepts_fragments);
}

TEST_F(WebCodecsPortTest, AnUnprobedCodecIsSupportedButNotSmooth) {
  frame_output_->SetSupport(StreamType::kVideo, "vp8", CodecSupport::kUnknown);
  const auto vp8 = port_->QueryDecoding(Request(Vp8Video()));
  ASSERT_TRUE(vp8.ok());
  EXPECT_TRUE(vp8->supported);
  EXPECT_FALSE(vp8->smooth);
}

TEST_F(WebCodecsPortTest, TheCanvasCannotPlayProtectedOrHighDynamicRangeMedia) {
  frame_output_->SetSupport(StreamType::kVideo, "vp8",
                            CodecSupport::kSupported);
  CapabilityRequest keyed = Request(Vp8Video());
  keyed.key_system = "com.widevine.alpha";
  EXPECT_FALSE(port_->QueryDecoding(keyed)->supported);
  CapabilityRequest encrypted = Request(Vp8Video());
  encrypted.encryption_scheme = EncryptionScheme::kCenc;
  EXPECT_FALSE(port_->QueryDecoding(encrypted)->supported);
  CapabilityRequest named = Request(Vp8Video());
  named.hdr_format = "hdr10";
  EXPECT_FALSE(port_->QueryDecoding(named)->supported);
  StreamConfig hdr = Vp8Video();
  std::get<VideoInfo>(hdr.info.format).color.transfer = 16;
  EXPECT_FALSE(port_->QueryDecoding(Request(hdr))->supported);
  StreamConfig text = Vp8Video();
  text.info.format = TextInfo{};
  EXPECT_FALSE(port_->QueryDecoding(Request(text))->supported);
}

TEST_F(WebCodecsPortTest, WithoutAFrameOutputWebCodecsCodecsAreUnsupported) {
  Build(false);
  EXPECT_FALSE(port_->QueryDecoding(Request(Vp8Video()))->supported);
  EXPECT_THAT(*port_->GetDecoderCandidates(StreamType::kVideo), IsEmpty());
  EXPECT_EQ(port_->CreateDecoder({}, Vp8Video(), 1, nullptr).status().code(),
            absl::StatusCode::kUnimplemented);
  EXPECT_EQ(port_->CreateVideoSink(OutputMode::kTexture).status().code(),
            absl::StatusCode::kUnimplemented);
  EXPECT_EQ(port_->CreateAudioSink().status().code(),
            absl::StatusCode::kUnimplemented);
}

TEST_F(WebCodecsPortTest, OffersTheWebCodecsDecoderCandidates) {
  const auto video = port_->GetDecoderCandidates(StreamType::kVideo);
  ASSERT_TRUE(video.ok());
  ASSERT_EQ(video->size(), 1U);
  EXPECT_EQ((*video)[0].name, "webcodecs");
  const auto audio = port_->GetDecoderCandidates(StreamType::kAudio);
  ASSERT_TRUE(audio.ok());
  EXPECT_EQ(audio->size(), 1U);
  EXPECT_THAT(*port_->GetDecoderCandidates(StreamType::kText), IsEmpty());
}

TEST_F(WebCodecsPortTest, SinksBelongToAWebCodecsPlayer) {
  EXPECT_EQ(port_->CreateVideoSink(OutputMode::kPunchOut).status().code(),
            absl::StatusCode::kUnimplemented);
  EXPECT_EQ(port_->CreateVideoSink(OutputMode::kTexture).status().code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(port_->CreateAudioSink().status().code(),
            absl::StatusCode::kFailedPrecondition);
}

TEST_F(WebCodecsPortTest, ChangeTypeFollowsTheCurrentPlayersPath) {
  frame_output_->SetSupport(StreamType::kVideo, "vp09.00.10.08",
                            CodecSupport::kSupported);
  StreamConfig vp9 = Vp8Video();
  vp9.info.codec = CodecId::kVp9;
  vp9.info.codec_string = "vp09.00.10.08";
  source_.unsupported_types.insert("video/mp4; codecs=\"vp09.00.10.08\"");
  StreamConfig av1 = Vp8Video();
  av1.info.codec = CodecId::kAv1;
  av1.info.codec_string = "av01.0.08M.08";
  EXPECT_FALSE(*port_->CanChangeType(Vp8Video(), Vp8Video()));
  {
    auto player = CreatePlayer({Vp8Video(), VorbisAudio()});
    ASSERT_TRUE(player.ok()) << player.status();
    EXPECT_TRUE(*port_->CanChangeType(Vp8Video(), vp9));
    EXPECT_FALSE(*port_->CanChangeType(Vp8Video(), av1));
    EXPECT_FALSE(*port_->CanChangeType(Vp8Video(), VorbisAudio()));
  }
  EXPECT_FALSE(*port_->CanChangeType(Vp8Video(), vp9));
  EXPECT_TRUE(*port_->CanChangeType(H264Video(), H264Video()));
}

TEST_F(WebCodecsPortTest, AllowsOnePlayerUntilItIsDestroyed) {
  auto first = CreatePlayer({Vp8Video(), VorbisAudio()});
  ASSERT_TRUE(first.ok()) << first.status();
  EXPECT_EQ(CreatePlayer({Vp8Video(), VorbisAudio()}).status().code(),
            absl::StatusCode::kResourceExhausted);
  Run([&] { first->reset(); });
  EXPECT_TRUE(frame_output_->Canvases()[0]->stopped);
  EXPECT_TRUE(CreatePlayer({Vp8Video(), VorbisAudio()}).ok());
}

TEST_F(WebCodecsPortTest, ADecoderRefusedAtCreationDoesNotHoldTheElement) {
  frame_output_->SetSupport(StreamType::kVideo, "vp8",
                            CodecSupport::kSupported);
  StreamConfig broken = VorbisAudio();
  broken.info.codec_config = SharedBytes();
  auto failed = CreatePlayer({Vp8Video(), broken});
  EXPECT_FALSE(failed.ok());
  EXPECT_TRUE(CreatePlayer({Vp8Video(), VorbisAudio()}).ok());
}

TEST_F(WebCodecsPortTest, ResumesAudioWhenTheRateFirstTurnsPositive) {
  auto player = CreatePlayer({Vp8Video(), VorbisAudio()});
  ASSERT_TRUE(player.ok()) << player.status();
  const auto audio = frame_output_->Audio()[0];
  EXPECT_EQ(audio->resumes, 0U);
  Run([&] { EXPECT_TRUE((*player)->SetPlaybackRate(0.0).ok()); });
  EXPECT_EQ(audio->resumes, 0U);
  EXPECT_TRUE(audio->paused);
  Run([&] { EXPECT_TRUE((*player)->SetPlaybackRate(1.0).ok()); });
  EXPECT_EQ(audio->resumes, 1U);
  EXPECT_EQ(audio->state, AudioOutputState::kRunning);
  EXPECT_FALSE(audio->paused);
  Run([&] { EXPECT_TRUE((*player)->SetPlaybackRate(2.0).ok()); });
  EXPECT_EQ(audio->resumes, 1U);
}

TEST_F(WebCodecsPortTest, ReportsARefusedAudioStartWithTheCurrentTicket) {
  auto player = CreatePlayer({Vp8Video(), VorbisAudio()});
  ASSERT_TRUE(player.ok()) << player.status();
  const auto audio = frame_output_->Audio()[0];
  audio->allow_resume = false;
  Run([&] { EXPECT_TRUE((*player)->SetPlaybackRate(1.0).ok()); });
  EXPECT_EQ(audio->state, AudioOutputState::kNotAllowed);
  audio->sink->OnStateChanged(AudioOutputState::kNotAllowed, "");
  Run([&] {
    EXPECT_TRUE((*player)->Seek(kTicket + 4, MediaTime::Zero()).ok());
  });
  audio->sink->OnStateChanged(AudioOutputState::kNotAllowed, "needs a gesture");
  std::vector<std::pair<SeekTicket, PortError>> refusals;
  for (const PlayerEvent& event : recorder_->events) {
    if (const auto* error = std::get_if<PortError>(&event.detail)) {
      refusals.emplace_back(event.ticket, *error);
    }
  }
  ASSERT_EQ(refusals.size(), 2U);
  EXPECT_EQ(refusals[0].first, kTicket);
  EXPECT_EQ(refusals[1].first, kTicket + 4);
  for (const auto& [ticket, error] : refusals) {
    EXPECT_EQ(error.status.code(), absl::StatusCode::kPermissionDenied);
    EXPECT_EQ(error.category, PortErrorCategory::kPlatform);
    EXPECT_EQ(error.recovery, RecoveryHint::kTransient);
  }
  audio->allow_resume = true;
  Run([&] { EXPECT_TRUE((*player)->SetPlaybackRate(1.0).ok()); });
  EXPECT_EQ(audio->state, AudioOutputState::kRunning);
  EXPECT_EQ(audio->resumes, 2U);
}

TEST_F(WebCodecsPortTest, ASeekAndAFlushDiscardTheWorkletQueue) {
  auto player = CreatePlayer({Vp8Video(), VorbisAudio()});
  ASSERT_TRUE(player.ok()) << player.status();
  const auto audio = frame_output_->Audio()[0];
  EXPECT_EQ(audio->epoch, 0U);
  Run([&] {
    EXPECT_TRUE((*player)->Seek(kTicket + 1, MediaTime::Zero()).ok());
  });
  EXPECT_EQ(audio->epoch, 1U);
  Run([&] { EXPECT_TRUE((*player)->Flush(kTicket + 2).ok()); });
  EXPECT_EQ(audio->epoch, 2U);
}

TEST_F(WebCodecsPortTest, PlaysTimedFramesAndAudioThroughEndOfStream) {
  auto player = CreatePlayer({Vp8Video(), VorbisAudio()});
  ASSERT_TRUE(player.ok()) << player.status();
  const auto video_codec = Codec(StreamType::kVideo);
  const auto audio_codec = Codec(StreamType::kAudio);
  const auto canvas = frame_output_->Canvases().front();
  const auto audio = frame_output_->Audio().front();
  Run([&] {
    video_codec->sink->OnConfigured(video_codec->configuration);
    audio_codec->sink->OnConfigured(audio_codec->configuration);
    EXPECT_TRUE((*player)->SetPlaybackRate(1.0).ok());
  });

  constexpr int kPacketCount = 16;
  const std::vector<float> pcm(static_cast<size_t>(kAudioPacketFrames) * 2,
                               0.25F);
  for (int i = 0; i < kPacketCount; ++i) {
    const int64_t timestamp = i * kPacketMicros;
    const auto packet = Packet(kAudioTrack, timestamp);
    Run([&] {
      ASSERT_TRUE(
          (*player)
              ->WriteSamples(kTicket, kAudioTrack, std::span(&packet, 1))
              .ok());
    });
    Run([&] {
      audio_codec->sink->OnAudioData({
          .configuration = audio_codec->configuration,
          .timestamp_us = timestamp,
          .frame_count = kAudioPacketFrames,
          .sample_rate = kSampleRate,
          .channel_count = 2,
          .planes = pcm,
      });
      audio_codec->decode_queue_size = 0;
      audio_codec->sink->OnDequeue(audio_codec->configuration, 0);
    });
  }
  Run([&] { EXPECT_TRUE((*player)->EndOfStream(kTicket, kAudioTrack).ok()); });
  Run([&] { audio_codec->sink->OnFlushed(audio_codec->configuration); });

  std::vector<uint32_t> frames;
  const auto decode_video = [&](int index) {
    const int64_t timestamp = index * kPacketMicros;
    const auto packet = Packet(kVideoTrack, timestamp);
    const uint32_t frame = frame_output_->AddFrame();
    frames.push_back(frame);
    Run([&] {
      ASSERT_TRUE(
          (*player)
              ->WriteSamples(kTicket, kVideoTrack, std::span(&packet, 1))
              .ok());
    });
    Run([&] {
      video_codec->sink->OnVideoFrame({
          .configuration = video_codec->configuration,
          .frame = frame,
          .timestamp_us = timestamp,
          .duration_us = kPacketMicros,
          .coded_width = 640,
          .coded_height = 360,
          .display_width = 640,
          .display_height = 360,
      });
      video_codec->decode_queue_size = 0;
      video_codec->sink->OnDequeue(video_codec->configuration, 0);
    });
    EXPECT_LE(frame_output_->OpenFrames(), kOpenFrameBound);
  };

  constexpr int kVideoQueue = 6;
  for (int i = 0; i < kVideoQueue; ++i) {
    decode_video(i);
  }
  EXPECT_EQ(frame_output_->OpenFrames(), kVideoQueue);

  const auto tick = [&] {
    Run([&] {
      canvas->sink->OnTick({.timestamp_ms = absl::ToDoubleMilliseconds(clock_),
                            .interval_ms = 0});
    });
  };
  const auto demand_audio = [&] {
    audio->context_time_s = absl::ToDoubleSeconds(clock_);
    Run([&] {
      audio->sink->OnDemand({.epoch = 0,
                             .frames_wanted = kAudioPacketFrames,
                             .frames_queued = 0,
                             .context_time_s = audio->context_time_s,
                             .base_latency_s = 0,
                             .output_latency_s = 0});
    });
  };
  for (int i = 0; i < kPacketCount; ++i) {
    tick();
    ASSERT_EQ(canvas->draws.size(), static_cast<size_t>(i + 1));
    EXPECT_EQ(canvas->draws.back().frame, frames[i]);
    tick();
    EXPECT_EQ(canvas->draws.size(), static_cast<size_t>(i + 1));
    demand_audio();
    ASSERT_EQ(audio->writes.size(), static_cast<size_t>(i + 1));
    const auto& written = audio->writes.back().second;
    ASSERT_EQ(written.size(), pcm.size());
    EXPECT_FLOAT_EQ(written.back(), pcm.back());
    if (i + 1 == kPacketCount) {
      audio->has_pending_frames = true;
    }
    clock_ += absl::Microseconds(kPacketMicros);
    environment_.FastForwardBy(absl::Microseconds(kPacketMicros));
    if (i + kVideoQueue < kPacketCount) {
      decode_video(i + kVideoQueue);
    }
    if (i + kVideoQueue == kPacketCount) {
      Run([&] {
        EXPECT_TRUE((*player)->EndOfStream(kTicket, kVideoTrack).ok());
      });
      Run([&] { video_codec->sink->OnFlushed(video_codec->configuration); });
    }
  }

  demand_audio();
  const auto drain_time = absl::Microseconds(2 * kPacketMicros);
  clock_ += drain_time;
  environment_.FastForwardBy(drain_time);
  EXPECT_FALSE(recorder_->Ended());
  Run([&] { EXPECT_TRUE((*player)->SetPlaybackRate(0.0).ok()); });
  EXPECT_TRUE(audio->paused);
  EXPECT_TRUE(audio->has_pending_frames);
  EXPECT_FALSE(recorder_->Ended());
  Run([&] { EXPECT_TRUE((*player)->SetPlaybackRate(1.0).ok()); });
  EXPECT_FALSE(audio->paused);
  EXPECT_FALSE(recorder_->Ended());
  audio->has_pending_frames = false;
  clock_ += drain_time;
  environment_.FastForwardBy(drain_time);
  Run([&] {
    const auto snapshot = (*player)->GetSnapshot();
    ASSERT_TRUE(snapshot.ok()) << snapshot.status();
    EXPECT_TRUE(recorder_->Ended())
        << snapshot->media_time.InMicroseconds() << " audio writes "
        << audio->writes.size() << " audio flushes " << audio_codec->flushes
        << " video flushes " << video_codec->flushes;
  });
  EXPECT_THAT(recorder_->Errors(), IsEmpty());
  Run([&] { player->reset(); });
  EXPECT_EQ(frame_output_->OpenFrames(), 0U);
  for (const auto frame : frames) {
    EXPECT_EQ(frame_output_->CloseCount(frame), 1U);
  }
}

TEST_F(WebCodecsPortTest, DestroyingThePlayerClosesEveryDriver) {
  auto player = CreatePlayer({Vp8Video(), VorbisAudio()});
  ASSERT_TRUE(player.ok()) << player.status();
  Run([&] { player->reset(); });
  EXPECT_TRUE(Codec(StreamType::kVideo)->closed);
  EXPECT_TRUE(Codec(StreamType::kAudio)->closed);
  EXPECT_TRUE(frame_output_->Canvases()[0]->stopped);
  EXPECT_EQ(frame_output_->Audio()[0]->state, AudioOutputState::kClosed);
  EXPECT_EQ(frame_output_->OpenFrames(), 0U);
}

}
}
