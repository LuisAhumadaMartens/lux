#include "penumbra/web/webcodecs/webcodecs_decoder.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "fake_frame_output.h"
#include "gtest/gtest.h"
#include "penumbra/interface/callback_dispatcher.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/decoder_types.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/encryption_info.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/reference_player/decoder_selection.h"
#include "penumbra/web/webcodecs/frame_output.h"

namespace penumbra::web {
namespace {

constexpr uint32_t kVideoTrack = 1;
constexpr uint32_t kAudioTrack = 2;
constexpr SeekTicket kFirstTicket = 1;

class RecordingCallbacks final : public DecoderCallbacks {
 public:
  absl::Status OnDecoded(DecoderEvent event) override {
    EXPECT_TRUE(CallbackScope::IsActive());
    events.push_back(std::move(event));
    return result;
  }

  template <typename T>
  [[nodiscard]] std::vector<const T*> Of() const {
    std::vector<const T*> matches;
    for (const DecoderEvent& event : events) {
      if (const auto* value = std::get_if<T>(&event.detail)) {
        matches.push_back(value);
      }
    }
    return matches;
  }

  [[nodiscard]] size_t Grants() const { return Of<NeedsData>().size(); }

  [[nodiscard]] size_t LastGrant() const {
    const auto grants = Of<NeedsData>();
    return grants.empty() ? 0 : grants.back()->max_samples;
  }

  std::vector<DecoderEvent> events;
  absl::Status result;
};

StreamInfo VideoStream() {
  StreamInfo info;
  info.track_id = kVideoTrack;
  info.codec = CodecId::kH264;
  info.codec_string = "avc1.640028";
  info.codec_config =
      SharedBytes::Adopt({1, 0x64, 0x00, 0x28, 0xFF, 0xE1, 0, 0});
  info.nal_unit_framing = NalUnitFraming::kLengthPrefixed;
  info.nal_length_size = 4;
  VideoInfo video;
  video.coded_width = 1280;
  video.coded_height = 720;
  video.display_width = 1280;
  video.display_height = 720;
  video.color.primaries = 1;
  video.color.transfer = 1;
  video.color.matrix = 1;
  info.format = video;
  return info;
}

StreamInfo AudioStream() {
  StreamInfo info;
  info.track_id = kAudioTrack;
  info.codec = CodecId::kAac;
  info.codec_string = "mp4a.40.2";
  info.codec_config = SharedBytes::Adopt({0x12, 0x10});
  info.aac_framing = AacFraming::kRaw;
  AudioInfo audio;
  audio.sample_rate = 48000;
  audio.channel_count = 2;
  audio.channel_mask = 0x3;
  info.format = audio;
  return info;
}

EncodedSample Sample(uint32_t track, int64_t micros, bool key,
                     int64_t duration_micros = 33000) {
  EncodedSample sample;
  sample.track_id = track;
  sample.data = SharedBytes::Adopt({1, 2, 3, 4});
  sample.pts = {.value = micros, .time_base = kMicrosecondTimeBase};
  sample.dts = sample.pts;
  sample.duration = {.value = duration_micros,
                     .time_base = kMicrosecondTimeBase};
  sample.key_frame = key;
  return sample;
}

StreamConfig ConfigOf(StreamInfo info) {
  StreamConfig config;
  config.info = std::move(info);
  return config;
}

DecoderCandidate Candidate(std::string name = "webcodecs") {
  DecoderCandidate candidate;
  candidate.name = std::move(name);
  return candidate;
}

struct Harness {
  std::shared_ptr<test::FakeFrameOutput> output =
      std::make_shared<test::FakeFrameOutput>();
  std::shared_ptr<RecordingCallbacks> callbacks =
      std::make_shared<RecordingCallbacks>();
  std::unique_ptr<Decoder> decoder;
  std::shared_ptr<test::FakeCodecState> codec;
  StreamInfo info;

  explicit Harness(StreamInfo stream = VideoStream(),
                   std::string candidate = "webcodecs")
      : info(std::move(stream)) {
    output->SetSupport(info.type(), "avc1.640028", CodecSupport::kSupported);
    output->SetSupport(info.type(), "mp4a.40.2", CodecSupport::kSupported);
    output->SetSupport(info.type(), "opus", CodecSupport::kSupported);
    auto created =
        CreateWebCodecsDecoder(output, Candidate(std::move(candidate)),
                               ConfigOf(info), kFirstTicket, callbacks);
    EXPECT_TRUE(created.ok()) << created.status();
    if (created.ok()) {
      decoder = *std::move(created);
      codec = output->Codecs().back();
    }
  }

  [[nodiscard]] uint64_t Configuration() const { return codec->configuration; }

  void Configured() const { codec->sink->OnConfigured(Configuration()); }

  void Dequeue(size_t queue_size) const {
    codec->decode_queue_size = queue_size;
    codec->sink->OnDequeue(Configuration(), queue_size);
  }

  void Output(int64_t micros, std::optional<int64_t> duration = 33000) const {
    VideoFrameOutput frame;
    frame.configuration = Configuration();
    frame.frame = output->AddFrame();
    frame.timestamp_us = micros;
    frame.duration_us = duration;
    frame.coded_width = 1280;
    frame.coded_height = 720;
    frame.display_width = 1280;
    frame.display_height = 720;
    codec->sink->OnVideoFrame(frame);
  }

  absl::Status Write(std::vector<EncodedSample> samples,
                     SeekTicket ticket = kFirstTicket) const {
    return decoder->WriteSamples(ticket, samples);
  }
};

TEST(GetWebCodecsCandidatesTest, AutoOffersOneCandidateWithNoPreference) {
  const auto video = GetWebCodecsCandidates(StreamType::kVideo, {});
  ASSERT_EQ(video.size(), 1U);
  EXPECT_EQ(video[0].name, "webcodecs");
  EXPECT_EQ(video[0].kind, DecoderKind::kPlatformSoftware);
  EXPECT_EQ(video[0].output, DecoderOutput::kGpuSurface);
  EXPECT_FALSE(video[0].secure);
  EXPECT_EQ(video[0].max_width, 0);
  EXPECT_EQ(video[0].max_height, 0);
  EXPECT_EQ(video[0].codecs,
            (std::vector<CodecId>{CodecId::kH264, CodecId::kHevc, CodecId::kVp8,
                                  CodecId::kVp9, CodecId::kAv1}));
}

TEST(GetWebCodecsCandidatesTest, AlwaysOffersHardwareThenSoftware) {
  DecoderSettings settings;
  settings.prefer_hardware = HardwarePreference::kAlways;
  const auto video = GetWebCodecsCandidates(StreamType::kVideo, settings);
  ASSERT_EQ(video.size(), 2U);
  EXPECT_EQ(video[0].name, "webcodecs-hardware");
  EXPECT_EQ(video[0].kind, DecoderKind::kHardware);
  EXPECT_EQ(video[0].output, DecoderOutput::kGpuSurface);
  EXPECT_EQ(video[1].name, "webcodecs-software");
  EXPECT_EQ(video[1].kind, DecoderKind::kPlatformSoftware);
}

TEST(GetWebCodecsCandidatesTest, NeverOffersOnlySoftware) {
  DecoderSettings settings;
  settings.prefer_hardware = HardwarePreference::kNever;
  const auto video = GetWebCodecsCandidates(StreamType::kVideo, settings);
  ASSERT_EQ(video.size(), 1U);
  EXPECT_EQ(video[0].name, "webcodecs-software");
  EXPECT_EQ(video[0].kind, DecoderKind::kPlatformSoftware);
}

TEST(GetWebCodecsCandidatesTest, AudioHasOneCandidateWhateverTheSetting) {
  for (const HardwarePreference preference :
       {HardwarePreference::kAuto, HardwarePreference::kAlways,
        HardwarePreference::kNever}) {
    DecoderSettings settings;
    settings.prefer_hardware = preference;
    const auto audio = GetWebCodecsCandidates(StreamType::kAudio, settings);
    ASSERT_EQ(audio.size(), 1U);
    EXPECT_EQ(audio[0].name, "webcodecs");
    EXPECT_EQ(audio[0].output, DecoderOutput::kCpuBuffer);
    EXPECT_EQ(audio[0].codecs,
              (std::vector<CodecId>{CodecId::kAac, CodecId::kMp3,
                                    CodecId::kOpus, CodecId::kVorbis,
                                    CodecId::kFlac, CodecId::kUnknown}));
  }
}

TEST(GetWebCodecsCandidatesTest, TheSelectedAudioFactoryChecksUnknownFormats) {
  const auto output = std::make_shared<test::FakeFrameOutput>();
  output->SetSupport(StreamType::kAudio, "pcm-s16", CodecSupport::kSupported);
  const auto callbacks = std::make_shared<RecordingCallbacks>();
  SelectionRequest request;
  request.stream = ConfigOf(AudioStream());
  request.stream.info.codec = CodecId::kUnknown;
  request.stream.info.codec_string = "pcm-s16";
  auto selected = SelectDecoderCandidates(
      GetWebCodecsCandidates(StreamType::kAudio, {}), request);
  ASSERT_EQ(selected.size(), 1U);
  EXPECT_TRUE(CreateWebCodecsDecoder(output, selected.front(), request.stream,
                                     kFirstTicket, callbacks)
                  .ok());
  request.stream.info.codec_string = "unknown-audio";
  EXPECT_EQ(CreateWebCodecsDecoder(output, selected.front(), request.stream,
                                   kFirstTicket, callbacks)
                .status()
                .code(),
            absl::StatusCode::kUnimplemented);
}

TEST(GetWebCodecsCandidatesTest, TextHasNoCandidate) {
  EXPECT_TRUE(GetWebCodecsCandidates(StreamType::kText, {}).empty());
}

TEST(CreateWebCodecsDecoderTest, ConfiguresTheDriverFromTheStream) {
  const Harness harness;
  ASSERT_NE(harness.codec, nullptr);
  EXPECT_EQ(harness.codec->type, StreamType::kVideo);
  ASSERT_EQ(harness.codec->configurations.size(), 1U);
  const CodecConfiguration& configuration = harness.codec->configurations[0];
  EXPECT_EQ(configuration.codec, "avc1.640028");
  EXPECT_EQ(configuration.description,
            (std::vector<uint8_t>{1, 0x64, 0x00, 0x28, 0xFF, 0xE1, 0, 0}));
  EXPECT_EQ(configuration.coded_width, 1280);
  EXPECT_EQ(configuration.coded_height, 720);
  EXPECT_EQ(configuration.hardware_acceleration,
            HardwareAcceleration::kNoPreference);
  EXPECT_TRUE(harness.callbacks->events.empty());
}

TEST(CreateWebCodecsDecoderTest, TheCandidateSetsTheHardwareAcceleration) {
  const Harness hardware(VideoStream(), "webcodecs-hardware");
  EXPECT_EQ(hardware.codec->configurations[0].hardware_acceleration,
            HardwareAcceleration::kPreferHardware);
  const Harness software(VideoStream(), "webcodecs-software");
  EXPECT_EQ(software.codec->configurations[0].hardware_acceleration,
            HardwareAcceleration::kPreferSoftware);
}

TEST(CreateWebCodecsDecoderTest, AudioIgnoresTheHardwareAcceleration) {
  const Harness harness(AudioStream(), "webcodecs-hardware");
  ASSERT_NE(harness.codec, nullptr);
  EXPECT_EQ(harness.codec->type, StreamType::kAudio);
  const CodecConfiguration& configuration = harness.codec->configurations[0];
  EXPECT_EQ(configuration.codec, "mp4a.40.2");
  EXPECT_EQ(configuration.sample_rate, 48000);
  EXPECT_EQ(configuration.channel_count, 2);
  EXPECT_EQ(configuration.hardware_acceleration,
            HardwareAcceleration::kNoPreference);
}

TEST(CreateWebCodecsDecoderTest, RefusesACodecTheBrowserReportsUnsupported) {
  auto output = std::make_shared<test::FakeFrameOutput>();
  output->SetSupport(StreamType::kVideo, "avc1.640028",
                     CodecSupport::kUnsupported);
  auto created = CreateWebCodecsDecoder(output, Candidate(),
                                        ConfigOf(VideoStream()), kFirstTicket,
                                        std::make_shared<RecordingCallbacks>());
  EXPECT_EQ(created.status().code(), absl::StatusCode::kUnimplemented);
  EXPECT_TRUE(output->Codecs().empty());
}

TEST(CreateWebCodecsDecoderTest, ProbesACodecWhoseSupportIsUnknown) {
  auto output = std::make_shared<test::FakeFrameOutput>();
  output->SetSupport(StreamType::kVideo, "avc1.640028", CodecSupport::kUnknown);
  auto created = CreateWebCodecsDecoder(output, Candidate(),
                                        ConfigOf(VideoStream()), kFirstTicket,
                                        std::make_shared<RecordingCallbacks>());
  EXPECT_TRUE(created.ok());
  EXPECT_EQ(output->Codecs().size(), 1U);
}

TEST(CreateWebCodecsDecoderTest, RefusesInvalidArguments) {
  auto output = std::make_shared<test::FakeFrameOutput>();
  output->SetSupport(StreamType::kVideo, "avc1.640028",
                     CodecSupport::kSupported);
  auto callbacks = std::make_shared<RecordingCallbacks>();
  const auto create = [&](std::shared_ptr<FrameOutput> frame_output,
                          const std::string& name, const StreamConfig& config,
                          SeekTicket ticket,
                          std::shared_ptr<DecoderCallbacks> receiver) {
    return CreateWebCodecsDecoder(std::move(frame_output), Candidate(name),
                                  config, ticket, std::move(receiver))
        .status()
        .code();
  };
  const StreamConfig config = ConfigOf(VideoStream());
  EXPECT_EQ(create(nullptr, "webcodecs", config, 1, callbacks),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(create(output, "webcodecs", config, 1, nullptr),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(create(output, "webcodecs", config, 0, callbacks),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(create(output, "ffmpeg", config, 1, callbacks),
            absl::StatusCode::kInvalidArgument);
  StreamConfig text;
  text.info.format = TextInfo{};
  EXPECT_EQ(create(output, "webcodecs", text, 1, callbacks),
            absl::StatusCode::kInvalidArgument);
  StreamConfig encrypted = config;
  encrypted.encryption_scheme = EncryptionScheme::kCbcs;
  EXPECT_EQ(create(output, "webcodecs", encrypted, 1, callbacks),
            absl::StatusCode::kUnimplemented);
  StreamConfig unknown_codec = config;
  unknown_codec.info.codec = CodecId::kTheora;
  EXPECT_EQ(create(output, "webcodecs", unknown_codec, 1, callbacks),
            absl::StatusCode::kUnimplemented);
  EXPECT_TRUE(output->Codecs().empty());
}

TEST(WebCodecsDecoderTest, GrantsOnceTheProbeSucceeds) {
  const Harness harness;
  EXPECT_EQ(harness.callbacks->Grants(), 0U);
  harness.Configured();
  ASSERT_EQ(harness.callbacks->Grants(), 1U);
  const auto grants = harness.callbacks->Of<NeedsData>();
  EXPECT_EQ(grants[0]->track_id, kVideoTrack);
  EXPECT_EQ(grants[0]->max_samples, kMaxChunksInFlight);
  EXPECT_EQ(harness.callbacks->events[0].ticket, kFirstTicket);
}

TEST(WebCodecsDecoderTest, IgnoresAProbeAnswerForAnotherConfiguration) {
  const Harness harness;
  harness.codec->sink->OnConfigured(harness.Configuration() + 1);
  EXPECT_EQ(harness.callbacks->Grants(), 0U);
}

TEST(WebCodecsDecoderTest, WritesEachSampleAsAChunkWithWholeMicroseconds) {
  const Harness harness;
  harness.Configured();
  EncodedSample sample = Sample(kVideoTrack, 0, true);
  sample.pts = {.value = 1001, .time_base = Rational::Of(1, 30000)};
  sample.duration = {.value = 1001, .time_base = Rational::Of(1, 30000)};
  ASSERT_TRUE(harness.Write({sample}).ok());
  ASSERT_EQ(harness.codec->chunks.size(), 1U);
  const test::FakeChunk& chunk = harness.codec->chunks[0];
  EXPECT_EQ(chunk.timestamp_us, 33367);
  EXPECT_EQ(chunk.duration_us, std::optional<int64_t>(33367));
  EXPECT_TRUE(chunk.key);
  EXPECT_EQ(chunk.data, (std::vector<uint8_t>{1, 2, 3, 4}));
  EXPECT_EQ(chunk.configuration, harness.Configuration());
}

TEST(WebCodecsDecoderTest, UsesTheDecodeTimestampWhenThereIsNoPresentation) {
  const Harness harness;
  harness.Configured();
  EncodedSample sample = Sample(kVideoTrack, 5000, true);
  sample.pts = {};
  ASSERT_TRUE(harness.Write({sample}).ok());
  EXPECT_EQ(harness.codec->chunks[0].timestamp_us, 5000);
  EncodedSample unknown = Sample(kVideoTrack, 0, true);
  unknown.pts = {};
  unknown.dts = {};
  harness.Dequeue(0);
  EXPECT_EQ(harness.Write({unknown}).code(),
            absl::StatusCode::kInvalidArgument);
}

TEST(WebCodecsDecoderTest, LeavesTheDurationOutWhenTheSampleHasNone) {
  const Harness harness;
  harness.Configured();
  EncodedSample sample = Sample(kVideoTrack, 0, true);
  sample.duration = {};
  ASSERT_TRUE(harness.Write({sample}).ok());
  EXPECT_EQ(harness.codec->chunks[0].duration_us, std::nullopt);
}

TEST(WebCodecsDecoderTest, GrantsNeverLetMoreThanFourChunksBeInFlight) {
  const Harness harness;
  harness.Configured();
  size_t written = 0;
  size_t max_in_flight = 0;
  constexpr std::array<size_t, 6> kDequeues = {1, 3, 2, 4, 1, 2};
  for (size_t round = 0; round < 24; ++round) {
    const size_t grant = harness.callbacks->LastGrant();
    ASSERT_GT(grant, 0U);
    ASSERT_LE(harness.codec->decode_queue_size + grant, kMaxChunksInFlight);
    std::vector<EncodedSample> samples;
    samples.reserve(grant);
    for (size_t index = 0; index < grant; ++index) {
      samples.push_back(Sample(kVideoTrack,
                               static_cast<int64_t>(written + index) * 1000,
                               written + index == 0));
    }
    const size_t grants_before = harness.callbacks->Grants();
    ASSERT_TRUE(harness.Write(samples).ok());
    written += grant;
    max_in_flight = std::max(max_in_flight, harness.codec->decode_queue_size);
    if (harness.codec->decode_queue_size >= kMaxChunksInFlight) {
      EXPECT_EQ(harness.callbacks->Grants(), grants_before);
    }
    const size_t drained = std::min(kDequeues.at(round % kDequeues.size()),
                                    harness.codec->decode_queue_size);
    harness.Dequeue(harness.codec->decode_queue_size - drained);
    EXPECT_GT(harness.callbacks->Grants(), grants_before);
  }
  EXPECT_EQ(max_in_flight, kMaxChunksInFlight);
  EXPECT_EQ(harness.codec->chunks.size(), written);
}

TEST(WebCodecsDecoderTest, GrantsOnlyWhatTheQueueHasRoomFor) {
  const Harness harness;
  harness.Configured();
  ASSERT_TRUE(harness
                  .Write({Sample(kVideoTrack, 0, true),
                          Sample(kVideoTrack, 1000, false),
                          Sample(kVideoTrack, 2000, false),
                          Sample(kVideoTrack, 3000, false)})
                  .ok());
  EXPECT_EQ(harness.callbacks->Grants(), 1U);
  harness.Dequeue(3);
  ASSERT_EQ(harness.callbacks->Grants(), 2U);
  EXPECT_EQ(harness.callbacks->LastGrant(), 1U);
  harness.Dequeue(1);
  EXPECT_EQ(harness.callbacks->Grants(), 2U);
  ASSERT_TRUE(harness.Write({Sample(kVideoTrack, 4000, false)}).ok());
  EXPECT_EQ(harness.callbacks->Grants(), 3U);
  EXPECT_EQ(harness.callbacks->LastGrant(), 2U);
}

TEST(WebCodecsDecoderTest, DoesNotGrantAgainWhileAGrantIsOutstanding) {
  const Harness harness;
  harness.Configured();
  harness.Dequeue(0);
  harness.Dequeue(0);
  EXPECT_EQ(harness.callbacks->Grants(), 1U);
}

TEST(WebCodecsDecoderTest, IgnoresADequeueForAnotherConfiguration) {
  const Harness harness;
  harness.Configured();
  ASSERT_TRUE(harness
                  .Write({Sample(kVideoTrack, 0, true),
                          Sample(kVideoTrack, 1000, false),
                          Sample(kVideoTrack, 2000, false),
                          Sample(kVideoTrack, 3000, false)})
                  .ok());
  harness.codec->decode_queue_size = 0;
  harness.codec->sink->OnDequeue(harness.Configuration() + 1, 0);
  EXPECT_EQ(harness.callbacks->Grants(), 1U);
  harness.codec->sink->OnDequeue(harness.Configuration(), 0);
  EXPECT_EQ(harness.callbacks->Grants(), 2U);
}

TEST(WebCodecsDecoderTest, RejectsAWriteThatExceedsTheGrant) {
  const Harness harness;
  harness.Configured();
  std::vector<EncodedSample> samples;
  samples.reserve(5);
  for (int64_t index = 0; index < 5; ++index) {
    samples.push_back(Sample(kVideoTrack, index * 1000, index == 0));
  }
  EXPECT_EQ(harness.Write(samples).code(), absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(harness.Write({}).code(), absl::StatusCode::kInvalidArgument);
  EXPECT_TRUE(harness.codec->chunks.empty());
}

TEST(WebCodecsDecoderTest, RejectsAWriteWithoutAGrant) {
  const Harness harness;
  EXPECT_EQ(harness.Write({Sample(kVideoTrack, 0, true)}).code(),
            absl::StatusCode::kFailedPrecondition);
  harness.Configured();
  ASSERT_TRUE(harness
                  .Write({Sample(kVideoTrack, 0, true),
                          Sample(kVideoTrack, 1000, false),
                          Sample(kVideoTrack, 2000, false),
                          Sample(kVideoTrack, 3000, false)})
                  .ok());
  EXPECT_EQ(harness.Write({Sample(kVideoTrack, 4000, false)}).code(),
            absl::StatusCode::kFailedPrecondition);
}

TEST(WebCodecsDecoderTest, RejectsSamplesOfAnotherTrackOrWithoutData) {
  const Harness harness;
  harness.Configured();
  EXPECT_EQ(harness.Write({Sample(kAudioTrack, 0, true)}).code(),
            absl::StatusCode::kInvalidArgument);
  EncodedSample empty = Sample(kVideoTrack, 0, true);
  empty.data = {};
  EXPECT_EQ(harness.Write({empty}).code(), absl::StatusCode::kInvalidArgument);
  EncodedSample encrypted = Sample(kVideoTrack, 0, true);
  encrypted.encryption = EncryptionInfo{};
  EXPECT_EQ(harness.Write({encrypted}).code(),
            absl::StatusCode::kUnimplemented);
  EXPECT_TRUE(harness.codec->chunks.empty());
}

TEST(WebCodecsDecoderTest, IgnoresAStaleWriteAndRejectsAFutureOne) {
  Harness harness;
  harness.Configured();
  ASSERT_TRUE(harness.decoder->Flush(5).ok());
  EXPECT_TRUE(harness.Write({Sample(kVideoTrack, 0, true)}, 3).ok());
  EXPECT_EQ(harness.Write({Sample(kVideoTrack, 0, true)}, 6).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_TRUE(harness.codec->chunks.empty());
}

TEST(WebCodecsDecoderTest, DropsDeltaFramesUntilTheFirstKeyFrame) {
  const Harness harness;
  harness.Configured();
  ASSERT_TRUE(harness
                  .Write({Sample(kVideoTrack, 0, false),
                          Sample(kVideoTrack, 1000, true),
                          Sample(kVideoTrack, 2000, false)})
                  .ok());
  ASSERT_EQ(harness.codec->chunks.size(), 2U);
  EXPECT_TRUE(harness.codec->chunks[0].key);
  EXPECT_EQ(harness.codec->chunks[0].timestamp_us, 1000);
  EXPECT_FALSE(harness.codec->chunks[1].key);
}

TEST(WebCodecsDecoderTest, GrantsAgainWhenEveryWrittenSampleWasDropped) {
  const Harness harness;
  harness.Configured();
  ASSERT_TRUE(harness.Write({Sample(kVideoTrack, 0, false)}).ok());
  EXPECT_TRUE(harness.codec->chunks.empty());
  EXPECT_EQ(harness.callbacks->Grants(), 2U);
  EXPECT_EQ(harness.callbacks->LastGrant(), kMaxChunksInFlight);
}

TEST(WebCodecsDecoderTest, ASeekResetsAndReconfiguresThenWaitsForAKeyFrame) {
  Harness harness;
  harness.Configured();
  ASSERT_TRUE(harness
                  .Write({Sample(kVideoTrack, 0, true),
                          Sample(kVideoTrack, 1000, false)})
                  .ok());
  const size_t grants = harness.callbacks->Grants();

  ASSERT_TRUE(harness.decoder->Flush(2).ok());
  EXPECT_EQ(harness.codec->resets, 1U);
  ASSERT_EQ(harness.codec->configurations.size(), 2U);
  EXPECT_EQ(harness.codec->configurations[1].codec,
            harness.codec->configurations[0].codec);
  EXPECT_EQ(harness.codec->configurations[1].description,
            harness.codec->configurations[0].description);
  EXPECT_EQ(harness.codec->configuration, 2U);
  EXPECT_EQ(harness.callbacks->Grants(), grants);

  harness.Configured();
  ASSERT_EQ(harness.callbacks->Grants(), grants + 1);
  EXPECT_EQ(harness.callbacks->events.back().ticket, 2U);
  const size_t before = harness.codec->chunks.size();
  ASSERT_TRUE(harness
                  .Write({Sample(kVideoTrack, 9000, false),
                          Sample(kVideoTrack, 10000, true),
                          Sample(kVideoTrack, 11000, false)},
                         2)
                  .ok());
  ASSERT_EQ(harness.codec->chunks.size(), before + 2);
  EXPECT_TRUE(harness.codec->chunks[before].key);
  EXPECT_EQ(harness.codec->chunks[before].timestamp_us, 10000);
  EXPECT_EQ(harness.codec->chunks[before].configuration, 2U);
}

TEST(WebCodecsDecoderTest, ASeekRejectsAWriteForTheOldTicket) {
  Harness harness;
  harness.Configured();
  ASSERT_TRUE(harness.decoder->Flush(2).ok());
  harness.Configured();
  const size_t before = harness.codec->chunks.size();
  EXPECT_TRUE(harness.Write({Sample(kVideoTrack, 0, true)}, 1).ok());
  EXPECT_EQ(harness.codec->chunks.size(), before);
}

TEST(WebCodecsDecoderTest, FlushNeedsAnIncreasingTicket) {
  Harness harness;
  harness.Configured();
  EXPECT_EQ(harness.decoder->Flush(kFirstTicket).code(),
            absl::StatusCode::kInvalidArgument);
  EXPECT_EQ(harness.codec->resets, 0U);
}

TEST(WebCodecsDecoderTest, FlushReportsAConfigureFailure) {
  Harness harness;
  harness.Configured();
  harness.codec->closed = true;
  EXPECT_EQ(harness.decoder->Flush(2).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(harness.Write({Sample(kVideoTrack, 0, true)}, 2).code(),
            absl::StatusCode::kFailedPrecondition);
}

TEST(WebCodecsDecoderTest,
     ASeekDropsOutputsOfTheOldConfigurationAndClosesThem) {
  Harness harness;
  harness.Configured();
  ASSERT_TRUE(harness.Write({Sample(kVideoTrack, 0, true)}).ok());
  const uint64_t old_configuration = harness.Configuration();
  ASSERT_TRUE(harness.decoder->Flush(2).ok());
  harness.Configured();

  VideoFrameOutput stale;
  stale.configuration = old_configuration;
  stale.frame = harness.output->AddFrame();
  stale.timestamp_us = 0;
  stale.coded_width = 1280;
  stale.coded_height = 720;
  harness.codec->sink->OnVideoFrame(stale);

  EXPECT_TRUE(harness.callbacks->Of<DecodedVideoFrame>().empty());
  EXPECT_EQ(harness.output->CloseCount(stale.frame), 1U);
  EXPECT_EQ(harness.output->OpenFrames(), 0U);

  harness.Output(10000);
  EXPECT_EQ(harness.callbacks->Of<DecodedVideoFrame>().size(), 1U);
  EXPECT_EQ(harness.output->OpenFrames(), 1U);
}

TEST(WebCodecsDecoderTest, ASeekDropsStaleAudioAndFaultsAndFlushes) {
  Harness harness;
  harness.Configured();
  const uint64_t old_configuration = harness.Configuration();
  ASSERT_TRUE(harness.decoder->Flush(2).ok());
  harness.Configured();
  harness.codec->sink->OnFault(old_configuration, CodecFault::kNotSupported,
                               "old");
  harness.codec->sink->OnFlushed(old_configuration);
  EXPECT_EQ(harness.callbacks->Of<PortError>().size(), 0U);
  EXPECT_EQ(harness.callbacks->Of<StateChanged>().size(), 0U);
  ASSERT_TRUE(harness.Write({Sample(kVideoTrack, 0, true)}, 2).ok());
}

TEST(WebCodecsDecoderTest, EndOfStreamReportsOnlyAfterTheDriverFlushed) {
  Harness harness;
  harness.Configured();
  ASSERT_TRUE(harness.Write({Sample(kVideoTrack, 0, true)}).ok());
  harness.Dequeue(0);

  ASSERT_TRUE(harness.decoder->EndOfStream(kFirstTicket).ok());
  EXPECT_EQ(harness.codec->flushes, 1U);
  EXPECT_TRUE(harness.callbacks->Of<StateChanged>().empty());
  harness.Dequeue(0);
  EXPECT_EQ(harness.callbacks->Grants(), 2U);

  harness.Output(0);
  EXPECT_TRUE(harness.callbacks->Of<StateChanged>().empty());
  harness.codec->sink->OnFlushed(harness.Configuration() + 1);
  EXPECT_TRUE(harness.callbacks->Of<StateChanged>().empty());

  harness.codec->sink->OnFlushed(harness.Configuration());
  const auto states = harness.callbacks->Of<StateChanged>();
  ASSERT_EQ(states.size(), 1U);
  EXPECT_EQ(states[0]->state, PlayerState::kEndOfStream);
  EXPECT_EQ(states[0]->track_id, std::optional<uint32_t>(kVideoTrack));
  const auto& last = harness.callbacks->events.back();
  EXPECT_TRUE(std::holds_alternative<StateChanged>(last.detail));

  harness.codec->sink->OnFlushed(harness.Configuration());
  EXPECT_EQ(harness.callbacks->Of<StateChanged>().size(), 1U);
}

TEST(WebCodecsDecoderTest, EndOfStreamNeedsAGrantAndHappensOnce) {
  Harness harness;
  EXPECT_EQ(harness.decoder->EndOfStream(kFirstTicket).code(),
            absl::StatusCode::kFailedPrecondition);
  harness.Configured();
  ASSERT_TRUE(harness.decoder->EndOfStream(kFirstTicket).ok());
  EXPECT_EQ(harness.decoder->EndOfStream(kFirstTicket).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(harness.codec->flushes, 1U);
  EXPECT_EQ(harness.decoder->EndOfStream(7).code(),
            absl::StatusCode::kInvalidArgument);
}

TEST(WebCodecsDecoderTest, AStaleEndOfStreamHasNoEffect) {
  Harness harness;
  harness.Configured();
  ASSERT_TRUE(harness.decoder->Flush(3).ok());
  harness.Configured();
  EXPECT_TRUE(harness.decoder->EndOfStream(2).ok());
  EXPECT_EQ(harness.codec->flushes, 0U);
}

TEST(WebCodecsDecoderTest, ASeekAfterEndOfStreamReportsEndOfStreamAgain) {
  Harness harness;
  harness.Configured();
  ASSERT_TRUE(harness.decoder->EndOfStream(kFirstTicket).ok());
  harness.codec->sink->OnFlushed(harness.Configuration());
  ASSERT_EQ(harness.callbacks->Of<StateChanged>().size(), 1U);
  ASSERT_TRUE(harness.decoder->Flush(2).ok());
  harness.Configured();
  ASSERT_TRUE(harness.decoder->EndOfStream(2).ok());
  harness.codec->sink->OnFlushed(harness.Configuration());
  EXPECT_EQ(harness.callbacks->Of<StateChanged>().size(), 2U);
  EXPECT_EQ(harness.callbacks->events.back().ticket, 2U);
}

TEST(WebCodecsDecoderTest, FramesKeepTheirExactTimeThroughABFrameReorder) {
  const Harness harness;
  harness.Configured();
  const Rational base = Rational::Of(1, 30000);
  const auto frame = [&](int64_t index) {
    EncodedSample sample = Sample(kVideoTrack, 0, index == 0);
    sample.pts = {.value = index * 1001, .time_base = base};
    sample.dts = sample.pts;
    sample.duration = {.value = 1001, .time_base = base};
    return sample;
  };
  ASSERT_TRUE(harness.Write({frame(0), frame(4), frame(2), frame(1)}).ok());
  harness.Dequeue(0);
  ASSERT_TRUE(harness.Write({frame(3)}).ok());

  std::vector<int64_t> presentation;
  for (const test::FakeChunk& chunk : harness.codec->chunks) {
    presentation.push_back(chunk.timestamp_us);
  }
  std::ranges::sort(presentation);
  ASSERT_EQ(presentation.size(), 5U);
  for (const int64_t micros : presentation) {
    harness.Output(micros, std::nullopt);
  }

  const auto frames = harness.callbacks->Of<DecodedVideoFrame>();
  ASSERT_EQ(frames.size(), 5U);
  for (size_t index = 0; index < frames.size(); ++index) {
    EXPECT_EQ(frames[index]->presentation_time,
              MediaTime::FromMicroseconds(presentation[index]))
        << index;
    EXPECT_EQ(frames[index]->duration, TimeDelta::FromMicroseconds(33367))
        << index;
  }
  EXPECT_EQ(presentation,
            (std::vector<int64_t>{0, 33367, 66733, 100100, 133467}));
}

TEST(WebCodecsDecoderTest, KeepsTheOutputTimeWhenTheBrowserChangedIt) {
  const Harness harness;
  harness.Configured();
  ASSERT_TRUE(harness.Write({Sample(kVideoTrack, 1000, true)}).ok());
  harness.Output(999999, 40000);
  const auto frames = harness.callbacks->Of<DecodedVideoFrame>();
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_EQ(frames[0]->presentation_time, MediaTime::FromMicroseconds(999999));
  EXPECT_EQ(frames[0]->duration, TimeDelta::FromMicroseconds(40000));
}

TEST(WebCodecsDecoderTest, PreservesTimingWhenOutputsArriveOutOfOrder) {
  const Harness harness;
  harness.Configured();
  ASSERT_TRUE(harness
                  .Write({Sample(kVideoTrack, 0, true),
                          Sample(kVideoTrack, 1000, false),
                          Sample(kVideoTrack, 2000, false)})
                  .ok());
  harness.Output(2000);
  harness.Output(1000, std::nullopt);
  const auto frames = harness.callbacks->Of<DecodedVideoFrame>();
  ASSERT_EQ(frames.size(), 2U);
  EXPECT_EQ(frames[0]->duration, TimeDelta::FromMicroseconds(33000));
  EXPECT_EQ(frames[1]->duration, TimeDelta::FromMicroseconds(33000));
}

TEST(WebCodecsDecoderTest, KeepsTheDriverDurationWhenTheInputHasNone) {
  const Harness harness;
  harness.Configured();
  EncodedSample sample = Sample(kVideoTrack, 1000, true);
  sample.duration = {};
  ASSERT_TRUE(harness.Write({sample}).ok());
  harness.Output(1000, 40000);
  const auto frames = harness.callbacks->Of<DecodedVideoFrame>();
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_EQ(frames[0]->duration, TimeDelta::FromMicroseconds(40000));
}

TEST(WebCodecsDecoderTest, BoundsTheTimeMapWhenOutputsNeverMatch) {
  const Harness harness;
  harness.Configured();
  for (int64_t index = 0; index < 300; ++index) {
    harness.Dequeue(0);
    ASSERT_TRUE(
        harness.Write({Sample(kVideoTrack, index * 1000, index == 0)}).ok());
  }
  harness.Output(0, 40000);
  harness.Output(299000, 40000);
  const auto frames = harness.callbacks->Of<DecodedVideoFrame>();
  ASSERT_EQ(frames.size(), 2U);
  EXPECT_EQ(frames[0]->duration, TimeDelta::FromMicroseconds(40000));
  EXPECT_EQ(frames[1]->duration, TimeDelta::FromMicroseconds(33000));
}

TEST(WebCodecsDecoderTest, VideoOutputsAreOpaqueFramesWithTheDisplaySize) {
  const Harness harness;
  harness.Configured();
  ASSERT_TRUE(harness.Write({Sample(kVideoTrack, 0, true)}).ok());
  VideoFrameOutput output;
  output.configuration = harness.Configuration();
  output.frame = harness.output->AddFrame();
  output.timestamp_us = 0;
  output.coded_width = 1280;
  output.coded_height = 736;
  output.display_width = 1280;
  output.display_height = 720;
  harness.codec->sink->OnVideoFrame(output);

  const auto frames = harness.callbacks->Of<DecodedVideoFrame>();
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_EQ(frames[0]->format, PixelFormat::kOpaque);
  EXPECT_EQ(frames[0]->width, 1280);
  EXPECT_EQ(frames[0]->height, 720);
  EXPECT_EQ(frames[0]->color.primaries, 1);
  EXPECT_EQ(frames[0]->planes[0].data, nullptr);
  const VideoFrameHandle* handle = FrameHandleOf(*frames[0]);
  ASSERT_NE(handle, nullptr);
  EXPECT_EQ(handle->Frame(), output.frame);
  EXPECT_EQ(harness.callbacks->events.back().ticket, kFirstTicket);
}

TEST(WebCodecsDecoderTest, FallsBackToTheCodedSizeWhenThereIsNoDisplaySize) {
  const Harness harness;
  harness.Configured();
  VideoFrameOutput output;
  output.configuration = harness.Configuration();
  output.frame = harness.output->AddFrame();
  output.coded_width = 640;
  output.coded_height = 360;
  harness.codec->sink->OnVideoFrame(output);
  const auto frames = harness.callbacks->Of<DecodedVideoFrame>();
  ASSERT_EQ(frames.size(), 1U);
  EXPECT_EQ(frames[0]->width, 640);
  EXPECT_EQ(frames[0]->height, 360);
}

TEST(WebCodecsDecoderTest, EveryDeliveredFrameIsClosedOnceWhenDropped) {
  const Harness harness;
  harness.Configured();
  std::vector<uint32_t> ids;
  for (int64_t index = 0; index < 6; ++index) {
    harness.Dequeue(0);
    ASSERT_TRUE(
        harness.Write({Sample(kVideoTrack, index * 1000, index == 0)}).ok());
    harness.Output(index * 1000);
  }
  EXPECT_EQ(harness.output->OpenFrames(), 6U);
  auto frames = harness.callbacks->Of<DecodedVideoFrame>();
  ASSERT_EQ(frames.size(), 6U);
  for (const DecodedVideoFrame* frame : frames) {
    ids.push_back(FrameHandleOf(*frame)->Frame());
    EXPECT_EQ(harness.output->CloseCount(ids.back()), 0U);
  }
  std::vector<DecodedVideoFrame> kept;
  kept.push_back(*frames[0]);
  harness.callbacks->events.clear();
  EXPECT_EQ(harness.output->OpenFrames(), 1U);
  EXPECT_EQ(harness.output->CloseCount(ids[0]), 0U);
  for (size_t index = 1; index < ids.size(); ++index) {
    EXPECT_EQ(harness.output->CloseCount(ids[index]), 1U) << index;
  }
  kept.clear();
  for (const uint32_t id : ids) {
    EXPECT_EQ(harness.output->CloseCount(id), 1U);
  }
  EXPECT_EQ(harness.output->OpenFrames(), 0U);
}

TEST(WebCodecsDecoderTest, FramesThatOutliveTheDecoderStillClose) {
  Harness harness;
  harness.Configured();
  harness.Output(0);
  auto frames = harness.callbacks->Of<DecodedVideoFrame>();
  ASSERT_EQ(frames.size(), 1U);
  DecodedVideoFrame frame = *frames[0];
  harness.callbacks->events.clear();
  harness.decoder.reset();
  EXPECT_EQ(harness.output->OpenFrames(), 1U);
  frame = DecodedVideoFrame();
  EXPECT_EQ(harness.output->OpenFrames(), 0U);
}

TEST(WebCodecsDecoderTest, AFrameThatArrivesAfterStopIsClosed) {
  Harness harness;
  harness.Configured();
  ASSERT_TRUE(harness.decoder->Stop().ok());
  harness.Output(0);
  EXPECT_TRUE(harness.callbacks->Of<DecodedVideoFrame>().empty());
  EXPECT_EQ(harness.output->OpenFrames(), 0U);
}

TEST(WebCodecsDecoderTest, AFrameThatArrivesAfterTheDecoderIsGoneIsClosed) {
  Harness harness;
  harness.Configured();
  auto codec = harness.codec;
  const uint64_t configuration = harness.Configuration();
  harness.decoder.reset();
  EXPECT_TRUE(codec->closed);
  VideoFrameOutput output;
  output.configuration = configuration;
  output.frame = harness.output->AddFrame();
  codec->sink->OnVideoFrame(output);
  EXPECT_EQ(harness.output->OpenFrames(), 0U);
  codec->sink->OnConfigured(configuration);
  codec->sink->OnDequeue(configuration, 0);
  codec->sink->OnFlushed(configuration);
  codec->sink->OnFault(configuration, CodecFault::kInternal, "late");
  AudioDataOutput data;
  data.configuration = configuration;
  codec->sink->OnAudioData(data);
  EXPECT_TRUE(harness.callbacks->Of<PortError>().empty());
}

TEST(WebCodecsDecoderTest, StopClosesTheDriverOnceAndRefusesWork) {
  Harness harness;
  harness.Configured();
  EXPECT_TRUE(harness.decoder->Stop().ok());
  EXPECT_TRUE(harness.codec->closed);
  EXPECT_TRUE(harness.decoder->Stop().ok());
  EXPECT_EQ(harness.Write({Sample(kVideoTrack, 0, true)}).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(harness.decoder->EndOfStream(kFirstTicket).code(),
            absl::StatusCode::kFailedPrecondition);
  EXPECT_EQ(harness.decoder->Flush(2).code(),
            absl::StatusCode::kFailedPrecondition);
  harness.Dequeue(0);
  EXPECT_EQ(harness.callbacks->Grants(), 1U);
}

TEST(WebCodecsDecoderTest, TheReceiverDoesNotKeepTheRegistryAlive) {
  std::weak_ptr<test::FakeFrameOutput> output;
  {
    const Harness harness;
    output = harness.output;
  }
  EXPECT_TRUE(output.expired());
}

TEST(WebCodecsDecoderTest, DestroyingTheDecoderClosesTheDriver) {
  Harness harness;
  auto codec = harness.codec;
  harness.decoder.reset();
  EXPECT_TRUE(codec->closed);
}

TEST(WebCodecsDecoderFaultTest, NotSupportedIsAFatalCapabilityError) {
  const Harness harness;
  harness.codec->sink->OnFault(harness.Configuration(),
                               CodecFault::kNotSupported, "no such codec");
  const auto errors = harness.callbacks->Of<PortError>();
  ASSERT_EQ(errors.size(), 1U);
  EXPECT_EQ(errors[0]->status.code(), absl::StatusCode::kUnimplemented);
  EXPECT_EQ(errors[0]->category, PortErrorCategory::kCapability);
  EXPECT_EQ(errors[0]->recovery, RecoveryHint::kFatal);
  EXPECT_NE(std::string(errors[0]->status.message()).find("no such codec"),
            std::string::npos);
}

TEST(WebCodecsDecoderFaultTest, ADecodeFaultBeforeAnyOutputAsksForARecreate) {
  const Harness harness;
  harness.Configured();
  ASSERT_TRUE(harness.Write({Sample(kVideoTrack, 0, true)}).ok());
  harness.codec->sink->OnFault(harness.Configuration(), CodecFault::kDecode,
                               "bad data");
  const auto errors = harness.callbacks->Of<PortError>();
  ASSERT_EQ(errors.size(), 1U);
  EXPECT_EQ(errors[0]->category, PortErrorCategory::kDecode);
  EXPECT_EQ(errors[0]->recovery, RecoveryHint::kRecreate);
  EXPECT_NE(errors[0]->status.code(), absl::StatusCode::kDataLoss);
  EXPECT_EQ(harness.codec->resets, 0U);
  EXPECT_EQ(harness.Write({Sample(kVideoTrack, 1000, true)}).code(),
            absl::StatusCode::kFailedPrecondition);
}

TEST(WebCodecsDecoderFaultTest, ADecodeFaultAfterOutputResumesAtTheNextKey) {
  const Harness harness;
  harness.Configured();
  ASSERT_TRUE(harness
                  .Write({Sample(kVideoTrack, 0, true),
                          Sample(kVideoTrack, 1000, false),
                          Sample(kVideoTrack, 2000, false),
                          Sample(kVideoTrack, 3000, false)})
                  .ok());
  harness.Output(0);
  const size_t grants = harness.callbacks->Grants();

  harness.codec->sink->OnFault(harness.Configuration(), CodecFault::kDecode,
                               "corrupt");
  const auto errors = harness.callbacks->Of<PortError>();
  ASSERT_EQ(errors.size(), 1U);
  EXPECT_EQ(errors[0]->status.code(), absl::StatusCode::kDataLoss);
  EXPECT_EQ(errors[0]->category, PortErrorCategory::kDecode);
  EXPECT_EQ(errors[0]->recovery, RecoveryHint::kTransient);
  EXPECT_EQ(harness.codec->resets, 1U);
  ASSERT_EQ(harness.codec->configurations.size(), 2U);
  EXPECT_EQ(harness.callbacks->Grants(), grants);

  harness.Configured();
  EXPECT_EQ(harness.callbacks->Grants(), grants + 1);
  EXPECT_EQ(harness.callbacks->LastGrant(), kMaxChunksInFlight);
  const size_t before = harness.codec->chunks.size();
  ASSERT_TRUE(harness
                  .Write({Sample(kVideoTrack, 4000, false),
                          Sample(kVideoTrack, 5000, true)})
                  .ok());
  ASSERT_EQ(harness.codec->chunks.size(), before + 1);
  EXPECT_EQ(harness.codec->chunks.back().timestamp_us, 5000);
  EXPECT_EQ(harness.codec->chunks.back().configuration, 2U);
}

TEST(WebCodecsDecoderFaultTest, TheTransientRecoveryKeepsAnOutstandingGrant) {
  const Harness harness;
  harness.Configured();
  harness.Output(0);
  const size_t grants = harness.callbacks->Grants();
  harness.codec->sink->OnFault(harness.Configuration(), CodecFault::kDecode,
                               "corrupt");
  harness.Configured();
  EXPECT_EQ(harness.callbacks->Grants(), grants);
  EXPECT_TRUE(harness.Write({Sample(kVideoTrack, 1000, true)}).ok());
}

TEST(WebCodecsDecoderFaultTest, EndOfStreamWaitsForTheReplacementProbe) {
  const Harness harness;
  harness.Configured();
  harness.Output(0);
  harness.codec->sink->OnFault(harness.Configuration(), CodecFault::kDecode,
                               "corrupt");
  ASSERT_TRUE(harness.decoder->EndOfStream(kFirstTicket).ok());
  EXPECT_EQ(harness.codec->flushes, 0U);
  harness.codec->sink->OnFlushed(harness.Configuration());
  EXPECT_TRUE(harness.callbacks->Of<StateChanged>().empty());
  harness.Configured();
  harness.Configured();
  EXPECT_EQ(harness.codec->flushes, 1U);
  harness.codec->sink->OnFlushed(harness.Configuration());
  EXPECT_EQ(harness.callbacks->Of<StateChanged>().size(), 1U);
}

TEST(WebCodecsDecoderFaultTest, AnAudioDecodeFaultNeedsNoKeyFrame) {
  const Harness harness(AudioStream());
  harness.Configured();
  ASSERT_TRUE(harness.Write({Sample(kAudioTrack, 0, false)}).ok());
  AudioDataOutput data;
  const std::vector<float> planes = {0.0F, 0.1F, 0.2F, 0.3F};
  data.configuration = harness.Configuration();
  data.timestamp_us = 0;
  data.frame_count = 2;
  data.sample_rate = 48000;
  data.channel_count = 2;
  data.planes = planes;
  harness.codec->sink->OnAudioData(data);
  harness.codec->sink->OnFault(harness.Configuration(), CodecFault::kDecode,
                               "corrupt");
  harness.Configured();
  harness.Dequeue(0);
  const size_t before = harness.codec->chunks.size();
  ASSERT_TRUE(harness.Write({Sample(kAudioTrack, 21000, false)}).ok());
  EXPECT_EQ(harness.codec->chunks.size(), before + 1);
}

TEST(WebCodecsDecoderFaultTest, ReclaimedAndInternalFaultsAskForARecreate) {
  for (const CodecFault fault :
       {CodecFault::kReclaimed, CodecFault::kInternal}) {
    const Harness harness;
    harness.Configured();
    harness.Output(0);
    harness.codec->sink->OnFault(harness.Configuration(), fault, "reclaimed");
    const auto errors = harness.callbacks->Of<PortError>();
    ASSERT_EQ(errors.size(), 1U);
    EXPECT_EQ(errors[0]->category, PortErrorCategory::kDecode);
    EXPECT_EQ(errors[0]->recovery, RecoveryHint::kRecreate);
    EXPECT_NE(errors[0]->status.code(), absl::StatusCode::kDataLoss);
    EXPECT_EQ(harness.codec->resets, 0U);
    harness.Output(1000);
    EXPECT_EQ(harness.callbacks->Of<DecodedVideoFrame>().size(), 1U);
    EXPECT_EQ(harness.output->OpenFrames(), 1U);
  }
}

TEST(WebCodecsDecoderFaultTest, AFaultForAnOldConfigurationIsIgnored) {
  const Harness harness;
  harness.Configured();
  harness.codec->sink->OnFault(harness.Configuration() + 4,
                               CodecFault::kInternal, "stale");
  EXPECT_TRUE(harness.callbacks->Of<PortError>().empty());
  EXPECT_TRUE(harness.Write({Sample(kVideoTrack, 0, true)}).ok());
}

TEST(WebCodecsDecoderFaultTest, AFailedDriverCanBeFlushedBackToLife) {
  Harness harness;
  harness.Configured();
  harness.codec->sink->OnFault(harness.Configuration(), CodecFault::kReclaimed,
                               "reclaimed");
  ASSERT_TRUE(harness.decoder->Flush(2).ok());
  harness.Configured();
  EXPECT_EQ(harness.callbacks->events.back().ticket, 2U);
  EXPECT_TRUE(std::holds_alternative<NeedsData>(
      harness.callbacks->events.back().detail));
  EXPECT_TRUE(harness.Write({Sample(kVideoTrack, 0, true)}, 2).ok());
}

TEST(WebCodecsDecoderFaultTest,
     ARecoveryThatCannotReconfigureAsksForARecreate) {
  const Harness harness;
  harness.Configured();
  harness.Output(0);
  harness.codec->closed = true;
  harness.codec->sink->OnFault(harness.Configuration(), CodecFault::kDecode,
                               "corrupt");
  const auto errors = harness.callbacks->Of<PortError>();
  ASSERT_EQ(errors.size(), 2U);
  EXPECT_EQ(errors[0]->recovery, RecoveryHint::kTransient);
  EXPECT_EQ(errors[1]->recovery, RecoveryHint::kRecreate);
}

TEST(WebCodecsDecoderTest, ADeliveryFailureReachesTheNextCall) {
  const Harness harness;
  harness.callbacks->result = absl::UnavailableError("runner stopped");
  harness.Configured();
  EXPECT_EQ(harness.Write({Sample(kVideoTrack, 0, true)}).code(),
            absl::StatusCode::kUnavailable);
}

TEST(WebCodecsDecoderTest, AChangedConfigurationAsksForARecreate) {
  const Harness harness;
  harness.Configured();
  EncodedSample same = Sample(kVideoTrack, 0, true);
  same.config_change = std::make_shared<const StreamInfo>(VideoStream());
  ASSERT_TRUE(harness.Write({same}).ok());

  harness.Dequeue(0);
  StreamInfo wider = VideoStream();
  std::get<VideoInfo>(wider.format).coded_width = 1920;
  EncodedSample changed = Sample(kVideoTrack, 1000, true);
  changed.config_change = std::make_shared<const StreamInfo>(wider);
  EXPECT_EQ(harness.Write({changed}).code(), absl::StatusCode::kUnimplemented);

  StreamInfo new_colour = VideoStream();
  std::get<VideoInfo>(new_colour.format).color.primaries = 9;
  changed.config_change = std::make_shared<const StreamInfo>(new_colour);
  EXPECT_EQ(harness.Write({changed}).code(), absl::StatusCode::kUnimplemented);

  StreamInfo other_codec = VideoStream();
  other_codec.codec = CodecId::kTheora;
  changed.config_change = std::make_shared<const StreamInfo>(other_codec);
  EXPECT_EQ(harness.Write({changed}).code(), absl::StatusCode::kUnimplemented);
  EXPECT_EQ(harness.codec->chunks.size(), 1U);
}

TEST(WebCodecsDecoderTest, ADriverDecodeErrorIsReturnedToTheCaller) {
  const Harness harness;
  harness.Configured();
  harness.codec->closed = true;
  EXPECT_EQ(harness.Write({Sample(kVideoTrack, 0, true)}).code(),
            absl::StatusCode::kFailedPrecondition);
}

TEST(WebCodecsDecoderAudioTest, CopiesPlanarFloatsAndMapsTheTimestamp) {
  const Harness harness(AudioStream());
  harness.Configured();
  ASSERT_TRUE(harness.Write({Sample(kAudioTrack, 21333, false, 21333)}).ok());
  EXPECT_TRUE(harness.codec->chunks[0].key);
  EXPECT_EQ(harness.codec->chunks[0].timestamp_us, 21333);

  std::vector<float> planes = {0.1F, 0.2F, 0.3F, -0.1F, -0.2F, -0.3F};
  AudioDataOutput data;
  data.configuration = harness.Configuration();
  data.timestamp_us = 21333;
  data.frame_count = 3;
  data.sample_rate = 48000;
  data.channel_count = 2;
  data.planes = planes;
  harness.codec->sink->OnAudioData(data);
  planes.assign(planes.size(), 9.0F);

  const auto buffers = harness.callbacks->Of<DecodedAudioBuffer>();
  ASSERT_EQ(buffers.size(), 1U);
  const DecodedAudioBuffer& buffer = *buffers[0];
  EXPECT_EQ(buffer.presentation_time, MediaTime::FromMicroseconds(21333));
  EXPECT_EQ(buffer.frame_count, 3);
  EXPECT_EQ(buffer.sample_rate, 48000);
  EXPECT_EQ(buffer.channel_count, 2);
  EXPECT_EQ(buffer.channel_mask, 0x3U);
  EXPECT_EQ(buffer.format, SampleFormat::kF32Planar);
  ASSERT_NE(buffer.planes[0], nullptr);
  ASSERT_NE(buffer.planes[1], nullptr);
  EXPECT_EQ(buffer.planes[2], nullptr);
  const std::span<const float> left(
      reinterpret_cast<const float*>(buffer.planes[0]), 3);
  const std::span<const float> right(
      reinterpret_cast<const float*>(buffer.planes[1]), 3);
  EXPECT_EQ(std::vector<float>(left.begin(), left.end()),
            (std::vector<float>{0.1F, 0.2F, 0.3F}));
  EXPECT_EQ(std::vector<float>(right.begin(), right.end()),
            (std::vector<float>{-0.1F, -0.2F, -0.3F}));
  EXPECT_NE(buffer.storage, nullptr);
}

TEST(WebCodecsDecoderAudioTest, KeepsTheBrowsersTimeForAnUnmatchedOutput) {
  const Harness harness(AudioStream());
  harness.Configured();
  const std::vector<float> planes = {0.0F, 0.0F};
  AudioDataOutput data;
  data.configuration = harness.Configuration();
  data.timestamp_us = 123456;
  data.frame_count = 1;
  data.sample_rate = 44100;
  data.channel_count = 2;
  data.planes = planes;
  harness.codec->sink->OnAudioData(data);
  const auto buffers = harness.callbacks->Of<DecodedAudioBuffer>();
  ASSERT_EQ(buffers.size(), 1U);
  EXPECT_EQ(buffers[0]->presentation_time, MediaTime::FromMicroseconds(123456));
  EXPECT_EQ(buffers[0]->sample_rate, 44100);
}

TEST(WebCodecsDecoderAudioTest, TrimsBothEndsOfEveryPlaneAndAdvancesTheTime) {
  const Harness harness(AudioStream());
  harness.Configured();
  const Rational period = Rational::Of(1, 48000);
  EncodedSample sample = Sample(kAudioTrack, -21, false);
  sample.trim_start = {.value = 1, .time_base = period};
  sample.trim_end = {.value = 2, .time_base = period};
  ASSERT_TRUE(harness.Write({sample}).ok());

  const std::vector<float> planes = {1.0F, 2.0F, 3.0F, 4.0F, 5.0F,
                                     6.0F, 7.0F, 8.0F, 9.0F, 10.0F};
  AudioDataOutput data;
  data.configuration = harness.Configuration();
  data.timestamp_us = -21;
  data.frame_count = 5;
  data.sample_rate = 48000;
  data.channel_count = 2;
  data.planes = planes;
  harness.codec->sink->OnAudioData(data);
  const auto buffers = harness.callbacks->Of<DecodedAudioBuffer>();
  ASSERT_EQ(buffers.size(), 1U);
  EXPECT_EQ(buffers.front()->presentation_time, MediaTime::Zero());
  ASSERT_EQ(buffers.front()->frame_count, 2);
  const std::span<const float> left(
      reinterpret_cast<const float*>(buffers.front()->planes[0]), 2);
  const std::span<const float> right(
      reinterpret_cast<const float*>(buffers.front()->planes[1]), 2);
  EXPECT_EQ(std::vector<float>(left.begin(), left.end()),
            (std::vector<float>{2.0F, 3.0F}));
  EXPECT_EQ(std::vector<float>(right.begin(), right.end()),
            (std::vector<float>{7.0F, 8.0F}));
}

void OutputAudio(const Harness& harness, int64_t micros, int32_t frames) {
  const std::vector<float> planes(static_cast<size_t>(frames), 0.5F);
  AudioDataOutput data;
  data.configuration = harness.Configuration();
  data.timestamp_us = micros;
  data.frame_count = frames;
  data.sample_rate = 48000;
  data.channel_count = 1;
  data.planes = planes;
  harness.codec->sink->OnAudioData(data);
}

StreamInfo MonoAudioStream() {
  StreamInfo info = AudioStream();
  std::get<AudioInfo>(info.format).channel_count = 1;
  std::get<AudioInfo>(info.format).channel_mask = 0x4U;
  return info;
}

EncodedSample AudioPacket(int64_t micros) {
  return Sample(kAudioTrack, micros, false, 20000);
}

void WriteEach(const Harness& harness, std::vector<EncodedSample> samples,
               SeekTicket ticket = kFirstTicket) {
  for (EncodedSample& sample : samples) {
    harness.Dequeue(0);
    ASSERT_TRUE(harness.Write({std::move(sample)}, ticket).ok());
  }
}

TEST(WebCodecsDecoderAudioTest,
     TrimsTheLastPacketWhenTheBrowserNormalisesItsTimestamp) {
  const Harness harness(MonoAudioStream());
  harness.Configured();
  const std::vector<int64_t> inputs = {-7000, 14000, 34000, 54000,
                                       74000, 94000, 114000};
  const std::vector<int64_t> outputs = {-7000, 13000, 33000, 53000,
                                        73000, 93000, 113000};
  std::vector<EncodedSample> samples;
  samples.reserve(inputs.size());
  for (const int64_t micros : inputs) {
    samples.push_back(AudioPacket(micros));
  }
  samples.back().trim_end = {.value = 648, .time_base = Rational::Of(1, 48000)};
  WriteEach(harness, samples);
  for (const int64_t micros : outputs) {
    OutputAudio(harness, micros, 960);
  }
  const auto buffers = harness.callbacks->Of<DecodedAudioBuffer>();
  ASSERT_EQ(buffers.size(), outputs.size());
  for (size_t index = 0; index + 1 < buffers.size(); ++index) {
    EXPECT_EQ(buffers[index]->frame_count, 960);
    EXPECT_EQ(buffers[index]->presentation_time,
              MediaTime::FromMicroseconds(inputs[index]));
  }
  EXPECT_EQ(buffers.back()->frame_count, 312);
  EXPECT_EQ(buffers.back()->presentation_time,
            MediaTime::FromMicroseconds(114000));
}

TEST(WebCodecsDecoderAudioTest, SkipsPacketsTheBrowserProducedNoOutputFor) {
  const Harness harness(MonoAudioStream());
  harness.Configured();
  std::vector<EncodedSample> samples = {AudioPacket(0), AudioPacket(20000),
                                        AudioPacket(40000)};
  samples.back().trim_end = {.value = 480, .time_base = Rational::Of(1, 48000)};
  WriteEach(harness, samples);
  OutputAudio(harness, 40000, 960);
  const auto buffers = harness.callbacks->Of<DecodedAudioBuffer>();
  ASSERT_EQ(buffers.size(), 1U);
  EXPECT_EQ(buffers.front()->frame_count, 480);
  EXPECT_EQ(buffers.front()->presentation_time,
            MediaTime::FromMicroseconds(40000));
}

TEST(WebCodecsDecoderAudioTest, KeepsTheQueueWhenAnOutputMatchesNothing) {
  const Harness harness(MonoAudioStream());
  harness.Configured();
  std::vector<EncodedSample> samples = {AudioPacket(100000)};
  samples.back().trim_end = {.value = 480, .time_base = Rational::Of(1, 48000)};
  WriteEach(harness, samples);
  OutputAudio(harness, 500000, 960);
  OutputAudio(harness, 99000, 960);
  const auto buffers = harness.callbacks->Of<DecodedAudioBuffer>();
  ASSERT_EQ(buffers.size(), 2U);
  EXPECT_EQ(buffers[0]->frame_count, 960);
  EXPECT_EQ(buffers[0]->presentation_time, MediaTime::FromMicroseconds(500000));
  EXPECT_EQ(buffers[1]->frame_count, 480);
  EXPECT_EQ(buffers[1]->presentation_time, MediaTime::FromMicroseconds(100000));
}

TEST(WebCodecsDecoderAudioTest, PrefersAnExactMatchToAnEarlierApproximateOne) {
  const Harness harness(MonoAudioStream());
  harness.Configured();
  WriteEach(harness,
            {Sample(kAudioTrack, 0, false, 40000), AudioPacket(20000)});
  OutputAudio(harness, 20000, 960);
  const auto buffers = harness.callbacks->Of<DecodedAudioBuffer>();
  ASSERT_EQ(buffers.size(), 1U);
  EXPECT_EQ(buffers.front()->presentation_time,
            MediaTime::FromMicroseconds(20000));
}

TEST(WebCodecsDecoderAudioTest, RejectsAnExtremelyDistantTimestampMatch) {
  const Harness harness(MonoAudioStream());
  harness.Configured();
  constexpr int64_t kDistantTime =
      (std::numeric_limits<int64_t>::max() / 2) + 100000;
  WriteEach(harness, {AudioPacket(-kDistantTime)});
  OutputAudio(harness, kDistantTime, 960);
  const auto buffers = harness.callbacks->Of<DecodedAudioBuffer>();
  ASSERT_EQ(buffers.size(), 1U);
  EXPECT_EQ(buffers.front()->presentation_time,
            MediaTime::FromMicroseconds(kDistantTime));
}

TEST(WebCodecsDecoderAudioTest, KeepsATimelineGapTheBrowserDoesNotReproduce) {
  const Harness harness(MonoAudioStream());
  harness.Configured();
  const std::vector<int64_t> inputs = {-7000,  14000,  34000, 104000,
                                       124000, 144000, 164000};
  const std::vector<int64_t> outputs = {-7000, 13000, 33000, 53000,
                                        73000, 93000, 113000};
  std::vector<EncodedSample> samples;
  samples.reserve(inputs.size());
  for (const int64_t micros : inputs) {
    samples.push_back(AudioPacket(micros));
  }
  samples.back().trim_end = {.value = 648, .time_base = Rational::Of(1, 48000)};
  WriteEach(harness, samples);
  for (const int64_t micros : outputs) {
    OutputAudio(harness, micros, 960);
  }
  const auto buffers = harness.callbacks->Of<DecodedAudioBuffer>();
  ASSERT_EQ(buffers.size(), inputs.size());
  for (size_t index = 0; index < buffers.size(); ++index) {
    EXPECT_EQ(buffers[index]->presentation_time,
              MediaTime::FromMicroseconds(inputs[index]))
        << index;
    EXPECT_EQ(buffers[index]->frame_count,
              index + 1 == buffers.size() ? 312 : 960)
        << index;
  }
}

TEST(WebCodecsDecoderAudioTest, KeepsTwoTimelineGapsInARow) {
  const Harness harness(MonoAudioStream());
  harness.Configured();
  const std::vector<int64_t> inputs = {0, 20000, 500000, 520000, 900000};
  const std::vector<int64_t> outputs = {0, 20000, 40000, 60000, 80000};
  std::vector<EncodedSample> samples;
  samples.reserve(inputs.size());
  for (const int64_t micros : inputs) {
    samples.push_back(AudioPacket(micros));
  }
  samples.back().trim_end = {.value = 480, .time_base = Rational::Of(1, 48000)};
  WriteEach(harness, samples);
  for (const int64_t micros : outputs) {
    OutputAudio(harness, micros, 960);
  }
  const auto buffers = harness.callbacks->Of<DecodedAudioBuffer>();
  ASSERT_EQ(buffers.size(), inputs.size());
  for (size_t index = 0; index < buffers.size(); ++index) {
    EXPECT_EQ(buffers[index]->presentation_time,
              MediaTime::FromMicroseconds(inputs[index]))
        << index;
  }
  EXPECT_EQ(buffers.back()->frame_count, 480);
}

TEST(WebCodecsDecoderAudioTest, ASeekForgetsTheOffsetOfAnEarlierGap) {
  const Harness harness(MonoAudioStream());
  harness.Configured();
  WriteEach(harness, {AudioPacket(0), AudioPacket(500000)});
  OutputAudio(harness, 0, 960);
  OutputAudio(harness, 20000, 960);
  ASSERT_TRUE(harness.decoder->Flush(2).ok());
  harness.Configured();
  std::vector<EncodedSample> after = {AudioPacket(30000)};
  after.back().trim_end = {.value = 480, .time_base = Rational::Of(1, 48000)};
  WriteEach(harness, after, 2);
  OutputAudio(harness, 30000, 960);
  const auto buffers = harness.callbacks->Of<DecodedAudioBuffer>();
  ASSERT_EQ(buffers.size(), 3U);
  EXPECT_EQ(buffers.back()->presentation_time,
            MediaTime::FromMicroseconds(30000));
  EXPECT_EQ(buffers.back()->frame_count, 480);
}

TEST(WebCodecsDecoderAudioTest, ASeekForgetsThePacketsOfTheOldPosition) {
  const Harness harness(MonoAudioStream());
  harness.Configured();
  std::vector<EncodedSample> samples = {AudioPacket(0), AudioPacket(20000)};
  samples.back().trim_end = {.value = 480, .time_base = Rational::Of(1, 48000)};
  WriteEach(harness, samples);
  ASSERT_TRUE(harness.decoder->Flush(2).ok());
  harness.Configured();
  harness.callbacks->events.clear();
  std::vector<EncodedSample> after = {AudioPacket(1000000),
                                      AudioPacket(1020000)};
  after.back().trim_end = {.value = 240, .time_base = Rational::Of(1, 48000)};
  WriteEach(harness, after, 2);
  OutputAudio(harness, 1000000, 960);
  OutputAudio(harness, 1019000, 960);
  const auto buffers = harness.callbacks->Of<DecodedAudioBuffer>();
  ASSERT_EQ(buffers.size(), 2U);
  EXPECT_EQ(buffers[0]->frame_count, 960);
  EXPECT_EQ(buffers[1]->frame_count, 720);
  EXPECT_EQ(buffers[1]->presentation_time,
            MediaTime::FromMicroseconds(1020000));
}

TEST(WebCodecsDecoderAudioTest, DoesNotReapplyOpusHeaderPreSkipAfterASeek) {
  StreamInfo info = AudioStream();
  info.codec = CodecId::kOpus;
  info.codec_string = "opus";
  info.codec_config =
      SharedBytes::Adopt({'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1, 2, 0x38, 1,
                          0x80, 0xBB, 0, 0, 0, 0, 0});
  const Harness harness(info);
  harness.Configured();
  EncodedSample sample = Sample(kAudioTrack, -6500, false);
  sample.config_change = std::make_shared<const StreamInfo>(info);
  ASSERT_TRUE(harness.Write({sample}).ok());
  ASSERT_TRUE(harness.decoder->Flush(2).ok());
  ASSERT_EQ(harness.codec->configurations.size(), 2U);
  for (const auto& config : harness.codec->configurations) {
    EXPECT_EQ(config.description,
              (std::vector<uint8_t>{'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1,
                                    2, 0, 0, 0x80, 0xBB, 0, 0, 0, 0, 0}));
  }
}

TEST(WebCodecsDecoderAudioTest, LeavesTheMaskUnsetWhenItDoesNotMatch) {
  StreamInfo info = AudioStream();
  std::get<AudioInfo>(info.format).channel_mask = 0x7;
  const Harness harness(info);
  harness.Configured();
  const std::vector<float> planes = {0.0F, 0.0F};
  AudioDataOutput data;
  data.configuration = harness.Configuration();
  data.frame_count = 1;
  data.sample_rate = 48000;
  data.channel_count = 2;
  data.planes = planes;
  harness.codec->sink->OnAudioData(data);
  const auto buffers = harness.callbacks->Of<DecodedAudioBuffer>();
  ASSERT_EQ(buffers.size(), 1U);
  EXPECT_EQ(buffers[0]->channel_mask, 0U);
}

TEST(WebCodecsDecoderAudioTest, AnUnusableBufferFailsTheDecoder) {
  const auto emit = [](int32_t frames, int32_t channels, int32_t rate,
                       size_t floats) {
    const Harness harness(AudioStream());
    harness.Configured();
    const std::vector<float> planes(floats, 0.0F);
    AudioDataOutput data;
    data.configuration = harness.Configuration();
    data.frame_count = frames;
    data.sample_rate = rate;
    data.channel_count = channels;
    data.planes = planes;
    harness.codec->sink->OnAudioData(data);
    return harness.callbacks->Of<PortError>().size() == 1U &&
           harness.callbacks->Of<DecodedAudioBuffer>().empty();
  };
  EXPECT_TRUE(emit(2, 2, 48000, 3));
  EXPECT_TRUE(emit(0, 2, 48000, 0));
  EXPECT_TRUE(emit(2, 0, 48000, 0));
  EXPECT_TRUE(emit(2, 9, 48000, 18));
  EXPECT_TRUE(emit(2, 2, 0, 4));
  EXPECT_TRUE(emit(536870913, 8, 48000, 8));
}

TEST(WebCodecsDecoderAudioTest, EndsTheStreamLikeVideo) {
  Harness harness(AudioStream());
  harness.Configured();
  ASSERT_TRUE(harness.decoder->EndOfStream(kFirstTicket).ok());
  harness.codec->sink->OnFlushed(harness.Configuration());
  const auto states = harness.callbacks->Of<StateChanged>();
  ASSERT_EQ(states.size(), 1U);
  EXPECT_EQ(states[0]->track_id, std::optional<uint32_t>(kAudioTrack));
}

TEST(WebCodecsDecoderAudioTest, WritesEveryChunkAsAKeyChunk) {
  const Harness harness(AudioStream());
  harness.Configured();
  ASSERT_TRUE(harness
                  .Write({Sample(kAudioTrack, 0, false),
                          Sample(kAudioTrack, 21000, false)})
                  .ok());
  ASSERT_EQ(harness.codec->chunks.size(), 2U);
  EXPECT_TRUE(harness.codec->chunks[0].key);
  EXPECT_TRUE(harness.codec->chunks[1].key);
}

}
}
