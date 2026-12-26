#include "penumbra/interface/player.h"

#include <absl/time/time.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <initializer_list>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "gtest/gtest.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/decoder_types.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/encryption_info.h"
#include "penumbra/interface/evidence.h"
#include "penumbra/interface/fallback_demuxer.h"
#include "penumbra/interface/http_transport.h"
#include "penumbra/interface/interface.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/interface/stream_provider.h"
#include "penumbra/interface/task_runner.h"
#include "penumbra/reference_player/audio_converter_provider.h"
#include "penumbra/reference_player/frame_stamp.h"
#include "penumbra/reference_player/player.h"
#include "penumbra/reference_player/presentation_controller.h"
#include "penumbra_conformance/control_runner_adapter.h"
#include "umbra/base/task_runner.h"
#include "umbra/base/test_support/test_task_environment.h"

namespace penumbra {
namespace {

struct VideoSinkLog {
  std::vector<std::string> calls;
  std::vector<VideoInfo> infos;
  std::vector<DisplaySettings> displays;
  FrameSampling sampling = FrameSampling::kNone;
};

class TestVideoSink final : public VideoSink {
 public:
  explicit TestVideoSink(std::shared_ptr<VideoFrameSource>* source,
                         const DisplayBox* display = nullptr,
                         VideoSinkLog* log = nullptr)
      : source_(source), display_(display), log_(log) {}
  void SetVideoInfo(const VideoInfo& info) override {
    if (log_ != nullptr) {
      log_->calls.emplace_back("info");
      log_->infos.push_back(info);
    }
  }
  void SetDisplaySettings(const DisplaySettings& display) override {
    if (log_ != nullptr) {
      log_->calls.emplace_back("display");
      log_->displays.push_back(display);
    }
  }
  absl::Status Start(std::shared_ptr<VideoFrameSource> frames) override {
    if (frames == nullptr) {
      return absl::InvalidArgumentError("missing frames");
    }
    if (log_ != nullptr) {
      log_->calls.emplace_back("start");
    }
    frames_ = std::move(frames);
    *source_ = frames_;
    return absl::OkStatus();
  }
  absl::Status SetBounds(OutputBounds bounds) override {
    static_cast<void>(bounds);
    return absl::OkStatus();
  }
  absl::Status Stop() override {
    frames_.reset();
    return absl::OkStatus();
  }
  [[nodiscard]] DisplayBox GetDisplayBox() const override {
    return display_ != nullptr ? *display_ : DisplayBox{};
  }
  [[nodiscard]] FrameSampling GetFrameSampling() const override {
    return log_ != nullptr ? log_->sampling : FrameSampling::kNone;
  }

 private:
  std::shared_ptr<VideoFrameSource>* source_;
  const DisplayBox* display_;
  VideoSinkLog* log_;
  std::shared_ptr<VideoFrameSource> frames_;
};

class TestAudioSink final : public AudioSink {
 public:
  explicit TestAudioSink(std::shared_ptr<AudioSource>* source = nullptr,
                         TimeDelta* latency = nullptr,
                         const absl::Status* stop = nullptr)
      : source_(source), latency_(latency), stop_(stop) {}
  absl::Status Start(AudioInfo format,
                     std::shared_ptr<AudioSource> audio) override {
    static_cast<void>(format);
    if (audio == nullptr) {
      return absl::InvalidArgumentError("missing audio");
    }
    if (source_ != nullptr) {
      *source_ = std::move(audio);
    }
    return absl::OkStatus();
  }
  absl::StatusOr<TimeDelta> GetOutputLatency() const override {
    return latency_ != nullptr ? *latency_ : TimeDelta::FromMilliseconds(25);
  }
  absl::Status Stop() override {
    return stop_ != nullptr ? *stop_ : absl::OkStatus();
  }

 private:
  std::shared_ptr<AudioSource>* source_;
  TimeDelta* latency_;
  const absl::Status* stop_;
};

struct LiveFrames {
  std::atomic<int> live{0};
  std::atomic<int> peak{0};
};

struct CountedStorage {
  explicit CountedStorage(std::shared_ptr<LiveFrames> counter)
      : counter(std::move(counter)) {
    const int now = ++this->counter->live;
    int peak = this->counter->peak.load();
    while (now > peak &&
           !this->counter->peak.compare_exchange_weak(peak, now)) {
    }
  }
  CountedStorage(const CountedStorage&) = delete;
  CountedStorage& operator=(const CountedStorage&) = delete;
  ~CountedStorage() { --counter->live; }

  std::array<uint8_t, 6> bytes{16, 128, 128, 128, 128, 128};
  std::shared_ptr<LiveFrames> counter;
};

constexpr int32_t kAudioFramesPerSample = 4800;
constexpr uint32_t kStampStream = 3;

class SyntheticDecoder final : public Decoder {
 public:
  SyntheticDecoder(StreamConfig stream, SeekTicket ticket,
                   std::shared_ptr<DecoderCallbacks> callbacks,
                   std::shared_ptr<ControlTaskRunner> control, bool stamped,
                   std::shared_ptr<LiveFrames> live = nullptr)
      : stream_(std::move(stream)),
        ticket_(ticket),
        callbacks_(std::move(callbacks)),
        control_(std::move(control)),
        stamped_(stamped),
        live_(std::move(live)) {
    Request();
  }

  absl::Status WriteSamples(SeekTicket ticket,
                            std::span<const EncodedSample> samples) override {
    if (stopped_) {
      return absl::FailedPreconditionError("decoder stopped");
    }
    if (ticket < ticket_) {
      return absl::OkStatus();
    }
    if (ticket != ticket_ || samples.empty()) {
      return absl::InvalidArgumentError("invalid synthetic sample");
    }
    if (!granted_) {
      return absl::FailedPreconditionError("missing grant");
    }
    granted_ = false;
    if (stream_.info.type() == StreamType::kAudio) {
      for (const auto& sample : samples) {
        const auto time = ToMediaTime(sample.pts, Rounding::kNearest);
        if (sample.track_id != stream_.info.track_id || !time.has_value()) {
          return absl::InvalidArgumentError("invalid synthetic sample");
        }
        DecodedAudioBuffer buffer;
        buffer.presentation_time = *time;
        buffer.frame_count = kAudioFramesPerSample;
        buffer.sample_rate = 48000;
        buffer.channel_count = 2;
        buffer.format = SampleFormat::kF32;
        auto status = callbacks_->OnDecoded(
            {.ticket = ticket_, .detail = std::move(buffer)});
        if (!status.ok()) {
          return status;
        }
      }
      Request();
      return absl::OkStatus();
    }
    for (const auto& sample : samples) {
      const auto time = ToMediaTime(sample.pts, Rounding::kNearest);
      if (sample.track_id != stream_.info.track_id || !time.has_value()) {
        return absl::InvalidArgumentError("invalid synthetic sample");
      }
      DecodedVideoFrame frame =
          stamped_ ? StampedFrame(sample, *time) : PlainFrame(*time, live_);
      auto status = callbacks_->OnDecoded(
          {.ticket = ticket_, .detail = std::move(frame)});
      if (!status.ok()) {
        return status;
      }
    }
    Request();
    return absl::OkStatus();
  }

  absl::Status EndOfStream(SeekTicket ticket) override {
    if (ticket != ticket_ || !granted_) {
      return absl::FailedPreconditionError("missing end grant");
    }
    granted_ = false;
    return callbacks_->OnDecoded(
        {.ticket = ticket_,
         .detail = StateChanged{.state = PlayerState::kEndOfStream,
                                .track_id = stream_.info.track_id}});
  }

  absl::Status Flush(SeekTicket ticket) override {
    if (ticket <= ticket_) {
      return absl::InvalidArgumentError("ticket did not advance");
    }
    ticket_ = ticket;
    granted_ = false;
    Request();
    return absl::OkStatus();
  }

  absl::Status Stop() override {
    stopped_ = true;
    callbacks_.reset();
    return absl::OkStatus();
  }

 private:
  static DecodedVideoFrame PlainFrame(MediaTime time,
                                      const std::shared_ptr<LiveFrames>& live) {
    std::shared_ptr<const void> owner;
    const std::array<uint8_t, 6>* bytes = nullptr;
    if (live != nullptr) {
      auto counted = std::make_shared<CountedStorage>(live);
      bytes = &counted->bytes;
      owner = std::move(counted);
    } else {
      auto plain = std::make_shared<std::array<uint8_t, 6>>(
          std::array<uint8_t, 6>{16, 128, 128, 128, 128, 128});
      bytes = plain.get();
      owner = std::move(plain);
    }
    DecodedVideoFrame frame;
    frame.presentation_time = time;
    frame.duration = TimeDelta::FromMilliseconds(33);
    frame.width = 2;
    frame.height = 2;
    frame.format = PixelFormat::kI420;
    frame.planes = {{{.data = bytes->data(), .stride = 2},
                     {.data = &bytes->at(4), .stride = 1},
                     {.data = &bytes->at(5), .stride = 1}}};
    frame.storage = std::move(owner);
    return frame;
  }

  static DecodedVideoFrame StampedFrame(const EncodedSample& sample,
                                        MediaTime time) {
    constexpr size_t kSide = 64;
    constexpr size_t kChroma = kSide / 2;
    constexpr size_t kLuma = kSide * kSide;
    constexpr size_t kChromaPlane = kChroma * kChroma;
    auto storage = std::make_shared<std::vector<uint8_t>>(
        kLuma + (2 * kChromaPlane), uint8_t{128});
    const std::span<uint8_t> bytes(*storage);
    const auto index = static_cast<uint32_t>(sample.pts.value / 3000);
    const std::optional<uint32_t> word =
        PackFrameStamp({.stream = kStampStream, .frame = index});
    EXPECT_TRUE(word.has_value());
    EXPECT_TRUE(DrawFrameStamp(
        *word, bytes.first(kLuma), static_cast<int32_t>(kSide),
        static_cast<int32_t>(kSide), static_cast<int32_t>(kSide)));
    DecodedVideoFrame frame;
    frame.presentation_time = time;
    frame.duration = TimeDelta::FromMilliseconds(33);
    frame.width = static_cast<int32_t>(kSide);
    frame.height = static_cast<int32_t>(kSide);
    frame.format = PixelFormat::kI420;
    frame.planes = {{{.data = bytes.first(kLuma).data(),
                      .stride = static_cast<int32_t>(kSide)},
                     {.data = bytes.subspan(kLuma, kChromaPlane).data(),
                      .stride = static_cast<int32_t>(kChroma)},
                     {.data = bytes.subspan(kLuma + kChromaPlane).data(),
                      .stride = static_cast<int32_t>(kChroma)}}};
    frame.storage = std::move(storage);
    return frame;
  }

  void Request() {
    granted_ = true;
    const auto callbacks = callbacks_;
    const SeekTicket ticket = ticket_;
    const uint32_t track_id = stream_.info.track_id;
    static_cast<void>(control_->PostTask(
        [callbacks, ticket, track_id] {
          static_cast<void>(callbacks->OnDecoded(
              {.ticket = ticket,
               .detail = NeedsData{.track_id = track_id, .max_samples = 2}}));
        },
        absl::ZeroDuration()));
  }

  StreamConfig stream_;
  SeekTicket ticket_;
  std::shared_ptr<DecoderCallbacks> callbacks_;
  std::shared_ptr<ControlTaskRunner> control_;
  bool granted_ = false;
  bool stopped_ = false;
  bool stamped_;
  std::shared_ptr<LiveFrames> live_;
};

class SyntheticPort final : public Port,
                            public ReferenceAudioConverterProvider {
 public:
  explicit SyntheticPort(std::shared_ptr<ControlTaskRunner> control)
      : control_(std::move(control)) {}
  absl::StatusOr<PortLimits> GetLimits() const override {
    return PortLimits{.api_version = kApiVersion,
                      .max_players = 1,
                      .truncation_guard = std::nullopt,
                      .may_refuse_start = false,
                      .playback_rates = {}};
  }
  [[nodiscard]] BufferBudgets GetBufferBudgets() const override { return {}; }
  [[nodiscard]] absl::StatusOr<CaptionPreferences> GetCaptionPreferences()
      const override {
    return CaptionPreferences{};
  }
  absl::Status SetCaptionPreferencesObserver(
      std::shared_ptr<CaptionPreferencesObserver> observer) override {
    static_cast<void>(observer);
    return absl::OkStatus();
  }
  absl::StatusOr<std::unique_ptr<Player>> CreatePlayer(
      PlayerConfig config,
      std::shared_ptr<PlayerCallbacks> callbacks) override {
    static_cast<void>(config);
    static_cast<void>(callbacks);
    return absl::UnimplementedError("not used");
  }
  absl::Status SetMemoryPressureObserver(
      std::shared_ptr<MemoryPressureObserver> observer) override {
    static_cast<void>(observer);
    return absl::OkStatus();
  }
  absl::StatusOr<DecodingCapability> QueryDecoding(
      const CapabilityRequest& request) const override {
    static_cast<void>(request);
    DecodingCapability result;
    result.supported = true;
    return result;
  }
  absl::StatusOr<bool> CanChangeType(const StreamConfig& from,
                                     const StreamConfig& to) const override {
    static_cast<void>(from);
    static_cast<void>(to);
    return can_change_type;
  }
  absl::StatusOr<std::vector<DecoderCandidate>> GetDecoderCandidates(
      StreamType type) const override {
    if (type != StreamType::kVideo && type != StreamType::kAudio) {
      return std::vector<DecoderCandidate>{};
    }
    return std::vector<DecoderCandidate>{
        {.name =
             type == StreamType::kVideo ? "synthetic.video" : "synthetic.audio",
         .kind = DecoderKind::kBundledSoftware,
         .output = DecoderOutput::kCpuBuffer,
         .secure = false,
         .codecs = {type == StreamType::kVideo ? CodecId::kH264
                                               : CodecId::kAac},
         .max_width = 0,
         .max_height = 0,
         .quirks = {}}};
  }
  absl::StatusOr<std::unique_ptr<Decoder>> CreateDecoder(
      const DecoderCandidate& candidate, StreamConfig config, SeekTicket ticket,
      std::shared_ptr<DecoderCallbacks> callbacks) override {
    static_cast<void>(candidate);
    return std::unique_ptr<Decoder>(
        new SyntheticDecoder(std::move(config), ticket, std::move(callbacks),
                             control_, stamped_frames, live_frames));
  }
  absl::StatusOr<std::unique_ptr<VideoSink>> CreateVideoSink(
      OutputMode mode) override {
    if (mode != OutputMode::kTexture) {
      return absl::UnimplementedError("unsupported output mode");
    }
    return std::unique_ptr<VideoSink>(
        std::make_unique<TestVideoSink>(&frames, &display, &video_sink));
  }
  absl::StatusOr<std::unique_ptr<AudioSink>> CreateAudioSink() override {
    auto* const slot =
        audio_sinks_created_++ == 0 ? &audio : &extra_audio.emplace_back();
    return std::unique_ptr<AudioSink>(
        std::make_unique<TestAudioSink>(slot, &latency, &audio_stop));
  }
  absl::StatusOr<std::vector<float>> ConvertAudio(
      const StreamConfig& stream, const DecodedAudioBuffer& buffer) override {
    static_cast<void>(stream);
    const double stretch = stretch_audio ? 1.0 / audio_rate : 1.0;
    return std::vector<float>(
        static_cast<size_t>(
            std::llround(static_cast<double>(buffer.frame_count) * stretch)) *
            2U,
        0.25F);
  }
  absl::StatusOr<ConvertedAudioBlock> ConvertAudioBlock(
      const StreamConfig& stream, const DecodedAudioBuffer& buffer) override {
    if (!hold_back_audio) {
      return ReferenceAudioConverterProvider::ConvertAudioBlock(stream, buffer);
    }
    auto samples = ConvertAudio(stream, buffer);
    if (!samples.ok()) {
      return samples.status();
    }
    const TimeDelta duration = TimeDelta::FromMicroseconds(
        static_cast<int64_t>(buffer.frame_count) * 1'000'000 / 48000);
    if (!held_audio.has_value()) {
      held_audio =
          ConvertedAudioBlock{.samples = std::move(*samples),
                              .content_start = buffer.presentation_time,
                              .content_duration = duration};
      return ConvertedAudioBlock{.samples = {},
                                 .content_start = MediaTime::Unknown(),
                                 .content_duration = TimeDelta::Zero()};
    }
    ConvertedAudioBlock block = std::move(*held_audio);
    held_audio.reset();
    block.samples.insert(block.samples.end(), samples->begin(), samples->end());
    block.content_duration = block.content_duration + duration;
    return block;
  }
  absl::StatusOr<ConvertedAudioBlock> DrainAudio(const StreamConfig& stream,
                                                 AudioDrainMode mode) override {
    static_cast<void>(stream);
    static_cast<void>(mode);
    ConvertedAudioBlock block = held_audio.value_or(
        ConvertedAudioBlock{.samples = {},
                            .content_start = MediaTime::Unknown(),
                            .content_duration = TimeDelta::Zero()});
    held_audio.reset();
    return block;
  }
  absl::Status SetAudioVolume(double volume) override {
    static_cast<void>(volume);
    return absl::OkStatus();
  }
  absl::Status SetAudioRate(double rate) override {
    audio_rate = rate;
    return absl::OkStatus();
  }
  absl::Status SetAudioPreservesPitch(bool preserves_pitch) override {
    static_cast<void>(preserves_pitch);
    return absl::OkStatus();
  }
  absl::Status ConfigureAudioRateRange(double minimum_rate,
                                       double maximum_rate) override {
    static_cast<void>(minimum_rate);
    static_cast<void>(maximum_rate);
    return absl::OkStatus();
  }
  void ResetAudioConverters() override {}
  absl::StatusOr<std::shared_ptr<ControlTaskRunner>> CreateTaskRunner(
      TaskPriority priority, BlockingPolicy blocking) override {
    static_cast<void>(priority);
    static_cast<void>(blocking);
    return control_;
  }
  absl::StatusOr<std::shared_ptr<HttpTransport>> GetHttpTransport() override {
    return absl::UnimplementedError("not used");
  }
  [[nodiscard]] std::vector<std::shared_ptr<ByteStreamProvider>>
  ByteStreamProviders() const override {
    return {};
  }
  [[nodiscard]] std::vector<std::shared_ptr<ElementaryStreamProvider>>
  ElementaryStreamProviders() const override {
    return {};
  }
  absl::StatusOr<FallbackProbe> ProbeFallbackDemuxer(
      std::span<const uint8_t> window,
      std::string_view name_hint) const override {
    static_cast<void>(window);
    static_cast<void>(name_hint);
    return absl::UnimplementedError("not used");
  }
  absl::StatusOr<std::unique_ptr<FallbackDemuxer>> OpenFallbackDemuxer(
      FallbackDemuxerRequest request,
      std::shared_ptr<FallbackByteSource> source,
      std::shared_ptr<FallbackDemuxerCallbacks> callbacks) override {
    static_cast<void>(request);
    static_cast<void>(source);
    static_cast<void>(callbacks);
    return absl::UnimplementedError("not used");
  }
  absl::Status Log(LogLevel level, std::string_view redacted_message) override {
    static_cast<void>(level);
    static_cast<void>(redacted_message);
    return absl::OkStatus();
  }

  std::shared_ptr<VideoFrameSource> frames;
  DisplayBox display;
  VideoSinkLog video_sink;
  absl::Status audio_stop;
  bool can_change_type = false;
  std::shared_ptr<AudioSource> audio;
  std::deque<std::shared_ptr<AudioSource>> extra_audio;
  bool stamped_frames = false;
  std::shared_ptr<LiveFrames> live_frames;
  bool stretch_audio = false;
  bool hold_back_audio = false;
  std::optional<ConvertedAudioBlock> held_audio;
  double audio_rate = 1.0;
  TimeDelta latency = TimeDelta::FromMilliseconds(25);

 private:
  size_t audio_sinks_created_ = 0;
  std::shared_ptr<ControlTaskRunner> control_;
};

class CollectingRecorder final : public EvidenceRecorder {
 public:
  void Record(const EvidenceRecord& record) noexcept override {
    const std::scoped_lock lock(mutex_);
    records_.push_back(record);
  }

  [[nodiscard]] int64_t NowNs() const noexcept override { return 0; }

  void MarkStateEvent() {
    const std::scoped_lock lock(mutex_);
    state_event_marks_.push_back(records_.size());
  }

  [[nodiscard]] std::vector<EvidenceRecord> Records() const {
    const std::scoped_lock lock(mutex_);
    return records_;
  }

  [[nodiscard]] std::vector<EvidenceRecord> Of(
      std::initializer_list<EvidenceKind> kinds) const {
    std::vector<EvidenceRecord> result;
    for (const EvidenceRecord& record : Records()) {
      if (std::ranges::find(kinds, record.kind) != kinds.end()) {
        result.push_back(record);
      }
    }
    return result;
  }

  [[nodiscard]] std::vector<size_t> StateEventMarks() const {
    const std::scoped_lock lock(mutex_);
    return state_event_marks_;
  }

 private:
  mutable std::mutex mutex_;
  std::vector<EvidenceRecord> records_;
  std::vector<size_t> state_event_marks_;
};

class Events final : public PlayerCallbacks {
 public:
  absl::Status OnEvent(PlayerEvent event) override {
    if (marks != nullptr &&
        std::holds_alternative<StateChanged>(event.detail)) {
      marks->MarkStateEvent();
    }
    events.push_back(std::move(event));
    return absl::OkStatus();
  }
  std::vector<PlayerEvent> events;
  CollectingRecorder* marks = nullptr;
};

StreamConfig VideoConfig() {
  StreamConfig config;
  config.info.track_id = 7;
  config.info.codec = CodecId::kH264;
  config.info.codec_string = "avc1.64001e";
  config.info.time_base = Rational::Of(1, 90000);
  config.info.format = VideoInfo{.coded_width = 2,
                                 .coded_height = 2,
                                 .display_width = 2,
                                 .display_height = 2,
                                 .sample_aspect_ratio = Rational::Of(1, 1),
                                 .frame_rate = Rational{},
                                 .color = ColorSpace{},
                                 .hdr_static_metadata = HdrStaticMetadata{},
                                 .dolby_vision = std::nullopt};
  return config;
}

StreamConfig AudioConfig(uint32_t track_id = 8) {
  StreamConfig config;
  config.info.track_id = track_id;
  config.info.codec = CodecId::kAac;
  config.info.codec_string = "mp4a.40.2";
  config.info.time_base = Rational::Of(1, 48000);
  config.info.format = AudioInfo{.sample_rate = 48000,
                                 .channel_count = 2,
                                 .channel_mask = 0,
                                 .sample_format = SampleFormat::kF32};
  return config;
}

}

TEST(ReferencePlayerTest, DecodesSyntheticSampleAndRetainsCurrentFrame) {
  umbra::base::TestTaskEnvironment environment;
  auto control = std::make_shared<conformance::ControlRunnerAdapter>(
      environment.CreateSequencedTaskRunner(
          umbra::base::TaskPriority::kControl));
  SyntheticPort port(control);
  auto events = std::make_shared<Events>();
  PlayerConfig config;
  config.streams = {VideoConfig()};
  std::unique_ptr<Player> player;
  ASSERT_TRUE(control
                  ->PostTask(
                      [&] {
                        auto result = CreateReferencePlayer(config, events,
                                                            port, control);
                        ASSERT_TRUE(result.ok()) << result.status();
                        player = std::move(*result);
                      },
                      absl::ZeroDuration())
                  .ok());
  environment.RunUntilIdle();
  ASSERT_NE(player, nullptr);
  ASSERT_TRUE(
      control
          ->PostTask([&] { EXPECT_TRUE(player->SetPlaybackRate(1).ok()); },
                     absl::ZeroDuration())
          .ok());
  environment.RunUntilIdle();
  const auto needs =
      std::ranges::find_if(events->events, [](const auto& event) {
        return std::holds_alternative<NeedsData>(event.detail);
      });
  ASSERT_NE(needs, events->events.end());
  const std::array<uint8_t, 5> bytes{0, 0, 1, 0x65, 0x80};
  EncodedSample sample;
  sample.track_id = 7;
  sample.data = SharedBytes::Copy(bytes);
  sample.pts = {.value = 90000, .time_base = Rational::Of(1, 90000)};
  sample.key_frame = true;
  ASSERT_TRUE(control
                  ->PostTask(
                      [&] {
                        EXPECT_TRUE(
                            player->WriteSamples(1, 7, {&sample, 1}).ok());
                      },
                      absl::ZeroDuration())
                  .ok());
  environment.RunUntilIdle();
  ASSERT_TRUE(control
                  ->PostTask(
                      [&] {
                        auto snapshot = player->GetSnapshot();
                        ASSERT_TRUE(snapshot.ok()) << snapshot.status();
                        EXPECT_EQ(snapshot->frames.decoded, 1U);
                        auto frame = player->GetCurrentFrame(7);
                        ASSERT_TRUE(frame.ok()) << frame.status();
                        ASSERT_TRUE(frame->has_value());
                        EXPECT_EQ((*frame)->presentation_time,
                                  MediaTime::FromSeconds(1));
                        EXPECT_NE((*frame)->storage, nullptr);
                        EXPECT_TRUE(player->Stop().ok());
                      },
                      absl::ZeroDuration())
                  .ok());
  environment.RunUntilIdle();
}

TEST(ReferencePlayerTest, RemovesLateFramesBeforeAnEarlyFrameOnlyOnce) {
  umbra::base::TestTaskEnvironment environment;
  auto control = std::make_shared<conformance::ControlRunnerAdapter>(
      environment.CreateSequencedTaskRunner(
          umbra::base::TaskPriority::kControl));
  SyntheticPort port(control);
  auto events = std::make_shared<Events>();
  PlayerConfig config;
  config.streams = {VideoConfig()};
  std::unique_ptr<Player> player;
  ASSERT_TRUE(control
                  ->PostTask(
                      [&] {
                        auto result = CreateReferencePlayer(config, events,
                                                            port, control);
                        ASSERT_TRUE(result.ok()) << result.status();
                        player = std::move(*result);
                        EXPECT_TRUE(player->SetPlaybackRate(1).ok());
                      },
                      absl::ZeroDuration())
                  .ok());
  environment.RunUntilIdle();
  ASSERT_NE(player, nullptr);
  ASSERT_NE(port.frames, nullptr);

  const std::array<uint8_t, 5> bytes{0, 0, 1, 0x65, 0x80};
  std::array<EncodedSample, 2> samples;
  for (auto& sample : samples) {
    sample.track_id = 7;
    sample.data = SharedBytes::Copy(bytes);
    sample.key_frame = true;
  }
  samples[0].pts = {.value = 0, .time_base = Rational::Of(1, 90000)};
  samples[1].pts = {.value = 90000, .time_base = Rational::Of(1, 90000)};
  ASSERT_TRUE(
      control
          ->PostTask(
              [&] { EXPECT_TRUE(player->WriteSamples(1, 7, samples).ok()); },
              absl::ZeroDuration())
          .ok());
  environment.RunUntilIdle();

  EXPECT_FALSE(
      port.frames->TakeDueFrame(MediaTime::FromMilliseconds(100)).has_value());
  EXPECT_FALSE(
      port.frames->TakeDueFrame(MediaTime::FromMilliseconds(100)).has_value());
  ASSERT_TRUE(control
                  ->PostTask(
                      [&] {
                        auto snapshot = player->GetSnapshot();
                        ASSERT_TRUE(snapshot.ok()) << snapshot.status();
                        EXPECT_EQ(snapshot->frames.dropped, 1U);
                      },
                      absl::ZeroDuration())
                  .ok());
  environment.RunUntilIdle();
  auto frame = port.frames->TakeDueFrame(MediaTime::FromSeconds(1));
  ASSERT_TRUE(frame.has_value());
  EXPECT_EQ(frame->presentation_time, MediaTime::FromSeconds(1));
  ASSERT_TRUE(control
                  ->PostTask([&] { EXPECT_TRUE(player->Stop().ok()); },
                             absl::ZeroDuration())
                  .ok());
  environment.RunUntilIdle();
}

TEST(ReferencePlayerTest, InjectedErrorsReachTheCallbacksWithTheCurrentTicket) {
  umbra::base::TestTaskEnvironment environment;
  auto control = std::make_shared<conformance::ControlRunnerAdapter>(
      environment.CreateSequencedTaskRunner(
          umbra::base::TaskPriority::kControl));
  SyntheticPort port(control);
  auto events = std::make_shared<Events>();
  PlayerConfig config;
  config.streams = {VideoConfig()};
  std::unique_ptr<Player> player;
  const auto run = [&](const std::function<void()>& task) {
    ASSERT_TRUE(control->PostTask(task, absl::ZeroDuration()).ok());
    environment.RunUntilIdle();
  };
  run([&] {
    auto result = CreateReferencePlayer(config, events, port, control);
    ASSERT_TRUE(result.ok()) << result.status();
    player = std::move(*result);
  });
  ASSERT_NE(player, nullptr);
  auto* hooks = dynamic_cast<ReferencePlayerTestHooks*>(player.get());
  ASSERT_NE(hooks, nullptr);
  const PortError failure = {.status = absl::DataLossError("corrupt"),
                             .category = PortErrorCategory::kDecode,
                             .recovery = RecoveryHint::kFatal};
  run([&] {
    EXPECT_EQ(hooks->InjectError({}).code(),
              absl::StatusCode::kInvalidArgument);
    ASSERT_TRUE(player->Seek(2, MediaTime::Zero()).ok());
    EXPECT_TRUE(hooks->InjectError(failure).ok());
  });
  const PortError* delivered = nullptr;
  SeekTicket ticket = 0;
  for (const auto& event : events->events) {
    if (const auto* error = std::get_if<PortError>(&event.detail)) {
      delivered = error;
      ticket = event.ticket;
    }
  }
  ASSERT_NE(delivered, nullptr);
  EXPECT_EQ(delivered->status.code(), absl::StatusCode::kDataLoss);
  EXPECT_EQ(delivered->category, PortErrorCategory::kDecode);
  EXPECT_EQ(delivered->recovery, RecoveryHint::kFatal);
  EXPECT_EQ(ticket, 2U);
  run([&] {
    EXPECT_TRUE(player->Stop().ok());
    EXPECT_EQ(hooks->InjectError(failure).code(),
              absl::StatusCode::kFailedPrecondition);
  });
}

namespace {

constexpr size_t kFadeFrames = 240;

bool AllEqual(const std::vector<float>& samples, size_t first, size_t last,
              float value) {
  return std::ranges::all_of(
      std::span<const float>(samples).subspan(first, last - first),
      [value](float sample) { return sample == value; });
}

}

class ReferenceAudioPlayerTest : public testing::Test {
 protected:
  static constexpr SeekTicket kTicket = 1;
  static constexpr uint32_t kAudioTrack = 8;
  static constexpr uint32_t kVideoTrack = 7;

  ReferenceAudioPlayerTest()
      : control_(std::make_shared<conformance::ControlRunnerAdapter>(
            environment_.CreateSequencedTaskRunner(
                umbra::base::TaskPriority::kControl))),
        port_(control_),
        events_(std::make_shared<Events>()) {}

  void Run(const std::function<void()>& task) {
    ASSERT_TRUE(control_->PostTask(task, absl::ZeroDuration()).ok());
    environment_.RunUntilIdle();
  }

  void Create(double rate = 1.0,
              std::function<int64_t()> monotonic_micros = {}) {
    if (!monotonic_micros) {
      monotonic_micros = [this] { return now_us_.load(); };
    }
    PlayerConfig config;
    config.streams = streams_;
    config.sync = sync_;
    config.display = display_;
    config.decoder = decoder_;
    config.allow_preroll = allow_preroll_;
    config.evidence = evidence_;
    Run([&] {
      auto result =
          CreateReferencePlayer(config, events_, port_, control_,
                                std::move(monotonic_micros), options_);
      ASSERT_TRUE(result.ok()) << result.status();
      player_ = std::move(*result);
      ASSERT_TRUE(player_->SetPlaybackRate(rate).ok());
    });
    ASSERT_NE(player_, nullptr);
  }

  void WriteVideo(int64_t first_frame, int count, SeekTicket ticket = kTicket) {
    std::vector<EncodedSample> samples(static_cast<size_t>(count));
    const std::array<uint8_t, 5> bytes{0, 0, 1, 0x65, 0x80};
    for (int index = 0; index < count; ++index) {
      auto& sample = samples[static_cast<size_t>(index)];
      sample.track_id = kVideoTrack;
      sample.data = SharedBytes::Copy(bytes);
      sample.pts = {.value = (first_frame + index) * 3000,
                    .time_base = Rational::Of(1, 90000)};
      sample.key_frame = true;
    }
    Run([&] {
      EXPECT_TRUE(player_->WriteSamples(ticket, kVideoTrack, samples).ok());
    });
  }

  [[nodiscard]] bool TryWriteAudio(int64_t first_ms) {
    EncodedSample sample;
    const std::array<uint8_t, 3> bytes{1, 2, 3};
    sample.track_id = kAudioTrack;
    sample.data = SharedBytes::Copy(bytes);
    sample.pts = {.value = first_ms * 48, .time_base = Rational::Of(1, 48000)};
    sample.key_frame = true;
    bool written = false;
    Run([&] {
      written = player_->WriteSamples(kTicket, kAudioTrack, {&sample, 1}).ok();
    });
    return written;
  }

  uint64_t DecodedFrames() {
    uint64_t result = 0;
    Run([&] {
      auto snapshot = player_->GetSnapshot();
      ASSERT_TRUE(snapshot.ok()) << snapshot.status();
      result = snapshot->frames.decoded;
    });
    return result;
  }

  uint64_t DroppedFrames() {
    uint64_t result = 0;
    Run([&] {
      auto snapshot = player_->GetSnapshot();
      ASSERT_TRUE(snapshot.ok()) << snapshot.status();
      result = snapshot->frames.dropped;
    });
    return result;
  }

  void WriteAudio(int64_t first_ms, int count, SeekTicket ticket = kTicket) {
    std::vector<EncodedSample> samples(static_cast<size_t>(count));
    const std::array<uint8_t, 3> bytes{1, 2, 3};
    for (int index = 0; index < count; ++index) {
      samples[static_cast<size_t>(index)].track_id = kAudioTrack;
      samples[static_cast<size_t>(index)].data = SharedBytes::Copy(bytes);
      samples[static_cast<size_t>(index)].pts = {
          .value = (first_ms + (static_cast<int64_t>(index) * 100)) * 48,
          .time_base = Rational::Of(1, 48000)};
      samples[static_cast<size_t>(index)].key_frame = true;
    }
    Run([&] {
      EXPECT_TRUE(player_->WriteSamples(ticket, kAudioTrack, samples).ok());
    });
  }

  [[nodiscard]] static size_t ReadFramesFrom(
      const std::shared_ptr<AudioSource>& source, size_t frames) {
    EXPECT_NE(source, nullptr);
    std::vector<uint8_t> bytes(frames * 2 * sizeof(float));
    return source->Read(bytes) / (2 * sizeof(float));
  }

  [[nodiscard]] bool TryWriteVideo(int64_t frame, SeekTicket ticket = kTicket) {
    EncodedSample sample;
    const std::array<uint8_t, 5> bytes{0, 0, 1, 0x65, 0x80};
    sample.track_id = kVideoTrack;
    sample.data = SharedBytes::Copy(bytes);
    sample.pts = {.value = frame * 3000, .time_base = Rational::Of(1, 90000)};
    sample.key_frame = true;
    bool written = false;
    Run([&] {
      written = player_->WriteSamples(ticket, kVideoTrack, {&sample, 1}).ok();
    });
    return written;
  }

  [[nodiscard]] bool TryEnd(uint32_t track) {
    bool ended = false;
    Run([&] { ended = player_->EndOfStream(kTicket, track).ok(); });
    return ended;
  }

  int FeedAudio(int64_t first_ms, int samples, SeekTicket ticket = kTicket) {
    return FeedAudioTo(kAudioTrack, first_ms, samples, ticket);
  }

  int FeedAudioTo(uint32_t track, int64_t first_ms, int samples,
                  SeekTicket ticket = kTicket) {
    int written = 0;
    while (written < samples) {
      EncodedSample sample;
      const std::array<uint8_t, 3> bytes{1, 2, 3};
      sample.track_id = track;
      sample.data = SharedBytes::Copy(bytes);
      sample.pts = {
          .value = (first_ms + (static_cast<int64_t>(written) * 100)) * 48,
          .time_base = Rational::Of(1, 48000)};
      sample.key_frame = true;
      bool ok = false;
      Run([&] {
        ok = player_->WriteSamples(ticket, track, {&sample, 1}).ok();
      });
      if (!ok) {
        break;
      }
      ++written;
    }
    return written;
  }

  int FeedVideo(int64_t first_frame, int frames, SeekTicket ticket = kTicket) {
    int written = 0;
    while (written < frames && TryWriteVideo(first_frame + written, ticket)) {
      ++written;
    }
    return written;
  }

  size_t PlayAudioClip(int samples) {
    int fed = 0;
    size_t total = 0;
    for (int step = 0; step < (samples * 6) + 100; ++step) {
      fed += FeedAudio(static_cast<int64_t>(fed) * 100, samples - fed);
      total += ReadFrames(960);
      Advance(20);
      environment_.FastForwardBy(absl::Milliseconds(20));
    }
    EXPECT_EQ(fed, samples);
    return total;
  }

  void WriteAudioSeconds(int64_t first_ms, int tenths) {
    for (int index = 0; index < tenths; index += 2) {
      WriteAudio(first_ms + (static_cast<int64_t>(index) * 100),
                 std::min(2, tenths - index));
    }
  }

  size_t ReadSilentFrames(size_t limit) {
    size_t silent = 0;
    while (silent <= limit) {
      const std::vector<float> left = ReadLeftChannel(480);
      for (const float sample : left) {
        if (sample != 0.0F) {
          return silent;
        }
        ++silent;
      }
      Advance(10);
      environment_.FastForwardBy(absl::Milliseconds(10));
      static_cast<void>(MediaTimeNow());
    }
    return silent;
  }

  [[nodiscard]] size_t ReadFrames(size_t frames) const {
    EXPECT_NE(port_.audio, nullptr);
    std::vector<uint8_t> bytes(frames * 2 * sizeof(float));
    return port_.audio->Read(bytes) / (2 * sizeof(float));
  }

  [[nodiscard]] std::vector<float> ReadLeftChannel(size_t frames) const {
    EXPECT_NE(port_.audio, nullptr);
    std::vector<float> samples(frames * 2, -1.0F);
    const size_t read =
        port_.audio->Read({reinterpret_cast<uint8_t*>(samples.data()),
                           samples.size() * sizeof(float)});
    std::vector<float> left(read / (2 * sizeof(float)));
    for (size_t frame = 0; frame < left.size(); ++frame) {
      left[frame] = samples[frame * 2];
    }
    return left;
  }

  MediaTime MediaTimeNow() {
    MediaTime result = MediaTime::Unknown();
    Run([&] {
      auto snapshot = player_->GetSnapshot();
      ASSERT_TRUE(snapshot.ok()) << snapshot.status();
      result = snapshot->media_time;
    });
    return result;
  }

  size_t CountEvents(PlayerState state) const {
    return static_cast<size_t>(
        std::ranges::count_if(events_->events, [state](const auto& event) {
          const auto* changed = std::get_if<StateChanged>(&event.detail);
          return changed != nullptr && changed->state == state;
        }));
  }

  size_t CountGrants() const {
    return static_cast<size_t>(
        std::ranges::count_if(events_->events, [](const auto& event) {
          return std::holds_alternative<NeedsData>(event.detail);
        }));
  }

  void Advance(int64_t milliseconds) { now_us_ += milliseconds * 1000; }

  void Stop() {
    Run([&] { EXPECT_TRUE(player_->Stop().ok()); });
  }

  umbra::base::TestTaskEnvironment environment_;
  std::shared_ptr<conformance::ControlRunnerAdapter> control_;
  SyntheticPort port_;
  std::shared_ptr<Events> events_;
  std::unique_ptr<Player> player_;
  std::atomic<int64_t> now_us_{0};
  std::shared_ptr<EvidenceRecorder> evidence_;
  ReferencePlayerOptions options_;
  bool allow_preroll_ = false;
  std::vector<StreamConfig> streams_ = {AudioConfig()};
  SyncSettings sync_;
  DisplaySettings display_;
  DecoderSettings decoder_;
};

TEST_F(ReferenceAudioPlayerTest, MediaTimeFollowsTheAudioActuallyConsumed) {
  Create();
  WriteAudioSeconds(0, 10);
  Advance(100);
  MediaTime previous = MediaTime::Zero();
  const int64_t read_started_ms = 100;
  for (int step = 0; step < 90; ++step) {
    ASSERT_EQ(ReadFrames(480), 480U);
    const MediaTime time = MediaTimeNow();
    EXPECT_GE(time, previous);
    previous = time;
    Advance(10);
  }
  Advance(0);
  const int64_t elapsed_ms = (now_us_ / 1000);
  const int64_t audio_ms = (elapsed_ms - read_started_ms) - 10;
  const int64_t audible_ms = audio_ms - 25;
  EXPECT_NEAR(static_cast<double>(previous.InMicroseconds()) / 1000.0,
              static_cast<double>(audible_ms), 10.0);
  EXPECT_LT(previous.InMicroseconds() / 1000, elapsed_ms - 50);
  Stop();
}

TEST_F(ReferenceAudioPlayerTest, CompensatesForOutputDelayAtDoubleSpeed) {
  port_.latency = TimeDelta::FromMilliseconds(120);
  port_.stretch_audio = true;
  sync_.audio_offset_ms = 30;
  Create(2.0);
  WriteAudio(500, 2);
  Advance(100);
  ASSERT_EQ(ReadFrames(480), 480U);
  EXPECT_EQ(MediaTimeNow(), MediaTime::FromMilliseconds(200));
  Stop();
}

TEST_F(ReferenceAudioPlayerTest,
       QueuedAudioKeepsItsRateWhenThePlaybackRateChanges) {
  port_.latency = TimeDelta::FromMilliseconds(120);
  port_.stretch_audio = true;
  Create(2.0);
  WriteAudio(440, 2);
  Advance(100);
  const auto expect_media_ms = [&](double expected_ms) {
    EXPECT_NEAR(static_cast<double>(MediaTimeNow().InMicroseconds()) / 1000.0,
                expected_ms, 1.0)
        << now_us_.load();
  };
  ASSERT_EQ(ReadFrames(480), 480U);
  expect_media_ms(440 - 240);
  Advance(5);
  Run([&] { ASSERT_TRUE(player_->SetPlaybackRate(0.5).ok()); });
  WriteAudio(640, 1);
  Advance(5);
  ASSERT_EQ(ReadFrames(480), 480U);
  expect_media_ms(460 - 240);
  MediaTime previous = MediaTimeNow();
  for (int step = 2; step < 26; ++step) {
    Advance(10);
    ASSERT_EQ(ReadFrames(480), 480U);
    const MediaTime time = MediaTimeNow();
    EXPECT_GE(time, previous);
    previous = time;
    const auto read_ms = (static_cast<double>(now_us_.load()) / 1000.0) - 120.0;
    expect_media_ms(read_ms < 200 ? 440 + (2.0 * (read_ms - 100))
                                  : 640 + (0.5 * (read_ms - 200)));
  }
  Stop();
}

TEST_F(ReferenceAudioPlayerTest, HoldsMediaTimeWhileTheSinkIsStarved) {
  Create();
  WriteAudio(0, 2);
  Advance(100);
  for (int step = 0; step < 20; ++step) {
    ASSERT_EQ(ReadFrames(480), 480U);
    static_cast<void>(MediaTimeNow());
    Advance(10);
  }
  EXPECT_EQ(ReadFrames(480), 0U);
  const MediaTime held = MediaTimeNow();
  Advance(250);
  EXPECT_EQ(ReadFrames(480), 0U);
  EXPECT_EQ(MediaTimeNow(), held);
  Advance(250);
  EXPECT_EQ(MediaTimeNow(), held);

  WriteAudio(200, 2);
  ASSERT_EQ(ReadFrames(480), 480U);
  const MediaTime resumed = MediaTimeNow();
  EXPECT_GE(resumed, held);
  EXPECT_LT(resumed, held + TimeDelta::FromMilliseconds(100));
  Stop();
}

TEST_F(ReferenceAudioPlayerTest, UsesTheMonotonicClockOutsideTheAudibleRange) {
  Create(8.0);
  WriteAudio(0, 2);
  ASSERT_EQ(ReadFrames(480), 480U);
  Advance(500);
  EXPECT_EQ(MediaTimeNow(), MediaTime::FromSeconds(4));
  Stop();
}

TEST_F(ReferenceAudioPlayerTest,
       StaysAtTheStartPositionWhileTheSinkHasNoAudio) {
  Create();
  EXPECT_EQ(ReadFrames(480), 0U);
  EXPECT_EQ(MediaTimeNow(), MediaTime::Zero());
  Advance(300);
  EXPECT_EQ(MediaTimeNow(), MediaTime::Zero());
  WriteAudio(0, 2);
  Advance(20);
  ASSERT_EQ(ReadFrames(480), 480U);
  Advance(10);
  EXPECT_LT(MediaTimeNow(), MediaTime::FromMilliseconds(40));
  Stop();
}

TEST_F(ReferenceAudioPlayerTest, DeviceLatencyFiltersALateCallback) {
  port_.latency = TimeDelta::Zero();
  Create();
  WriteAudioSeconds(0, 10);
  ASSERT_EQ(ReadFrames(4'800), 4'800U);
  const MediaTime start = MediaTimeNow();
  Advance(130);
  ASSERT_EQ(ReadFrames(4'800), 4'800U);
  static_cast<void>(MediaTimeNow());
  Advance(70);
  const TimeDelta elapsed = MediaTimeNow() - start;
  EXPECT_LT(elapsed, TimeDelta::FromMilliseconds(200));
  EXPECT_GE(elapsed, TimeDelta::FromMicroseconds(199'500));
  ASSERT_EQ(ReadFrames(4'800), 4'800U);
  static_cast<void>(MediaTimeNow());
  Advance(100);
  EXPECT_EQ(MediaTimeNow() - start, TimeDelta::FromMilliseconds(300));
  Stop();
}

TEST_F(ReferenceAudioPlayerTest, SlewsTheClockWhenTheOutputLatencyChanges) {
  Create();
  WriteAudioSeconds(0, 10);
  Advance(100);
  for (int step = 0; step < 40; ++step) {
    ASSERT_EQ(ReadFrames(480), 480U);
    static_cast<void>(MediaTimeNow());
    Advance(10);
  }
  const MediaTime before = MediaTimeNow();
  port_.latency = TimeDelta::FromMilliseconds(225);
  MediaTime previous = before;
  for (int step = 0; step < 60; ++step) {
    ASSERT_EQ(ReadFrames(480), 480U);
    const MediaTime time = MediaTimeNow();
    EXPECT_GE(time, previous);
    previous = time;
    Advance(10);
  }
  const int64_t elapsed_ms = 600;
  EXPECT_LT(previous - before, TimeDelta::FromMilliseconds(elapsed_ms - 150));
  Stop();
}

TEST_F(ReferenceAudioPlayerTest, PausingStopsConsumingAudioAndResumeContinues) {
  Create();
  WriteAudio(0, 2);
  ASSERT_EQ(ReadFrames(480), 480U);
  Run([&] { ASSERT_TRUE(player_->SetPlaybackRate(0).ok()); });
  const size_t faded = ReadFrames(4800);
  EXPECT_LE(faded, 250U);
  EXPECT_EQ(ReadFrames(480), 0U);
  EXPECT_EQ(ReadFrames(480), 0U);
  Run([&] { ASSERT_TRUE(player_->SetPlaybackRate(1).ok()); });
  EXPECT_EQ(ReadFrames(480), 480U);
  Stop();
}

TEST_F(ReferenceAudioPlayerTest, DefersEndOfStreamUntilTheSinkDrainsTheAudio) {
  Create();
  WriteAudio(0, 2);
  ASSERT_EQ(ReadFrames(480), 480U);
  Run([&] { EXPECT_TRUE(player_->EndOfStream(kTicket, kAudioTrack).ok()); });
  environment_.FastForwardBy(absl::Milliseconds(100));
  EXPECT_EQ(CountEvents(PlayerState::kEndOfStream), 0U);
  while (ReadFrames(480) > 0) {
  }
  environment_.FastForwardBy(absl::Milliseconds(20));
  EXPECT_EQ(CountEvents(PlayerState::kEndOfStream), 0U);
  Advance(400);
  environment_.FastForwardBy(absl::Milliseconds(20));
  EXPECT_EQ(CountEvents(PlayerState::kEndOfStream), 2U);
  EXPECT_GE(MediaTimeNow(), MediaTime::FromMilliseconds(200));
  Stop();
}
TEST_F(ReferenceAudioPlayerTest, APausedPlayerHoldingTheTailDoesNotEnd) {
  allow_preroll_ = true;
  Create(0.0);
  WriteAudio(0, 2);
  Run([&] { EXPECT_TRUE(player_->EndOfStream(kTicket, kAudioTrack).ok()); });
  Advance(2000);
  environment_.FastForwardBy(absl::Milliseconds(100));
  EXPECT_EQ(CountEvents(PlayerState::kReady), 1U);
  EXPECT_EQ(CountEvents(PlayerState::kEndOfStream), 0U);
  EXPECT_EQ(MediaTimeNow(), MediaTime::Zero());
  Stop();
}
TEST_F(ReferenceAudioPlayerTest, GrantsAudioOnlyWhileASecondIsBuffered) {
  Create();
  WriteAudio(0, 2);
  const int fed = FeedAudio(200, 80);
  EXPECT_GE(fed, 8 - 1);
  EXPECT_LE(fed, 8 + 2);
  const size_t grants = CountGrants();
  environment_.FastForwardBy(absl::Milliseconds(100));
  EXPECT_EQ(CountGrants(), grants);
  EXPECT_EQ(ReadFrames(9600), 9600U);
  Advance(200);
  environment_.FastForwardBy(absl::Milliseconds(20));
  EXPECT_GT(CountGrants(), grants);
  Stop();
}

TEST_F(ReferenceAudioPlayerTest, PacesAudioInputBySinkConsumptionWithoutLoss) {
  Create();
  const size_t total = PlayAudioClip(60);
  EXPECT_EQ(total, size_t{6} * 48'000);
  Stop();
}
TEST_F(ReferenceAudioPlayerTest, KeepsTheOutputLayoutAcrossAChannelChange) {
  port_.can_change_type = true;
  Create();
  StreamConfig mono = AudioConfig();
  std::get<AudioInfo>(mono.info.format).channel_count = 1;
  EncodedSample changed;
  const std::array<uint8_t, 3> bytes{1, 2, 3};
  changed.track_id = kAudioTrack;
  changed.data = SharedBytes::Copy(bytes);
  changed.pts = {.value = 0, .time_base = Rational::Of(1, 48000)};
  changed.key_frame = true;
  changed.config_change = std::make_shared<const StreamInfo>(mono.info);
  Run([&] {
    EXPECT_TRUE(
        player_->WriteSamples(kTicket, kAudioTrack, {&changed, 1}).ok());
  });
  constexpr int kSamples = 20;
  int fed = 1;
  size_t total = 0;
  for (int step = 0; step < (kSamples * 6) + 100; ++step) {
    fed += FeedAudio(static_cast<int64_t>(fed) * 100, kSamples - fed);
    total += ReadFrames(960);
    Advance(20);
    environment_.FastForwardBy(absl::Milliseconds(20));
  }
  EXPECT_EQ(fed, kSamples);
  EXPECT_EQ(total, size_t{2} * 48'000);
  Stop();
}

TEST_F(ReferenceAudioPlayerTest, PrerollStopsAtTheWatermarkWhilePaused) {
  allow_preroll_ = true;
  Create(0.0);
  EXPECT_EQ(ReadFrames(480), 0U);
  const int fed = FeedAudio(0, 40);
  EXPECT_GE(fed, 10);
  EXPECT_LE(fed, 12);
  EXPECT_EQ(CountEvents(PlayerState::kReady), 1U);
  EXPECT_EQ(CountEvents(PlayerState::kPresenting), 0U);
  EXPECT_EQ(ReadFrames(480), 0U);
  EXPECT_EQ(MediaTimeNow(), MediaTime::Zero());
  const size_t grants = CountGrants();
  Run([&] { ASSERT_TRUE(player_->SetPlaybackRate(1).ok()); });
  EXPECT_EQ(CountEvents(PlayerState::kPresenting), 1U);
  EXPECT_EQ(ReadFrames(480), 480U);
  environment_.FastForwardBy(absl::Milliseconds(50));
  EXPECT_EQ(CountGrants(), grants);
  Stop();
}
TEST_F(ReferenceAudioPlayerTest, PrerollOfALongClipLosesNoAudio) {
  allow_preroll_ = true;
  Create(0.0);
  EXPECT_EQ(ReadFrames(480), 0U);
  const int prerolled = FeedAudio(0, 120);
  EXPECT_LT(prerolled, 120);
  Run([&] { ASSERT_TRUE(player_->SetPlaybackRate(1).ok()); });
  size_t total = 0;
  int fed = prerolled;
  for (int step = 0; step < 800; ++step) {
    fed += FeedAudio(static_cast<int64_t>(fed) * 100, 120 - fed);
    total += ReadFrames(960);
    Advance(20);
    environment_.FastForwardBy(absl::Milliseconds(20));
  }
  EXPECT_EQ(fed, 120);
  EXPECT_EQ(total, size_t{12'000} * 48);
  EXPECT_EQ(DroppedFrames(), 0U);
  Stop();
}
TEST_F(ReferenceAudioPlayerTest, SeekDiscardsBufferedAudio) {
  Create();
  WriteAudioSeconds(0, 4);
  ASSERT_EQ(ReadFrames(480), 480U);
  Run([&] { ASSERT_TRUE(player_->Seek(2, MediaTime::FromSeconds(30)).ok()); });
  EXPECT_EQ(ReadFrames(480), 0U);
  WriteAudio(30000, 2, 2);
  Advance(10);
  ASSERT_EQ(ReadFrames(480), 480U);
  Advance(10);
  const MediaTime time = MediaTimeNow();
  EXPECT_GE(time, MediaTime::FromSeconds(30));
  EXPECT_LT(time, MediaTime::FromMilliseconds(30100));
  Stop();
}

TEST_F(ReferenceAudioPlayerTest, FillsAGapInTheAudioTimestampsWithSilence) {
  Create();
  WriteAudio(0, 1);
  WriteAudio(300, 1);
  const std::vector<float> left = ReadLeftChannel(19200);
  ASSERT_EQ(left.size(), 19200U);
  EXPECT_TRUE(AllEqual(left, kFadeFrames, 4800, 0.25F));
  EXPECT_TRUE(AllEqual(left, 4800, 14400, 0.0F));
  EXPECT_TRUE(AllEqual(left, 14400, left.size(), 0.25F));
  Stop();
}
TEST_F(ReferenceAudioPlayerTest, ContiguousAudioIsNotPadded) {
  Create();
  WriteAudio(0, 2);
  WriteAudio(200, 1);
  const std::vector<float> left = ReadLeftChannel(14400);
  ASSERT_EQ(left.size(), 14400U);
  EXPECT_TRUE(AllEqual(left, kFadeFrames, left.size(), 0.25F));
  Stop();
}
TEST_F(ReferenceAudioPlayerTest, TheFirstBufferAfterLoadStartsWhereItIs) {
  Create();
  WriteAudio(5000, 2);
  const std::vector<float> left = ReadLeftChannel(14400);
  ASSERT_EQ(left.size(), 9600U);
  EXPECT_TRUE(AllEqual(left, kFadeFrames, left.size(), 0.25F));
  Stop();
}
TEST_F(ReferenceAudioPlayerTest, ASeekPadsLateAudioWithSilenceUpToThePosition) {
  Create();
  Run([&] { ASSERT_TRUE(player_->Seek(2, MediaTime::FromSeconds(30)).ok()); });
  WriteAudio(30200, 1, 2);
  const std::vector<float> left = ReadLeftChannel(19200);
  ASSERT_EQ(left.size(), 14400U);
  EXPECT_TRUE(AllEqual(left, 0, 9600, 0.0F));
  EXPECT_TRUE(AllEqual(left, 9600, left.size(), 0.25F));
  Stop();
}

TEST_F(ReferenceAudioPlayerTest, ASeekTrimsAudioBeforeThePosition) {
  Create();
  Run([&] {
    ASSERT_TRUE(player_->Seek(2, MediaTime::FromMilliseconds(30050)).ok());
  });
  WriteAudio(30000, 2, 2);
  WriteAudio(30200, 1, 2);
  const std::vector<float> left = ReadLeftChannel(19200);
  ASSERT_EQ(left.size(), 12000U);
  EXPECT_TRUE(AllEqual(left, kFadeFrames, left.size(), 0.25F));
  Stop();
}
TEST_F(ReferenceAudioPlayerTest, ASeekTrimsAFrameStraddlingThePositionToIt) {
  Create();
  Run([&] {
    ASSERT_TRUE(player_->Seek(2, MediaTime::FromMilliseconds(30003)).ok());
  });
  WriteAudio(30000, 2, 2);
  WriteAudio(30200, 1, 2);
  const std::vector<float> left = ReadLeftChannel(19200);
  ASSERT_EQ(left.size(), 14256U);
  Stop();
}

TEST_F(ReferenceAudioPlayerTest, ASeekPadsAFrameStartingJustAfterThePosition) {
  Create();
  Run([&] {
    ASSERT_TRUE(player_->Seek(2, MediaTime::FromMilliseconds(30000)).ok());
  });
  WriteAudio(30003, 2, 2);
  WriteAudio(30203, 1, 2);
  const std::vector<float> left = ReadLeftChannel(19200);
  ASSERT_EQ(left.size(), 14400U + 144U);
  Stop();
}

TEST_F(ReferenceAudioPlayerTest, ASeekDropsAudioEntirelyBeforeThePosition) {
  Create();
  Run([&] { ASSERT_TRUE(player_->Seek(2, MediaTime::FromSeconds(30)).ok()); });
  WriteAudio(29800, 2, 2);
  WriteAudio(30000, 2, 2);
  const std::vector<float> left = ReadLeftChannel(19200);
  ASSERT_EQ(left.size(), 9600U);
  Stop();
}

TEST_F(ReferenceAudioPlayerTest, ASeekAlignsEveryAudioTrackIndependently) {
  constexpr uint32_t kSecondAudioTrack = 9;
  streams_ = {AudioConfig(), AudioConfig(kSecondAudioTrack)};
  Create();
  ASSERT_NE(port_.audio, nullptr);
  ASSERT_EQ(port_.extra_audio.size(), 1U);
  Run([&] {
    ASSERT_TRUE(player_->Seek(2, MediaTime::FromMilliseconds(30050)).ok());
  });
  ASSERT_EQ(FeedAudio(30000, 3, 2), 3);
  ASSERT_EQ(FeedAudioTo(kSecondAudioTrack, 30000, 3, 2), 3);
  EXPECT_EQ(ReadFramesFrom(port_.audio, 19200), 12000U);
  EXPECT_EQ(ReadFramesFrom(port_.extra_audio.front(), 19200), 12000U);
  Stop();
}

TEST_F(ReferenceAudioPlayerTest,
       ASeekPadsAndTrimsTracksThatStartAtDifferentTimes) {
  constexpr uint32_t kSecondAudioTrack = 9;
  streams_ = {AudioConfig(), AudioConfig(kSecondAudioTrack)};
  Create();
  Run([&] {
    ASSERT_TRUE(player_->Seek(2, MediaTime::FromMilliseconds(30050)).ok());
  });
  ASSERT_EQ(FeedAudio(30000, 3, 2), 3);
  ASSERT_EQ(FeedAudioTo(kSecondAudioTrack, 30100, 3, 2), 3);
  const std::vector<float> first = ReadLeftChannel(19200);
  EXPECT_EQ(first.size(), 12000U);
  EXPECT_EQ(ReadFramesFrom(port_.extra_audio.front(), 19200), 2400U + 14400U);
  Stop();
}

TEST_F(ReferenceAudioPlayerTest, AudioStartingAfterTheVideoIsLedInBySilence) {
  streams_ = {AudioConfig(), VideoConfig()};
  Create();
  WriteVideo(0, 2);
  WriteAudio(300, 2);
  const std::vector<float> left = ReadLeftChannel(19200);
  ASSERT_EQ(left.size(), 19200U);
  EXPECT_TRUE(AllEqual(left, 0, 14400, 0.0F));
  EXPECT_TRUE(AllEqual(left, 14400 + kFadeFrames, left.size(), 0.25F));
  Stop();
}

TEST_F(ReferenceAudioPlayerTest, ARateChangeAppliesToTheRestOfALeadIn) {
  streams_ = {AudioConfig(), VideoConfig()};
  Create();
  WriteVideo(0, 2);
  WriteAudio(4000, 2);
  Run([&] { ASSERT_TRUE(player_->SetPlaybackRate(2.0).ok()); });
  EXPECT_EQ(ReadSilentFrames(192'000), 24'000U + 84'000U);
  Stop();
}

TEST_F(ReferenceAudioPlayerTest, TheClockRunsThroughALongLeadInWithoutJumping) {
  streams_ = {AudioConfig(), VideoConfig()};
  Create();
  WriteVideo(0, 2);
  WriteAudio(8000, 2);
  MediaTime previous = MediaTimeNow();
  size_t heard = 0;
  for (int step = 0; step < 820; ++step) {
    for (const float sample : ReadLeftChannel(480)) {
      heard += sample == 0.0F ? 0U : 1U;
    }
    Advance(10);
    environment_.FastForwardBy(absl::Milliseconds(10));
    const MediaTime time = MediaTimeNow();
    ASSERT_GE(time, previous) << step;
    ASSERT_LE((time - previous).InMicroseconds(), 40'000) << step;
    previous = time;
    if (step < 790) {
      ASSERT_EQ(heard, 0U) << step;
    }
  }
  EXPECT_GT(heard, 0U);
  EXPECT_GE(previous, MediaTime::FromMilliseconds(8000));
  Stop();
}

TEST_F(ReferenceAudioPlayerTest, AudioWaitsForTheFirstVideoFrameToBePlaced) {
  streams_ = {AudioConfig(), VideoConfig()};
  Create();
  WriteAudio(300, 2);
  EXPECT_EQ(ReadFrames(960), 0U);
  WriteVideo(0, 2);
  const std::vector<float> left = ReadLeftChannel(19200);
  ASSERT_EQ(left.size(), 19200U);
  EXPECT_TRUE(AllEqual(left, 0, 14400, 0.0F));
  Stop();
}

TEST_F(ReferenceAudioPlayerTest, AStreamStartingLateInBothTracksIsNotPadded) {
  streams_ = {AudioConfig(), VideoConfig()};
  Create();
  WriteVideo(150, 2);
  WriteAudio(5000, 2);
  const std::vector<float> left = ReadLeftChannel(14400);
  ASSERT_EQ(left.size(), 9600U);
  EXPECT_TRUE(AllEqual(left, kFadeFrames, left.size(), 0.25F));
  Stop();
}

TEST_F(ReferenceAudioPlayerTest, ASeekFarBeforeTheFirstAudioKeepsTheTimeline) {
  streams_ = {AudioConfig(), VideoConfig()};
  Create();
  Run([&] { ASSERT_TRUE(player_->Seek(2, MediaTime::FromSeconds(1)).ok()); });
  WriteVideo(30, 2, 2);
  WriteAudio(4000, 1, 2);
  EXPECT_EQ(ReadSilentFrames(192'000), 144'000U);
  Stop();
}

TEST_F(ReferenceAudioPlayerTest, ALeadInBeyondTheLimitIsNotPadded) {
  streams_ = {AudioConfig(), VideoConfig()};
  Create();
  WriteVideo(0, 2);
  WriteAudio(61000, 2);
  const std::vector<float> left = ReadLeftChannel(14400);
  ASSERT_EQ(left.size(), 9600U);
  EXPECT_TRUE(AllEqual(left, kFadeFrames, left.size(), 0.25F));
  Stop();
}

TEST_F(ReferenceAudioPlayerTest, SilenceKeepsTheClockOnTheMediaTimeline) {
  Create();
  WriteAudio(0, 1);
  WriteAudio(300, 2);
  Advance(100);
  size_t frames = 0;
  for (int step = 0; step < 50; ++step) {
    frames += ReadLeftChannel(480).size();
    static_cast<void>(MediaTimeNow());
    Advance(10);
  }
  ASSERT_EQ(frames, 24000U);
  const MediaTime time = MediaTimeNow();
  EXPECT_GE(time, MediaTime::FromMilliseconds(400));
  EXPECT_LT(time, MediaTime::FromMilliseconds(520));
  Stop();
}

TEST_F(ReferenceAudioPlayerTest, DelaysTheClockByAPositiveAudioOffset) {
  sync_.audio_offset_ms = 100;
  Create();
  WriteAudioSeconds(0, 10);
  Advance(100);
  for (int step = 0; step < 60; ++step) {
    ASSERT_EQ(ReadFrames(480), 480U);
    static_cast<void>(MediaTimeNow());
    Advance(10);
  }
  const int64_t audio_ms = (now_us_ / 1000) - 100 - 10;
  EXPECT_NEAR(static_cast<double>(MediaTimeNow().InMicroseconds()) / 1000.0,
              static_cast<double>(audio_ms - 25 - 100), 10.0);
  Stop();
}

TEST_F(ReferenceAudioPlayerTest, AdvancesTheClockByANegativeAudioOffset) {
  sync_.audio_offset_ms = -40;
  Create();
  WriteAudioSeconds(0, 10);
  Advance(100);
  for (int step = 0; step < 60; ++step) {
    ASSERT_EQ(ReadFrames(480), 480U);
    static_cast<void>(MediaTimeNow());
    Advance(10);
  }
  const int64_t audio_ms = (now_us_ / 1000) - 100 - 10;
  EXPECT_NEAR(static_cast<double>(MediaTimeNow().InMicroseconds()) / 1000.0,
              static_cast<double>(audio_ms - 25 + 40), 10.0);
  Stop();
}

TEST_F(ReferenceAudioPlayerTest, RejectsOutOfRangeSyncSettings) {
  for (const SyncSettings& sync :
       {SyncSettings{.frame_drop_lateness_percent = -1, .audio_offset_ms = 0},
        SyncSettings{.frame_drop_lateness_percent = 1001, .audio_offset_ms = 0},
        SyncSettings{.frame_drop_lateness_percent = 100,
                     .audio_offset_ms = 10001},
        SyncSettings{.frame_drop_lateness_percent = 100,
                     .audio_offset_ms = -10001}}) {
    PlayerConfig config;
    config.streams = {AudioConfig()};
    config.sync = sync;
    Run([&] {
      auto result = CreateReferencePlayer(config, events_, port_, control_,
                                          [this] { return now_us_.load(); });
      EXPECT_EQ(result.status().code(), absl::StatusCode::kInvalidArgument);
    });
  }
}

TEST_F(ReferenceAudioPlayerTest, VideoOnlyPlaybackFollowsTheSystemClock) {
  streams_ = {VideoConfig()};
  Create();
  ASSERT_NE(port_.frames, nullptr);
  WriteVideo(0, 2);
  MediaTime previous = MediaTime::Zero();
  for (int64_t frame = 0; frame < 90; ++frame) {
    if (frame + 2 < 90) {
      WriteVideo(frame + 2, 1);
    }
    const MediaTime time = MediaTimeNow();
    EXPECT_EQ(time, MediaTime::FromMicroseconds(now_us_));
    EXPECT_GE(time, previous);
    previous = time;
    const auto presented = port_.frames->TakeDueFrame(time);
    ASSERT_TRUE(presented.has_value()) << frame;
    EXPECT_EQ(presented->presentation_time,
              MediaTime::FromMicroseconds((frame * 100'000 + 1) / 3));
    now_us_ += 33'334;
  }
  EXPECT_EQ(DroppedFrames(), 0U);
  Stop();
}
TEST_F(ReferenceAudioPlayerTest, ASlowVideoDecoderDropsFramesButNotAudio) {
  streams_ = {AudioConfig(), VideoConfig()};
  Create();
  ASSERT_NE(port_.frames, nullptr);
  ASSERT_NE(port_.audio, nullptr);
  int64_t next_audio_ms = 0;
  for (int index = 0; index < 8; ++index) {
    ASSERT_TRUE(TryWriteAudio(next_audio_ms));
    next_audio_ms += 100;
  }
  WriteVideo(0, 2);
  int64_t next_frame = 2;
  Advance(100);
  int64_t last_presented_us = -1;
  uint64_t presented_frames = 0;
  MediaTime previous = MediaTime::Zero();
  for (int step = 1; step < 150; ++step) {
    ASSERT_EQ(ReadFrames(480), 480U) << step;
    if (step % 15 == 0) {
      WriteVideo(next_frame, 2);
      next_frame += 2;
    }
    const MediaTime time = MediaTimeNow();
    EXPECT_GE(time, previous);
    previous = time;
    const auto frame = port_.frames->TakeDueFrame(time);
    if (frame.has_value()) {
      EXPECT_GT(frame->presentation_time.InMicroseconds(), last_presented_us);
      last_presented_us = frame->presentation_time.InMicroseconds();
      ++presented_frames;
    }
    Advance(10);
    environment_.FastForwardBy(absl::Milliseconds(10));
    if (step % 10 == 9) {
      ASSERT_TRUE(TryWriteAudio(next_audio_ms)) << step;
      next_audio_ms += 100;
    }
  }
  EXPECT_GT(DroppedFrames(), 0U);
  EXPECT_GT(presented_frames, 0U);
  EXPECT_EQ(DroppedFrames() + presented_frames,
            static_cast<uint64_t>(next_frame));
  EXPECT_EQ(CountEvents(PlayerState::kStarved), 0U);
  Stop();
}
TEST_F(ReferenceAudioPlayerTest, ALargerLatenessThresholdPresentsLateFrames) {
  streams_ = {VideoConfig()};
  sync_.frame_drop_lateness_percent = 1000;
  Create();
  ASSERT_NE(port_.frames, nullptr);
  WriteVideo(0, 2);
  Advance(250);
  const auto frame = port_.frames->TakeDueFrame(MediaTimeNow());
  ASSERT_TRUE(frame.has_value());
  EXPECT_EQ(frame->presentation_time, MediaTime::FromMicroseconds(33'333));
  EXPECT_EQ(DroppedFrames(), 1U);
  Stop();
}

TEST_F(ReferenceAudioPlayerTest,
       ATightLatenessThresholdDropsSlightlyLateFrames) {
  streams_ = {VideoConfig()};
  sync_.frame_drop_lateness_percent = 0;
  Create();
  ASSERT_NE(port_.frames, nullptr);
  WriteVideo(0, 2);
  Advance(40);
  EXPECT_FALSE(port_.frames->TakeDueFrame(MediaTimeNow()).has_value());
  EXPECT_EQ(DroppedFrames(), 2U);
  Stop();
}

class ReferenceOutputConditionsTest : public ReferenceAudioPlayerTest {
 protected:
  static constexpr int64_t kWindowMs = 1000;

  ReferenceOutputConditionsTest() {
    decoder_.dropped_frames_window_ms = kWindowMs;
    port_.can_change_type = true;
  }

  static StreamConfig VideoOfHeight(int32_t height) {
    StreamConfig config = VideoConfig();
    auto& video = std::get<VideoInfo>(config.info.format);
    video.coded_width = height * 16 / 9;
    video.coded_height = height;
    return config;
  }

  OutputConditions Output() {
    OutputConditions result;
    Run([&] {
      auto snapshot = player_->GetSnapshot();
      ASSERT_TRUE(snapshot.ok()) << snapshot.status();
      result = snapshot->output;
    });
    return result;
  }

  void TakeAndSettle() {
    static_cast<void>(port_.frames->TakeDueFrame(MediaTimeNow()));
    environment_.RunUntilIdle();
  }

  [[nodiscard]] bool WriteVideoAtMs(int64_t milliseconds, bool key = true,
                                    bool decrypted_by_umbra = false) {
    EncodedSample sample;
    const std::array<uint8_t, 5> bytes{0, 0, 1, 0x65, 0x80};
    sample.track_id = kVideoTrack;
    sample.data = SharedBytes::Copy(bytes);
    sample.pts = {.value = milliseconds * 90,
                  .time_base = Rational::Of(1, 90000)};
    sample.key_frame = key;
    sample.protected_content = decrypted_by_umbra;
    bool written = false;
    Run([&] {
      written = player_->WriteSamples(kTicket, kVideoTrack, {&sample, 1}).ok();
    });
    return written;
  }

  void WriteFrameThatArrivesLate() {
    ASSERT_TRUE(WriteVideoAtMs(late_pts_ms_));
    late_pts_ms_ += 40;
  }

  void WriteFrameInTime() {
    ASSERT_TRUE(WriteVideoAtMs(MediaTimeNow().InMicroseconds() / 1000));
  }

  void DropFramesThatArrivedLate(int count) {
    for (int index = 0; index < count; ++index) {
      WriteFrameThatArrivesLate();
      TakeAndSettle();
    }
  }

  void DropFramesThatMissedTheirRefresh(int count) {
    for (int index = 0; index < count; ++index) {
      WriteFrameInTime();
      Advance(300);
      environment_.FastForwardBy(absl::Milliseconds(300));
      TakeAndSettle();
    }
  }

  void AdvanceOneWindow() {
    Advance(kWindowMs + 100);
    environment_.FastForwardBy(absl::Milliseconds(kWindowMs + 100));
  }

  void StartPlaying() {
    Create();
    ASSERT_NE(port_.frames, nullptr);
    WriteFrameInTime();
    Advance(5000);
    environment_.FastForwardBy(absl::Seconds(5));
    late_pts_ms_ = 100;
  }

  void FireTrigger() {
    DropFramesThatArrivedLate(5);
    AdvanceOneWindow();
    DropFramesThatArrivedLate(1);
  }

  void ChangeCodedHeight(int32_t height) {
    EncodedSample sample;
    const std::array<uint8_t, 5> bytes{0, 0, 1, 0x65, 0x80};
    sample.track_id = kVideoTrack;
    sample.data = SharedBytes::Copy(bytes);
    sample.pts = {.value = late_pts_ms_ * 90,
                  .time_base = Rational::Of(1, 90000)};
    late_pts_ms_ += 40;
    sample.key_frame = true;
    sample.config_change =
        std::make_shared<const StreamInfo>(VideoOfHeight(height).info);
    Run([&] {
      EXPECT_TRUE(
          player_->WriteSamples(kTicket, kVideoTrack, {&sample, 1}).ok());
    });
    TakeAndSettle();
  }

  void PlayMixedRounds() {
    for (int round = 0; round < 3; ++round) {
      DropFramesThatArrivedLate(1);
      for (int index = 0; index < 4; ++index) {
        WriteFrameInTime();
        Advance(10);
        environment_.FastForwardBy(absl::Milliseconds(10));
        TakeAndSettle();
      }
      AdvanceOneWindow();
    }
    DropFramesThatArrivedLate(1);
  }

  int64_t late_pts_ms_ = 100;
};

class ReferenceVideoSinkSettingsTest : public ReferenceOutputConditionsTest {
 protected:
  static StreamConfig VideoAtRate(int64_t frames_per_second) {
    StreamConfig config = VideoOfHeight(1080);
    std::get<VideoInfo>(config.info.format).frame_rate =
        Rational::Create(frames_per_second, 1).value_or(Rational());
    return config;
  }

  [[nodiscard]] bool WriteChangeAtMs(int64_t milliseconds,
                                     int64_t frames_per_second,
                                     SeekTicket ticket = kTicket) {
    EncodedSample sample;
    const std::array<uint8_t, 5> bytes{0, 0, 1, 0x65, 0x80};
    sample.track_id = kVideoTrack;
    sample.data = SharedBytes::Copy(bytes);
    sample.pts = {.value = milliseconds * 90,
                  .time_base = Rational::Of(1, 90000)};
    sample.key_frame = true;
    sample.config_change =
        std::make_shared<const StreamInfo>(VideoAtRate(frames_per_second).info);
    bool written = false;
    Run([&] {
      written = player_->WriteSamples(ticket, kVideoTrack, {&sample, 1}).ok();
    });
    return written;
  }

  [[nodiscard]] int64_t NowMs() {
    return MediaTimeNow().InMicroseconds() / 1000;
  }

  [[nodiscard]] Rational LastFrameRate() const {
    return port_.video_sink.infos.back().frame_rate;
  }
};

TEST_F(ReferenceVideoSinkSettingsTest,
       TheSinkLearnsTheDisplaySettingsAndTheStreamBeforeItStarts) {
  streams_ = {VideoAtRate(24)};
  display_ = {.rate_match = DisplayRateMatch::kOff};
  Create();
  EXPECT_EQ(port_.video_sink.calls,
            (std::vector<std::string>{"display", "info", "start"}));
  ASSERT_EQ(port_.video_sink.displays.size(), 1U);
  EXPECT_EQ(port_.video_sink.displays.front().rate_match,
            DisplayRateMatch::kOff);
  ASSERT_EQ(port_.video_sink.infos.size(), 1U);
  EXPECT_EQ(LastFrameRate(), Rational::Of(24, 1));
  EXPECT_EQ(port_.video_sink.infos.front().coded_height, 1080);
  Stop();
}

TEST_F(ReferenceVideoSinkSettingsTest, ADisplayChangeReachesTheSinkAtOnce) {
  streams_ = {VideoAtRate(24)};
  Create();
  ASSERT_EQ(port_.video_sink.displays.size(), 1U);
  EXPECT_EQ(port_.video_sink.displays.front().rate_match,
            DisplayRateMatch::kSeamless);
  Run([&] {
    EXPECT_TRUE(
        player_->SetDisplaySettings({.rate_match = DisplayRateMatch::kAlways})
            .ok());
  });
  ASSERT_EQ(port_.video_sink.displays.size(), 2U);
  EXPECT_EQ(port_.video_sink.displays.back().rate_match,
            DisplayRateMatch::kAlways);
  Stop();
  Run([&] {
    EXPECT_FALSE(
        player_->SetDisplaySettings({.rate_match = DisplayRateMatch::kOff})
            .ok());
  });
  EXPECT_EQ(port_.video_sink.displays.size(), 2U);
}

TEST_F(ReferenceVideoSinkSettingsTest,
       AnAudioOnlyPlayerAcceptsDisplaySettings) {
  Create();
  Run([&] {
    EXPECT_TRUE(
        player_->SetDisplaySettings({.rate_match = DisplayRateMatch::kOff})
            .ok());
  });
  EXPECT_TRUE(port_.video_sink.calls.empty());
  Stop();
}

TEST_F(ReferenceVideoSinkSettingsTest,
       AConfigurationChangeReachesTheSinkWhenPlaybackGetsThere) {
  streams_ = {VideoAtRate(24)};
  StartPlaying();
  const int64_t change_ms = NowMs() + 200;
  ASSERT_TRUE(WriteChangeAtMs(change_ms, 50));
  EXPECT_EQ(port_.video_sink.infos.size(), 1U);
  Advance(100);
  environment_.FastForwardBy(absl::Milliseconds(100));
  ASSERT_LT(NowMs(), change_ms);
  EXPECT_EQ(port_.video_sink.infos.size(), 1U);
  Advance(150);
  environment_.FastForwardBy(absl::Milliseconds(150));
  TakeAndSettle();
  ASSERT_GE(NowMs(), change_ms);
  ASSERT_EQ(port_.video_sink.infos.size(), 2U);
  EXPECT_EQ(LastFrameRate(), Rational::Of(50, 1));
  Stop();
}

TEST_F(ReferenceVideoSinkSettingsTest,
       AFlushedChangeAppliesWhenTheStreamContinuesInIt) {
  streams_ = {VideoAtRate(24)};
  StartPlaying();
  ASSERT_TRUE(WriteChangeAtMs(NowMs() + 60000, 50));
  Run([&] { ASSERT_TRUE(player_->Seek(2, MediaTime::Zero()).ok()); });
  EXPECT_EQ(port_.video_sink.infos.size(), 1U);
  EncodedSample sample;
  const std::array<uint8_t, 5> bytes{0, 0, 1, 0x65, 0x80};
  sample.track_id = kVideoTrack;
  sample.data = SharedBytes::Copy(bytes);
  sample.pts = {.value = 0, .time_base = Rational::Of(1, 90000)};
  sample.key_frame = true;
  Run([&] {
    ASSERT_TRUE(player_->WriteSamples(2, kVideoTrack, {&sample, 1}).ok());
  });
  ASSERT_EQ(port_.video_sink.infos.size(), 2U);
  EXPECT_EQ(LastFrameRate(), Rational::Of(50, 1));
  Stop();
}

TEST_F(ReferenceVideoSinkSettingsTest,
       AFlushedChangeIsReplacedByTheOneTheNextSamplesCarry) {
  streams_ = {VideoAtRate(24)};
  StartPlaying();
  ASSERT_TRUE(WriteChangeAtMs(NowMs() + 60000, 50));
  Run([&] { ASSERT_TRUE(player_->Seek(2, MediaTime::Zero()).ok()); });
  ASSERT_TRUE(WriteChangeAtMs(0, 24, 2));
  ASSERT_EQ(port_.video_sink.infos.size(), 2U);
  EXPECT_EQ(LastFrameRate(), Rational::Of(24, 1));
  for (const VideoInfo& info : port_.video_sink.infos) {
    EXPECT_EQ(info.frame_rate, Rational::Of(24, 1));
  }
  Stop();
}

TEST_F(ReferenceOutputConditionsTest, TheSnapshotStartsWithAnUnknownDisplay) {
  streams_ = {VideoOfHeight(1080)};
  Create();
  EXPECT_EQ(Output(), OutputConditions{});
  Stop();
}

TEST_F(ReferenceOutputConditionsTest, TheDisplayBoxFollowsTheVideoSink) {
  streams_ = {VideoOfHeight(1080)};
  Create();
  port_.display = {.width = 1280, .height = 720};
  EXPECT_EQ(Output().display_width, 1280);
  EXPECT_EQ(Output().display_height, 720);
  port_.display = {.width = 640, .height = 360};
  EXPECT_EQ(Output().display_width, 640);
  EXPECT_EQ(Output().display_height, 360);
  port_.display = {.width = 0, .height = 0};
  EXPECT_EQ(Output().display_width, 0);
  EXPECT_EQ(Output().display_height, 0);
  Stop();
}

TEST_F(ReferenceOutputConditionsTest, FrameSamplingFollowsTheVideoSink) {
  streams_ = {VideoOfHeight(1080)};
  Create();
  const auto sampling = [&] {
    FrameSampling result = FrameSampling::kNone;
    Run([&] {
      auto snapshot = player_->GetSnapshot();
      ASSERT_TRUE(snapshot.ok()) << snapshot.status();
      result = snapshot->frame_sampling;
    });
    return result;
  };
  EXPECT_EQ(sampling(), FrameSampling::kNone);
  port_.video_sink.sampling = FrameSampling::kEveryFrame;
  EXPECT_EQ(sampling(), FrameSampling::kEveryFrame);
  port_.video_sink.sampling = FrameSampling::kThrottled;
  EXPECT_EQ(sampling(), FrameSampling::kThrottled);
  Stop();
}

TEST_F(ReferenceOutputConditionsTest, AProtectedLoadNeverReportsFrameSampling) {
  StreamConfig protected_video = VideoOfHeight(1080);
  protected_video.encryption_scheme = EncryptionScheme::kCenc;
  streams_ = {protected_video};
  Create();
  port_.video_sink.sampling = FrameSampling::kEveryFrame;
  Run([&] {
    auto snapshot = player_->GetSnapshot();
    ASSERT_TRUE(snapshot.ok()) << snapshot.status();
    EXPECT_EQ(snapshot->frame_sampling, FrameSampling::kNone);
  });
  Stop();
}

TEST_F(ReferenceOutputConditionsTest, AProtectedLoadIsNeverGivenAnAmbientFill) {
  StreamConfig protected_video = VideoOfHeight(1080);
  protected_video.encryption_scheme = EncryptionScheme::kCenc;
  streams_ = {protected_video};
  Create();
  Run([&] {
    EXPECT_TRUE(
        player_->SetDisplaySettings({.fill = {.mode = VideoFillMode::kAmbient}})
            .ok());
  });
  ASSERT_FALSE(port_.video_sink.displays.empty());
  for (const DisplaySettings& display : port_.video_sink.displays) {
    EXPECT_EQ(display.fill.mode, VideoFillMode::kSolid);
  }
  Stop();
}

TEST_F(ReferenceOutputConditionsTest, AClearLoadKeepsTheAmbientFill) {
  streams_ = {VideoOfHeight(1080)};
  Create();
  Run([&] {
    EXPECT_TRUE(
        player_->SetDisplaySettings({.fill = {.mode = VideoFillMode::kAmbient}})
            .ok());
  });
  ASSERT_FALSE(port_.video_sink.displays.empty());
  EXPECT_EQ(port_.video_sink.displays.back().fill.mode,
            VideoFillMode::kAmbient);
  Stop();
}

TEST_F(ReferenceOutputConditionsTest,
       ASampleThatUmbraDecryptedProtectsTheLoadFromItsWrite) {
  streams_ = {VideoOfHeight(1080)};
  Create();
  port_.video_sink.sampling = FrameSampling::kEveryFrame;
  const auto sampling = [&] {
    FrameSampling result = FrameSampling::kNone;
    Run([&] {
      auto snapshot = player_->GetSnapshot();
      ASSERT_TRUE(snapshot.ok()) << snapshot.status();
      result = snapshot->frame_sampling;
    });
    return result;
  };
  Run([&] {
    EXPECT_TRUE(
        player_->SetDisplaySettings({.fill = {.mode = VideoFillMode::kAmbient}})
            .ok());
  });
  ASSERT_TRUE(WriteVideoAtMs(0));
  ASSERT_NE(port_.frames, nullptr);
  EXPECT_FALSE(port_.frames->HoldsProtectedFrames());
  EXPECT_EQ(sampling(), FrameSampling::kEveryFrame);
  EXPECT_EQ(port_.video_sink.displays.back().fill.mode,
            VideoFillMode::kAmbient);

  TakeAndSettle();
  ASSERT_TRUE(WriteVideoAtMs(40, true, true));
  EXPECT_TRUE(port_.frames->HoldsProtectedFrames());
  EXPECT_EQ(sampling(), FrameSampling::kNone);
  EXPECT_EQ(port_.video_sink.displays.back().fill.mode, VideoFillMode::kSolid);

  Run([&] {
    ASSERT_TRUE(player_->Seek(2, MediaTime::Zero()).ok());
    EXPECT_TRUE(
        player_->SetDisplaySettings({.fill = {.mode = VideoFillMode::kAmbient}})
            .ok());
  });
  EXPECT_TRUE(port_.frames->HoldsProtectedFrames());
  EXPECT_EQ(sampling(), FrameSampling::kNone);
  EXPECT_EQ(port_.video_sink.displays.back().fill.mode, VideoFillMode::kSolid);
  Stop();
}

TEST_F(ReferenceOutputConditionsTest,
       AFailedStopLeavesTheQueuedFramesOfADecryptedSampleProtected) {
  streams_ = {AudioConfig(), VideoOfHeight(1080)};
  Create();
  ASSERT_TRUE(WriteVideoAtMs(0, true, true));
  const std::shared_ptr<VideoFrameSource> queued = port_.frames;
  ASSERT_NE(queued, nullptr);
  EXPECT_TRUE(queued->HoldsProtectedFrames());

  port_.audio_stop = absl::UnavailableError("the device is busy");
  Run([&] { EXPECT_FALSE(player_->Stop().ok()); });
  EXPECT_TRUE(queued->HoldsProtectedFrames());
  EXPECT_TRUE(queued->TakeDueFrame(MediaTime::Zero()).has_value());
  EXPECT_TRUE(queued->HoldsProtectedFrames());

  port_.audio_stop = absl::OkStatus();
  Stop();
  EXPECT_TRUE(queued->HoldsProtectedFrames());
}

TEST_F(ReferenceOutputConditionsTest, AMalformedDisplayBoxIsReportedAsUnknown) {
  streams_ = {VideoOfHeight(1080)};
  Create();
  for (const DisplayBox box : {DisplayBox{.width = 1280, .height = 0},
                               DisplayBox{.width = 0, .height = 720},
                               DisplayBox{.width = -1280, .height = 720},
                               DisplayBox{.width = 1280, .height = -720}}) {
    port_.display = box;
    EXPECT_EQ(Output().display_width, 0);
    EXPECT_EQ(Output().display_height, 0);
  }
  Stop();
}

TEST_F(ReferenceOutputConditionsTest, AnAudioOnlyPlayerReportsNoDisplay) {
  Create();
  port_.display = {.width = 1280, .height = 720};
  EXPECT_EQ(Output(), OutputConditions{});
  Stop();
}

TEST_F(ReferenceOutputConditionsTest,
       ALateDecoderOverloadsTheHeightThatWasDecoding) {
  streams_ = {VideoOfHeight(1080)};
  StartPlaying();
  DropFramesThatArrivedLate(5);
  EXPECT_EQ(Output().overload_height, 0);
  FireTrigger();
  EXPECT_EQ(Output().overload_height, 1080);
  Stop();
}

TEST_F(ReferenceOutputConditionsTest, ALaterFiringAtAGreaterHeightLeavesIt) {
  streams_ = {VideoOfHeight(1080)};
  StartPlaying();
  FireTrigger();
  ASSERT_EQ(Output().overload_height, 1080);
  ChangeCodedHeight(2160);
  FireTrigger();
  FireTrigger();
  EXPECT_EQ(Output().overload_height, 1080);
  Stop();
}

TEST_F(ReferenceOutputConditionsTest, ALaterFiringAtALowerHeightLowersIt) {
  streams_ = {VideoOfHeight(1080)};
  StartPlaying();
  FireTrigger();
  ASSERT_EQ(Output().overload_height, 1080);
  ChangeCodedHeight(720);
  FireTrigger();
  FireTrigger();
  EXPECT_EQ(Output().overload_height, 720);
  Stop();
}

TEST_F(ReferenceOutputConditionsTest, TheHeightInForceIsTheOneThatDecodes) {
  streams_ = {VideoOfHeight(1080)};
  StartPlaying();
  ChangeCodedHeight(540);
  FireTrigger();
  FireTrigger();
  EXPECT_EQ(Output().overload_height, 540);
  Stop();
}

TEST_F(ReferenceOutputConditionsTest, PresentLateDropsNeverSetTheOverload) {
  streams_ = {VideoOfHeight(1080)};
  StartPlaying();
  DropFramesThatMissedTheirRefresh(5);
  AdvanceOneWindow();
  DropFramesThatMissedTheirRefresh(5);
  AdvanceOneWindow();
  DropFramesThatMissedTheirRefresh(1);
  EXPECT_GT(DroppedFrames(), 5U);
  EXPECT_EQ(Output().overload_height, 0);
  Stop();
}

TEST_F(ReferenceOutputConditionsTest, FewDecodeLateDropsStayBelowTheThreshold) {
  streams_ = {VideoOfHeight(1080)};
  decoder_.dropped_frames_max_percent = 50;
  StartPlaying();
  PlayMixedRounds();
  EXPECT_EQ(Output().overload_height, 0);
  Stop();
}

TEST_F(ReferenceOutputConditionsTest, TheThresholdIsTheSettingOfTheDecoder) {
  streams_ = {VideoOfHeight(1080)};
  decoder_.dropped_frames_max_percent = 10;
  StartPlaying();
  PlayMixedRounds();
  EXPECT_EQ(Output().overload_height, 1080);
  Stop();
}

TEST_F(ReferenceOutputConditionsTest, ARateChangeRestartsTheWindow) {
  streams_ = {VideoOfHeight(1080)};
  StartPlaying();
  DropFramesThatArrivedLate(5);
  Run([&] { EXPECT_TRUE(player_->SetPlaybackRate(2).ok()); });
  AdvanceOneWindow();
  DropFramesThatArrivedLate(1);
  EXPECT_EQ(Output().overload_height, 0);
  Stop();
}

TEST_F(ReferenceOutputConditionsTest, SeekAndFlushKeepTheOverload) {
  streams_ = {VideoOfHeight(1080)};
  StartPlaying();
  FireTrigger();
  ASSERT_EQ(Output().overload_height, 1080);
  Run([&] { EXPECT_TRUE(player_->Seek(2, MediaTime::Zero()).ok()); });
  EXPECT_EQ(Output().overload_height, 1080);
  Run([&] { EXPECT_TRUE(player_->Flush(3).ok()); });
  EXPECT_EQ(Output().overload_height, 1080);
  Stop();
}

TEST_F(ReferenceOutputConditionsTest,
       ARefusedFrameIsPresentLateAndNeverCounts) {
  streams_ = {VideoOfHeight(1080)};
  StartPlaying();
  for (int round = 0; round < 3; ++round) {
    WriteFrameInTime();
    auto frame = port_.frames->TakeDueFrame(MediaTimeNow());
    ASSERT_TRUE(frame.has_value());
    port_.frames->OnFrameRefused(*frame);
    environment_.RunUntilIdle();
    AdvanceOneWindow();
  }
  EXPECT_EQ(Output().overload_height, 0);
  Stop();
}

class ReferenceVideoPlayerTest : public ReferenceAudioPlayerTest {
 protected:
  ReferenceVideoPlayerTest() { streams_ = {VideoConfig()}; }

  struct VideoRun {
    int fed = 0;
    uint64_t presented = 0;
  };

  VideoRun PlayFrames(int first_frame, int total, int64_t milliseconds) {
    VideoRun result;
    for (int64_t elapsed = 0; elapsed < milliseconds; elapsed += 10) {
      result.fed += FeedVideo(first_frame + result.fed, total - result.fed);
      Advance(10);
      environment_.FastForwardBy(absl::Milliseconds(10));
      if (port_.frames->TakeDueFrame(MediaTimeNow()).has_value()) {
        ++result.presented;
      }
    }
    return result;
  }

  void RunClock(int64_t milliseconds) {
    for (int64_t elapsed = 0; elapsed < milliseconds; elapsed += 10) {
      Advance(10);
      environment_.FastForwardBy(absl::Milliseconds(10));
    }
  }
};

TEST_F(ReferenceVideoPlayerTest, SinkPullsAtTheLiveClockBetweenControlTasks) {
  Create(0.5);
  ASSERT_GE(FeedVideo(0, 8), 4);
  ASSERT_NE(port_.frames, nullptr);
  const MediaTime start = MediaTimeNow();
  ASSERT_EQ(start, MediaTime::Zero());
  ASSERT_TRUE(port_.frames->TakeDueFrameAtCurrentTime(start).has_value());
  Advance(80);
  EXPECT_FALSE(port_.frames->TakeDueFrame(start).has_value());
  const auto next = port_.frames->TakeDueFrameAtCurrentTime(start);
  ASSERT_TRUE(next.has_value());
  EXPECT_EQ(next->presentation_time, MediaTime::FromMicroseconds(33'333));
  Run([&] { ASSERT_TRUE(player_->SetPlaybackRate(0).ok()); });
  Advance(80);
  EXPECT_FALSE(
      port_.frames->TakeDueFrameAtCurrentTime(MediaTime::FromMilliseconds(80))
          .has_value());
  EXPECT_EQ(DroppedFrames(), 0U);
  Stop();
}

TEST_F(ReferenceVideoPlayerTest, ASinkTakesTheFrameDueALeadAhead) {
  Create();
  ASSERT_GE(FeedVideo(0, 8), 4);
  ASSERT_NE(port_.frames, nullptr);
  const MediaTime start = MediaTimeNow();
  ASSERT_EQ(start, MediaTime::Zero());
  ASSERT_TRUE(port_.frames->TakeDueFrameAtCurrentTime(start).has_value());
  EXPECT_FALSE(port_.frames->TakeDueFrameAtCurrentTime(start).has_value());

  const auto next =
      port_.frames->TakeDueFrameAhead(TimeDelta::FromMilliseconds(34), start);

  ASSERT_TRUE(next.has_value());
  EXPECT_EQ(next->presentation_time, MediaTime::FromMicroseconds(33'333));
  EXPECT_EQ(MediaTimeNow(), start);
  EXPECT_EQ(DroppedFrames(), 0U);
  Stop();
}

TEST_F(ReferenceVideoPlayerTest, ALeadThatIsNotAheadTakesAtTheCurrentTime) {
  Create();
  ASSERT_GE(FeedVideo(0, 8), 4);
  const MediaTime start = MediaTimeNow();
  ASSERT_TRUE(port_.frames->TakeDueFrameAtCurrentTime(start).has_value());

  EXPECT_FALSE(
      port_.frames->TakeDueFrameAhead(TimeDelta::Unknown(), start).has_value());
  EXPECT_FALSE(port_.frames->TakeDueFrameAhead(TimeDelta::Infinite(), start)
                   .has_value());
  EXPECT_FALSE(
      port_.frames->TakeDueFrameAhead(TimeDelta::FromMilliseconds(-500), start)
          .has_value());
  EXPECT_EQ(DroppedFrames(), 0U);
  Stop();
}

TEST_F(ReferenceVideoPlayerTest, ALeadDoesNotMoveAPausedClock) {
  Create();
  ASSERT_GE(FeedVideo(0, 8), 4);
  const MediaTime start = MediaTimeNow();
  ASSERT_TRUE(port_.frames->TakeDueFrameAtCurrentTime(start).has_value());
  Run([&] { ASSERT_TRUE(player_->SetPlaybackRate(0).ok()); });

  EXPECT_FALSE(
      port_.frames->TakeDueFrameAhead(TimeDelta::FromMilliseconds(500), start)
          .has_value());
  EXPECT_EQ(DroppedFrames(), 0U);
  Stop();
}

TEST_F(ReferenceVideoPlayerTest, AFailedClockReadLeavesTheFrameQueued) {
  bool fail_read = false;
  Create(1.0, [&] {
    if (fail_read) {
      throw std::bad_function_call();
    }
    return now_us_.load();
  });
  ASSERT_GE(FeedVideo(0, 4), 4);
  fail_read = true;
  const auto missed =
      port_.frames->TakeDueFrameAtCurrentTime(MediaTime::FromSeconds(1));
  fail_read = false;
  EXPECT_FALSE(missed.has_value());
  const auto first =
      port_.frames->TakeDueFrameAtCurrentTime(MediaTime::FromSeconds(1));
  ASSERT_TRUE(first.has_value());
  EXPECT_EQ(first->presentation_time, MediaTime::Zero());
  EXPECT_EQ(DroppedFrames(), 0U);
  Stop();
}

TEST_F(ReferenceVideoPlayerTest,
       ClockedPullKeepsFutureFramesAfterBackwardSeek) {
  Create();
  ASSERT_GE(FeedVideo(0, 8), 4);
  ASSERT_NE(port_.frames, nullptr);
  Advance(200);
  const MediaTime before_seek = MediaTimeNow();
  ASSERT_EQ(before_seek, MediaTime::FromMilliseconds(200));
  Run([&] { ASSERT_TRUE(player_->Seek(2, MediaTime::Zero()).ok()); });
  ASSERT_EQ(FeedVideo(1, 4, 2), 4);
  EXPECT_FALSE(
      port_.frames->TakeDueFrameAtCurrentTime(before_seek).has_value());
  EXPECT_EQ(DroppedFrames(), 0U);
  Advance(34);
  const auto next = port_.frames->TakeDueFrameAtCurrentTime(before_seek);
  ASSERT_TRUE(next.has_value());
  EXPECT_EQ(next->presentation_time, MediaTime::FromMicroseconds(33'333));
  Stop();
}

TEST_F(ReferenceVideoPlayerTest, DecodesOnlyAsFastAsTheSinkConsumesFrames) {
  Create();
  ASSERT_NE(port_.frames, nullptr);
  const int initial = FeedVideo(0, 60);
  EXPECT_GE(initial, 8);
  EXPECT_LE(initial, 10);
  EXPECT_EQ(DecodedFrames(), static_cast<uint64_t>(initial));
  EXPECT_EQ(DroppedFrames(), 0U);
  const VideoRun run = PlayFrames(initial, 60 - initial, 2500);
  EXPECT_EQ(initial + run.fed, 60);
  EXPECT_EQ(DecodedFrames(), 60U);
  EXPECT_EQ(run.presented + DroppedFrames(), 60U);
  EXPECT_LE(DroppedFrames(), 2U);
  Stop();
}

TEST_F(ReferenceVideoPlayerTest,
       StopsGrantingAtTheUnitCapAndResumesWhenFramesLeave) {
  Create();
  const int fed = FeedVideo(0, 100);
  EXPECT_GE(fed, 8);
  EXPECT_LE(fed, 10);
  const size_t grants = CountGrants();
  environment_.FastForwardBy(absl::Milliseconds(50));
  EXPECT_EQ(CountGrants(), grants);
  EXPECT_EQ(DroppedFrames(), 0U);
  Advance(500);
  static_cast<void>(port_.frames->TakeDueFrame(MediaTimeNow()));
  environment_.FastForwardBy(absl::Milliseconds(20));
  EXPECT_GT(CountGrants(), grants);
  Stop();
}

TEST_F(ReferenceVideoPlayerTest,
       ConsumingAFrameRefillsTheDecoderWithoutWaitingForTheNextPoll) {
  Create();
  const int fed = FeedVideo(0, 100);
  EXPECT_GE(fed, 8);
  const size_t grants = CountGrants();
  Advance(500);
  static_cast<void>(port_.frames->TakeDueFrame(MediaTimeNow()));
  environment_.RunUntilIdle();
  EXPECT_GT(CountGrants(), grants);
  Stop();
}

TEST_F(ReferenceVideoPlayerTest,
       ALateSinkPollDoesNotExpireTheFramesItWillTake) {
  Create();
  ASSERT_GE(FeedVideo(0, 20), 8);
  ASSERT_TRUE(port_.frames->TakeDueFrame(MediaTimeNow()).has_value());
  RunClock(150);
  EXPECT_EQ(DroppedFrames(), 0U);
  const auto frame = port_.frames->TakeDueFrame(MediaTimeNow());
  ASSERT_TRUE(frame.has_value());
  EXPECT_GE(DroppedFrames(), 1U);
  Stop();
}

TEST_F(ReferenceVideoPlayerTest,
       ALateSinkPollAfterAnAccurateSeekStillTakesTheFrameHoldingTheTarget) {
  Create();
  ASSERT_GE(FeedVideo(0, 4), 4);
  ASSERT_TRUE(port_.frames->TakeDueFrame(MediaTimeNow()).has_value());
  Run([&] {
    ASSERT_TRUE(player_->Seek(2, MediaTime::FromMilliseconds(20015)).ok());
  });
  EXPECT_FALSE(port_.frames->TakeDueFrame(MediaTimeNow()).has_value());
  ASSERT_TRUE(TryWriteVideo(599, 2));
  ASSERT_TRUE(TryWriteVideo(600, 2));
  ASSERT_TRUE(TryWriteVideo(601, 2));
  ASSERT_TRUE(TryWriteVideo(602, 2));
  RunClock(60);
  EXPECT_GT(MediaTimeNow(), MediaTime::FromMilliseconds(20067));
  const auto first = port_.frames->TakeDueFrame(MediaTimeNow());
  ASSERT_TRUE(first.has_value());
  EXPECT_EQ(first->presentation_time, MediaTime::FromSeconds(20));
  const auto second = port_.frames->TakeDueFrame(MediaTimeNow());
  ASSERT_TRUE(second.has_value());
  EXPECT_EQ(second->presentation_time, MediaTime::FromMicroseconds(20'066'667));
  EXPECT_EQ(DroppedFrames(), 1U);
  Stop();
}

TEST_F(ReferenceVideoPlayerTest,
       ASlowSeekStillOffersTheFrameHoldingTheTargetWhenDecodingFinishes) {
  Create();
  Run([&] {
    ASSERT_TRUE(player_->Seek(2, MediaTime::FromMilliseconds(20015)).ok());
  });
  RunClock(3000);
  ASSERT_TRUE(TryWriteVideo(600, 2));
  ASSERT_TRUE(TryWriteVideo(601, 2));
  ASSERT_TRUE(TryWriteVideo(602, 2));
  RunClock(60);
  EXPECT_FALSE(port_.frames->TakeDueFrame(MediaTime::Unknown()).has_value());
  EXPECT_FALSE(port_.frames->TakeDueFrame(MediaTime::FromMilliseconds(19999))
                   .has_value());
  const auto first = port_.frames->TakeDueFrame(MediaTimeNow());
  ASSERT_TRUE(first.has_value());
  EXPECT_EQ(first->presentation_time, MediaTime::FromSeconds(20));
  Stop();
}

TEST_F(ReferenceVideoPlayerTest,
       ASeekTargetBeforeEveryFrameLeavesTheOrdinaryLateRule) {
  Create();
  Run([&] {
    ASSERT_TRUE(player_->Seek(2, MediaTime::FromMilliseconds(20000)).ok());
  });
  ASSERT_TRUE(TryWriteVideo(601, 2));
  ASSERT_TRUE(TryWriteVideo(602, 2));
  ASSERT_TRUE(TryWriteVideo(603, 2));
  RunClock(80);
  const auto frame = port_.frames->TakeDueFrame(MediaTimeNow());
  ASSERT_TRUE(frame.has_value());
  EXPECT_EQ(frame->presentation_time, MediaTime::FromMicroseconds(20'066'667));
  Stop();
}

TEST_F(ReferenceVideoPlayerTest,
       ASinkThatNeverReadsAfterASeekStillExpiresTheFrameHoldingTheTarget) {
  Create();
  Run([&] {
    ASSERT_TRUE(player_->Seek(2, MediaTime::FromMilliseconds(20015)).ok());
  });
  ASSERT_TRUE(TryWriteVideo(600, 2));
  ASSERT_TRUE(TryWriteVideo(601, 2));
  Run([&] { ASSERT_TRUE(player_->EndOfStream(2, kVideoTrack).ok()); });
  RunClock(3000);
  EXPECT_EQ(CountEvents(PlayerState::kEndOfStream), 2U);
  EXPECT_EQ(DroppedFrames(), 2U);
  Stop();
}

TEST_F(ReferenceVideoPlayerTest,
       ReportsEndOfStreamOnlyAfterTheSinkTakesTheLastFrame) {
  Create();
  const VideoRun run = PlayFrames(0, 30, 800);
  EXPECT_EQ(run.fed, 30);
  ASSERT_TRUE(TryEnd(kVideoTrack));
  EXPECT_EQ(CountEvents(PlayerState::kEndOfStream), 0U);
  const VideoRun tail = PlayFrames(30, 0, 700);
  EXPECT_EQ(run.presented + tail.presented + DroppedFrames(), 30U);
  EXPECT_EQ(CountEvents(PlayerState::kEndOfStream), 2U);
  EXPECT_GE(MediaTimeNow(), MediaTime::FromMilliseconds(967));
  Stop();
}

TEST_F(ReferenceVideoPlayerTest, ASinkThatNeverReadsDoesNotStallThePlayer) {
  Create();
  const int fed = FeedVideo(0, 4);
  EXPECT_EQ(fed, 4);
  ASSERT_TRUE(TryEnd(kVideoTrack));
  EXPECT_EQ(CountEvents(PlayerState::kEndOfStream), 0U);
  RunClock(500);
  EXPECT_EQ(CountEvents(PlayerState::kEndOfStream), 2U);
  EXPECT_EQ(DroppedFrames(), 4U);
  Stop();
}

TEST_F(ReferenceVideoPlayerTest,
       ASinkThatStopsReadingExpiresTheFramesItMissed) {
  Create();
  int fed = FeedVideo(0, 40);
  static_cast<void>(port_.frames->TakeDueFrame(MediaTimeNow()));
  for (int step = 0; step < 300 && fed < 40; ++step) {
    RunClock(10);
    fed += FeedVideo(fed, 40 - fed);
  }
  EXPECT_EQ(fed, 40);
  for (int step = 0; step < 100 && !TryEnd(kVideoTrack); ++step) {
    RunClock(10);
  }
  RunClock(2500);
  EXPECT_EQ(DecodedFrames(), 40U);
  EXPECT_EQ(CountEvents(PlayerState::kEndOfStream), 2U);
  EXPECT_GE(DroppedFrames(), 38U);
  Stop();
}

TEST_F(ReferenceVideoPlayerTest,
       SeekDiscardsStagedFramesAndFramesBeforeTheTarget) {
  Create();
  FeedVideo(0, 60);
  Run([&] { ASSERT_TRUE(player_->Seek(2, MediaTime::FromSeconds(10)).ok()); });
  environment_.FastForwardBy(absl::Milliseconds(100));
  EXPECT_EQ(DecodedFrames(), 0U);
  ASSERT_TRUE(TryWriteVideo(290, 2));
  ASSERT_TRUE(TryWriteVideo(300, 2));
  EXPECT_EQ(DecodedFrames(), 2U);
  const auto frame = port_.frames->TakeDueFrame(MediaTimeNow());
  ASSERT_TRUE(frame.has_value());
  EXPECT_EQ(frame->presentation_time, MediaTime::FromSeconds(10));
  EXPECT_EQ(DroppedFrames(), 0U);
  Stop();
}

TEST_F(ReferenceVideoPlayerTest,
       SeekReturnsToPrerollingAndReadyFollowsTheFirstFrame) {
  Create();
  static_cast<void>(FeedVideo(0, 4));
  const size_t ready = CountEvents(PlayerState::kReady);
  const size_t presenting = CountEvents(PlayerState::kPresenting);
  EXPECT_EQ(ready, 1U);
  EXPECT_EQ(presenting, 1U);
  const size_t seen = events_->events.size();
  Run([&] { ASSERT_TRUE(player_->Seek(2, MediaTime::FromSeconds(10)).ok()); });
  Advance(300);
  EXPECT_EQ(MediaTimeNow(), MediaTime::FromSeconds(10));
  EXPECT_EQ(CountEvents(PlayerState::kReady), ready);
  ASSERT_TRUE(TryWriteVideo(280, 2));
  EXPECT_EQ(CountEvents(PlayerState::kReady), ready);
  ASSERT_TRUE(TryWriteVideo(301, 2));
  for (size_t index = seen; index < events_->events.size(); ++index) {
    EXPECT_EQ(events_->events[index].ticket, 2U);
  }
  EXPECT_EQ(CountEvents(PlayerState::kReady), ready + 1);
  EXPECT_EQ(CountEvents(PlayerState::kPresenting), presenting + 1);
  Run([&] {
    auto frame = player_->GetCurrentFrame(kVideoTrack);
    ASSERT_TRUE(frame.ok()) << frame.status();
    ASSERT_TRUE(frame->has_value());
    EXPECT_EQ((*frame)->presentation_time,
              MediaTime::FromMicroseconds(10'033'333));
  });
  Stop();
}

TEST_F(ReferenceVideoPlayerTest, PrerollKeepsTheDecodedFramesBounded) {
  allow_preroll_ = true;
  Create(0.0);
  static_cast<void>(port_.frames->TakeDueFrame(MediaTime::Zero()));
  const int fed = FeedVideo(0, 60);
  EXPECT_GE(fed, 8);
  EXPECT_LE(fed, 10);
  environment_.FastForwardBy(absl::Milliseconds(100));
  EXPECT_LE(DecodedFrames(), 10U);
  EXPECT_EQ(DroppedFrames(), 0U);
  EXPECT_EQ(CountEvents(PlayerState::kReady), 1U);
  EXPECT_EQ(CountEvents(PlayerState::kPresenting), 0U);
  Run([&] { ASSERT_TRUE(player_->SetPlaybackRate(1).ok()); });
  EXPECT_EQ(CountEvents(PlayerState::kPresenting), 1U);
  const VideoRun run = PlayFrames(fed, 60 - fed, 2500);
  EXPECT_EQ(fed + run.fed, 60);
  EXPECT_EQ(DecodedFrames(), 60U);
  EXPECT_LE(DroppedFrames(), 2U);
  Stop();
}

class ReferenceFrameReleaseTest : public ReferenceVideoPlayerTest {
 protected:
  static constexpr int kInFlight = 2;
  static constexpr int kCurrentFrame = 1;
  static constexpr int kOnScreenAndCurrent = 2;

  ReferenceFrameReleaseTest() : live_(std::make_shared<LiveFrames>()) {
    port_.live_frames = live_;
  }

  [[nodiscard]] int Live() const { return live_->live.load(); }

  [[nodiscard]] static int Bound(size_t max_units) {
    return kInFlight + static_cast<int>(max_units) + kOnScreenAndCurrent;
  }

  std::shared_ptr<LiveFrames> live_;
};

TEST_F(ReferenceFrameReleaseTest,
       OpenFramesStayWithinTheBoundAcrossPlaySeeksAndAFlush) {
  Create();
  const int bound = Bound(
      PresentationController::DefaultLimits(StreamType::kVideo).max_units);
  int fed = 0;
  for (int step = 0; step < 400; ++step) {
    fed += FeedVideo(fed, 100 - fed);
    Advance(10);
    environment_.FastForwardBy(absl::Milliseconds(10));
    {
      const auto frame = port_.frames->TakeDueFrame(MediaTimeNow());
      EXPECT_LE(Live(), bound) << "step " << step;
    }
  }
  EXPECT_GT(fed, 50);
  Run([&] { ASSERT_TRUE(player_->Seek(2, MediaTime::FromSeconds(20)).ok()); });
  EXPECT_EQ(Live(), 0);
  int first = 600;
  for (int step = 0; step < 100; ++step) {
    first += FeedVideo(first, 5, 2);
    Advance(10);
    environment_.FastForwardBy(absl::Milliseconds(10));
    const auto frame = port_.frames->TakeDueFrame(MediaTimeNow());
    EXPECT_LE(Live(), bound) << "step " << step;
  }
  Run([&] { ASSERT_TRUE(player_->Flush(3).ok()); });
  EXPECT_EQ(Live(), 0);
  EXPECT_LE(live_->peak.load(), bound);
  Stop();
}

TEST_F(ReferenceFrameReleaseTest, AFrameTheSinkTakesLeavesNoCopyBehind) {
  Create();
  const int fed = FeedVideo(0, 100);
  ASSERT_GE(fed, 8);
  ASSERT_EQ(Live(), fed);
  Advance(100);
  int taken_live = 0;
  {
    const auto frame = port_.frames->TakeDueFrame(MediaTimeNow());
    ASSERT_TRUE(frame.has_value());
    taken_live = Live();
  }
  const int queued = fed - 1 - static_cast<int>(DroppedFrames());
  EXPECT_LE(Live(), queued + kCurrentFrame);
  EXPECT_GE(Live(), queued);
  EXPECT_GE(taken_live, Live());
  Stop();
}

TEST_F(ReferenceFrameReleaseTest, AFramePassedOverIsReleasedAtOnce) {
  Create();
  const int fed = FeedVideo(0, 100);
  ASSERT_GE(fed, 8);
  Advance(250);
  {
    const auto frame = port_.frames->TakeDueFrame(MediaTimeNow());
    ASSERT_TRUE(frame.has_value());
    EXPECT_GE(DroppedFrames(), 1U);
  }
  const int queued = fed - 1 - static_cast<int>(DroppedFrames());
  EXPECT_LE(Live(), queued + kCurrentFrame);
  EXPECT_GE(Live(), queued);
  EXPECT_LT(Live(), fed / 2);
  Stop();
}

TEST_F(ReferenceFrameReleaseTest, AFrameExpiredByTheClockIsReleasedAtOnce) {
  Create();
  const int fed = FeedVideo(0, 4);
  ASSERT_EQ(fed, 4);
  ASSERT_EQ(Live(), 4);
  RunClock(500);
  EXPECT_EQ(DroppedFrames(), 4U);
  EXPECT_LE(Live(), 1);
  Stop();
}

TEST_F(ReferenceFrameReleaseTest, ClearingTheQueueReleasesEveryFrame) {
  Create();
  ASSERT_GE(FeedVideo(0, 100), 8);
  Run([&] { ASSERT_TRUE(player_->Flush(2).ok()); });
  EXPECT_EQ(Live(), 0);
  Stop();
}

TEST_F(ReferenceFrameReleaseTest, StoppingThePlayerReleasesEveryFrame) {
  Create();
  ASSERT_GE(FeedVideo(0, 100), 8);
  Stop();
  port_.frames.reset();
  player_.reset();
  EXPECT_EQ(Live(), 0);
}

TEST_F(ReferenceFrameReleaseTest, VideoLimitsFromTheOptionsStopGrants) {
  options_.video_limits =
      StreamFlowLimits{.preroll = TimeDelta::Zero(),
                       .preroll_units = 1,
                       .high_watermark = TimeDelta::FromSeconds(1),
                       .max_units = 6};
  Create();
  const int fed = FeedVideo(0, 100);
  EXPECT_GE(fed, 6);
  EXPECT_LE(fed, 6 + kInFlight - 1);
  const size_t grants = CountGrants();
  environment_.FastForwardBy(absl::Milliseconds(50));
  EXPECT_EQ(CountGrants(), grants);
  EXPECT_LE(live_->peak.load(), Bound(6));
  Stop();
}

TEST_F(ReferenceFrameReleaseTest, LargerVideoLimitsAllowMoreQueuedFrames) {
  options_.video_limits =
      StreamFlowLimits{.preroll = TimeDelta::Zero(),
                       .preroll_units = 1,
                       .high_watermark = TimeDelta::FromSeconds(1),
                       .max_units = 12};
  Create();
  const int fed = FeedVideo(0, 100);
  EXPECT_GE(fed, 12);
  EXPECT_LE(fed, 12 + kInFlight - 1);
  Stop();
}

TEST_F(ReferenceFrameReleaseTest, AnInvalidLimitIsRejectedWhenTheFlowIsBuilt) {
  options_.video_limits =
      StreamFlowLimits{.preroll = TimeDelta::Zero(),
                       .preroll_units = 0,
                       .high_watermark = TimeDelta::FromSeconds(1),
                       .max_units = 6};
  PlayerConfig config;
  config.streams = streams_;
  Run([&] {
    auto result = CreateReferencePlayer(
        config, events_, port_, control_, [this] { return now_us_.load(); },
        options_);
    EXPECT_EQ(result.status().code(), absl::StatusCode::kInvalidArgument);
  });
}

TEST_F(ReferenceVideoPlayerTest, VideoOnlyContentStarvesWhenItsQueueIsEmpty) {
  Create();
  ASSERT_EQ(FeedVideo(0, 2), 2);
  EXPECT_EQ(CountEvents(PlayerState::kPresenting), 1U);
  Advance(40);
  static_cast<void>(port_.frames->TakeDueFrame(MediaTimeNow()));
  static_cast<void>(port_.frames->TakeDueFrame(MediaTimeNow()));
  RunClock(100);
  EXPECT_EQ(CountEvents(PlayerState::kStarved), 1U);
  const MediaTime held = MediaTimeNow();
  RunClock(300);
  EXPECT_EQ(MediaTimeNow(), held);
  ASSERT_EQ(FeedVideo(2, 2), 2);
  EXPECT_EQ(CountEvents(PlayerState::kReady), 2U);
  EXPECT_EQ(CountEvents(PlayerState::kPresenting), 2U);
  Stop();
}

TEST_F(ReferenceVideoPlayerTest,
       RateChangesKeepTheClockOnThePresentationTimeline) {
  Create(2.0);
  Run([&] { ASSERT_TRUE(player_->Seek(2, MediaTime::FromSeconds(10)).ok()); });
  ASSERT_TRUE(TryWriteVideo(300, 2));
  Advance(500);
  EXPECT_EQ(MediaTimeNow(), MediaTime::FromSeconds(11));
  Run([&] {
    ASSERT_TRUE(player_->SetPlaybackRate(0).ok());
    ASSERT_TRUE(player_->Seek(3, MediaTime::FromSeconds(3)).ok());
  });
  Advance(500);
  EXPECT_EQ(MediaTimeNow(), MediaTime::FromSeconds(3));
  Run([&] { ASSERT_TRUE(player_->SetPlaybackRate(1).ok()); });
  Advance(500);
  EXPECT_EQ(MediaTimeNow(), MediaTime::FromSeconds(3));
  ASSERT_TRUE(TryWriteVideo(90, 3));
  Advance(500);
  EXPECT_EQ(MediaTimeNow(), MediaTime::FromMilliseconds(3500));
  Run([&] { ASSERT_TRUE(player_->Flush(4).ok()); });
  Advance(500);
  EXPECT_EQ(MediaTimeNow(), MediaTime::FromMilliseconds(3500));
  ASSERT_TRUE(TryWriteVideo(105, 4));
  Advance(500);
  EXPECT_EQ(MediaTimeNow(), MediaTime::FromSeconds(4));
  Stop();
}

class ReferencePresentationTest : public ReferenceAudioPlayerTest {
 protected:
  ReferencePresentationTest() {
    streams_ = {AudioConfig(), VideoConfig()};
    allow_preroll_ = true;
  }

  std::vector<PlayerState> States() const {
    std::vector<PlayerState> result;
    for (const auto& event : events_->events) {
      const auto* changed = std::get_if<StateChanged>(&event.detail);
      if (changed != nullptr && !changed->track_id.has_value()) {
        result.push_back(changed->state);
      }
    }
    return result;
  }

  size_t CountState(PlayerState state) const {
    const auto states = States();
    return static_cast<size_t>(std::ranges::count(states, state));
  }

  void RunClock(int64_t milliseconds) {
    for (int64_t elapsed = 0; elapsed < milliseconds; elapsed += 10) {
      Advance(10);
      environment_.FastForwardBy(absl::Milliseconds(10));
    }
  }
};

TEST_F(ReferencePresentationTest, ReadyArrivesOnceVideoAndAudioArePrerolled) {
  Create(0.0);
  EXPECT_TRUE(States().empty());
  ASSERT_EQ(FeedAudio(0, 1), 1);
  EXPECT_TRUE(States().empty());
  ASSERT_EQ(FeedAudio(100, 1), 1);
  EXPECT_TRUE(States().empty());
  ASSERT_TRUE(TryWriteVideo(0));
  EXPECT_EQ(States(), std::vector<PlayerState>{PlayerState::kReady});
  Advance(500);
  environment_.FastForwardBy(absl::Milliseconds(100));
  EXPECT_EQ(States(), std::vector<PlayerState>{PlayerState::kReady});
  EXPECT_EQ(MediaTimeNow(), MediaTime::Zero());
  EXPECT_EQ(ReadFrames(480), 0U);
  Stop();
}

TEST_F(ReferencePresentationTest, AudioAloneDoesNotMakeAVideoPlayerReady) {
  Create(0.0);
  ASSERT_EQ(FeedAudio(0, 4), 4);
  environment_.FastForwardBy(absl::Milliseconds(100));
  EXPECT_TRUE(States().empty());
  ASSERT_TRUE(TryWriteVideo(0));
  EXPECT_EQ(States(), std::vector<PlayerState>{PlayerState::kReady});
  Stop();
}

TEST_F(ReferencePresentationTest, APausedPlayerStopsGrantingAtTheWatermarks) {
  Create(0.0);
  int audio = 0;
  int video = 0;
  for (int round = 0; round < 100; ++round) {
    const int fed_audio = FeedAudio(static_cast<int64_t>(audio) * 100, 4);
    const int fed_video = FeedVideo(video, 4);
    audio += fed_audio;
    video += fed_video;
    if (fed_audio == 0 && fed_video == 0) {
      break;
    }
  }
  EXPECT_GE(audio, 9);
  EXPECT_LE(audio, 12);
  EXPECT_GE(video, 8);
  EXPECT_LE(video, 10);
  EXPECT_EQ(DroppedFrames(), 0U);
  const size_t grants = CountGrants();
  RunClock(500);
  EXPECT_EQ(CountGrants(), grants);
  EXPECT_EQ(MediaTimeNow(), MediaTime::Zero());
  EXPECT_EQ(DroppedFrames(), 0U);
  EXPECT_EQ(States(), std::vector<PlayerState>{PlayerState::kReady});
  Stop();
}

TEST_F(ReferencePresentationTest, ARateSetAfterReadyGivesPresentingAtOnce) {
  Create(0.0);
  ASSERT_EQ(FeedAudio(0, 2), 2);
  ASSERT_TRUE(TryWriteVideo(0));
  Run([&] { ASSERT_TRUE(player_->SetPlaybackRate(1).ok()); });
  EXPECT_EQ(States(), (std::vector<PlayerState>{PlayerState::kReady,
                                                PlayerState::kPresenting}));
  Run([&] { ASSERT_TRUE(player_->SetPlaybackRate(0).ok()); });
  EXPECT_EQ(States().back(), PlayerState::kReady);
  Stop();
}

TEST_F(ReferencePresentationTest,
       ARateSetBeforeReadyAppliesWhenPrerollCompletes) {
  Create(1.0);
  ASSERT_EQ(FeedAudio(0, 2), 2);
  EXPECT_TRUE(States().empty());
  EXPECT_EQ(ReadFrames(480), 0U);
  ASSERT_TRUE(TryWriteVideo(0));
  EXPECT_EQ(States(), (std::vector<PlayerState>{PlayerState::kReady,
                                                PlayerState::kPresenting}));
  EXPECT_EQ(ReadFrames(480), 480U);
  Stop();
}

TEST_F(ReferencePresentationTest, AudioUnderrunStarvesAndMoreAudioRestarts) {
  Create(1.0);
  ASSERT_EQ(FeedAudio(0, 2), 2);
  ASSERT_TRUE(TryWriteVideo(0));
  ASSERT_EQ(States().size(), 2U);
  Advance(100);
  while (ReadFrames(480) > 0) {
    Advance(10);
  }
  static_cast<void>(MediaTimeNow());
  environment_.FastForwardBy(absl::Milliseconds(20));
  EXPECT_EQ(States().back(), PlayerState::kStarved);
  const MediaTime held = MediaTimeNow();
  Advance(500);
  environment_.FastForwardBy(absl::Milliseconds(100));
  EXPECT_EQ(MediaTimeNow(), held);
  ASSERT_EQ(FeedAudio(200, 3), 3);
  EXPECT_EQ(States().back(), PlayerState::kStarved);
  ASSERT_TRUE(TryWriteVideo(8));
  EXPECT_EQ(States().back(), PlayerState::kPresenting);
  EXPECT_EQ(States()[States().size() - 2], PlayerState::kReady);
  EXPECT_EQ(ReadFrames(960), 960U);
  Stop();
}

TEST_F(ReferencePresentationTest,
       StarvationWhilePausedReportsNothingUntilReady) {
  Create(0.0);
  ASSERT_EQ(FeedAudio(0, 2), 2);
  ASSERT_TRUE(TryWriteVideo(0));
  EXPECT_EQ(States(), std::vector<PlayerState>{PlayerState::kReady});
  Run([&] { ASSERT_TRUE(player_->SetPlaybackRate(1).ok()); });
  Run([&] { ASSERT_TRUE(player_->SetPlaybackRate(0).ok()); });
  EXPECT_EQ(States(), (std::vector<PlayerState>{PlayerState::kReady,
                                                PlayerState::kPresenting,
                                                PlayerState::kReady}));
  Stop();
}

TEST_F(ReferencePresentationTest,
       EndOfStreamFollowsTheLastOutputAndTheDrainedRing) {
  Create(1.0);
  ASSERT_EQ(FeedAudio(0, 4), 4);
  ASSERT_TRUE(TryWriteVideo(0));
  ASSERT_TRUE(TryWriteVideo(1));
  ASSERT_TRUE(TryEnd(kAudioTrack));
  ASSERT_TRUE(TryEnd(kVideoTrack));
  Advance(10);
  environment_.FastForwardBy(absl::Milliseconds(20));
  EXPECT_EQ(CountEvents(PlayerState::kEndOfStream), 0U);
  for (int step = 0; step < 60; ++step) {
    static_cast<void>(ReadFrames(480));
    static_cast<void>(port_.frames->TakeDueFrame(MediaTimeNow()));
    Advance(10);
    environment_.FastForwardBy(absl::Milliseconds(10));
  }
  EXPECT_EQ(CountEvents(PlayerState::kEndOfStream), 3U);
  EXPECT_GE(MediaTimeNow(), MediaTime::FromMilliseconds(400));
  EXPECT_EQ(States().back(), PlayerState::kEndOfStream);
  Stop();
}

TEST_F(ReferencePresentationTest, SeekReturnsToPrerollingWithoutOldEvents) {
  Create(1.0);
  ASSERT_EQ(FeedAudio(0, 2), 2);
  ASSERT_TRUE(TryWriteVideo(0));
  ASSERT_EQ(States().size(), 2U);
  const size_t seen = events_->events.size();
  Run([&] { ASSERT_TRUE(player_->Seek(2, MediaTime::FromSeconds(20)).ok()); });
  environment_.FastForwardBy(absl::Milliseconds(50));
  EXPECT_EQ(MediaTimeNow(), MediaTime::FromSeconds(20));
  EXPECT_EQ(States().size(), 2U);
  ASSERT_EQ(FeedAudio(20000, 2, 2), 2);
  EXPECT_EQ(States().size(), 2U);
  ASSERT_TRUE(TryWriteVideo(600, 2));
  ASSERT_EQ(States().size(), 4U);
  EXPECT_EQ(States()[2], PlayerState::kReady);
  EXPECT_EQ(States()[3], PlayerState::kPresenting);
  for (size_t index = seen; index < events_->events.size(); ++index) {
    EXPECT_EQ(events_->events[index].ticket, 2U);
  }
  Run([&] {
    auto frame = player_->GetCurrentFrame(kVideoTrack);
    ASSERT_TRUE(frame.ok()) << frame.status();
    ASSERT_TRUE(frame->has_value());
    EXPECT_EQ((*frame)->presentation_time, MediaTime::FromSeconds(20));
  });
  Stop();
}

TEST_F(ReferencePresentationTest, AnAccurateSeekKeepsTheFrameHoldingTheTarget) {
  Create(1.0);
  ASSERT_EQ(FeedAudio(0, 2), 2);
  ASSERT_TRUE(TryWriteVideo(0));
  Run([&] {
    ASSERT_TRUE(player_->Seek(2, MediaTime::FromMilliseconds(20015)).ok());
  });
  ASSERT_EQ(FeedAudio(20000, 2, 2), 2);
  ASSERT_TRUE(TryWriteVideo(599, 2));
  ASSERT_TRUE(TryWriteVideo(600, 2));
  ASSERT_TRUE(TryWriteVideo(601, 2));
  Run([&] {
    auto frame = player_->GetCurrentFrame(kVideoTrack);
    ASSERT_TRUE(frame.ok()) << frame.status();
    ASSERT_TRUE(frame->has_value());
    EXPECT_EQ((*frame)->presentation_time, MediaTime::FromSeconds(20));
  });
  Stop();
}

TEST_F(ReferencePresentationTest, AnAccurateSeekOnAFrameStartKeepsThatFrame) {
  Create(1.0);
  ASSERT_EQ(FeedAudio(0, 2), 2);
  ASSERT_TRUE(TryWriteVideo(0));
  Run([&] { ASSERT_TRUE(player_->Seek(2, MediaTime::FromSeconds(20)).ok()); });
  ASSERT_EQ(FeedAudio(20000, 2, 2), 2);
  ASSERT_TRUE(TryWriteVideo(599, 2));
  ASSERT_TRUE(TryWriteVideo(600, 2));
  Run([&] {
    auto frame = player_->GetCurrentFrame(kVideoTrack);
    ASSERT_TRUE(frame.ok()) << frame.status();
    ASSERT_TRUE(frame->has_value());
    EXPECT_EQ((*frame)->presentation_time, MediaTime::FromSeconds(20));
  });
  Stop();
}

TEST_F(ReferencePresentationTest, AnAccurateSeekInsideTheLastFrameKeepsIt) {
  Create(1.0);
  ASSERT_EQ(FeedAudio(0, 2), 2);
  ASSERT_TRUE(TryWriteVideo(0));
  Run([&] {
    ASSERT_TRUE(player_->Seek(2, MediaTime::FromMilliseconds(20030)).ok());
  });
  ASSERT_EQ(FeedAudio(20000, 2, 2), 2);
  ASSERT_TRUE(TryWriteVideo(599, 2));
  ASSERT_TRUE(TryWriteVideo(600, 2));
  Run([&] {
    auto frame = player_->GetCurrentFrame(kVideoTrack);
    ASSERT_TRUE(frame.ok()) << frame.status();
    ASSERT_TRUE(frame->has_value());
    EXPECT_EQ((*frame)->presentation_time, MediaTime::FromSeconds(20));
  });
  Stop();
}

TEST_F(ReferencePresentationTest,
       OutputAheadOfTheClockIsNeverDroppedWhilePrerolling) {
  Create(0.0);
  int audio = 0;
  int video = 0;
  for (int round = 0; round < 100; ++round) {
    audio += FeedAudio(static_cast<int64_t>(audio) * 100, 4);
    video += FeedVideo(video, 4);
    RunClock(20);
  }
  EXPECT_EQ(DroppedFrames(), 0U);
  Run([&] { ASSERT_TRUE(player_->SetPlaybackRate(1).ok()); });
  EXPECT_EQ(ReadFrames(960), 960U);
  EXPECT_EQ(DroppedFrames(), 0U);
  Stop();
}

TEST_F(ReferencePresentationTest, AFrameTakenByTheSinkStillCountsAsPrerolled) {
  Create(0.0);
  ASSERT_TRUE(TryWriteVideo(0));
  EXPECT_TRUE(States().empty());
  EXPECT_TRUE(port_.frames->TakeDueFrame(MediaTime::Zero()).has_value());
  ASSERT_EQ(FeedAudio(0, 2), 2);
  EXPECT_EQ(States(), std::vector<PlayerState>{PlayerState::kReady});
  Stop();
}

TEST_F(ReferencePresentationTest, ASinkTakingEveryFrameDoesNotStallReady) {
  Create(1.0);
  ASSERT_EQ(FeedAudio(0, 2), 2);
  ASSERT_TRUE(TryWriteVideo(0));
  EXPECT_EQ(States(), (std::vector<PlayerState>{PlayerState::kReady,
                                                PlayerState::kPresenting}));
  EXPECT_TRUE(port_.frames->TakeDueFrame(MediaTime::Zero()).has_value());
  Advance(10);
  environment_.FastForwardBy(absl::Milliseconds(10));
  EXPECT_EQ(CountState(PlayerState::kStarved), 0U);
  Stop();
}

TEST_F(ReferencePresentationTest,
       AnAudioUnderrunDoesNotStarveAtARateOutsideTheAudibleRange) {
  Create(8.0);
  ASSERT_EQ(FeedAudio(0, 8), 8);
  ASSERT_EQ(FeedVideo(0, 8), 8);
  ASSERT_EQ(States().size(), 2U);
  while (ReadFrames(4800) > 0) {
  }
  EXPECT_EQ(ReadFrames(480), 0U);
  Advance(20);
  environment_.FastForwardBy(absl::Milliseconds(20));
  EXPECT_EQ(CountState(PlayerState::kStarved), 0U);
  Stop();
}

class MonotonicCurrentTimeTest : public ReferenceAudioPlayerTest,
                                 public testing::WithParamInterface<uint32_t> {
};

TEST_P(MonotonicCurrentTimeTest, NeverDecreasesDuringPlayback) {
  std::mt19937 random(GetParam());
  Create();
  int64_t next_audio_ms = 0;
  for (int index = 0; index < 8; ++index) {
    ASSERT_TRUE(TryWriteAudio(next_audio_ms));
    next_audio_ms += 100;
  }
  Advance(20);
  MediaTime previous = MediaTimeNow();
  bool playing = true;
  for (int step = 0; step < 400; ++step) {
    const uint32_t action = random() % 20;
    if (action == 0) {
      port_.latency =
          TimeDelta::FromMilliseconds(static_cast<int64_t>(random() % 300));
    } else if (action == 1) {
      playing = !playing;
      Run([&] {
        ASSERT_TRUE(player_->SetPlaybackRate(playing ? 1.0 : 0.0).ok());
      });
    }
    if (playing && action % 4 != 2) {
      static_cast<void>(ReadFrames((random() % 1200) + 1));
    }
    if (random() % 3 == 0 && TryWriteAudio(next_audio_ms)) {
      next_audio_ms += 100;
    }
    Advance(static_cast<int64_t>(random() % 40) + 1);
    const MediaTime time = MediaTimeNow();
    ASSERT_GE(time, previous) << "step " << step;
    previous = time;
  }
  Stop();
}

INSTANTIATE_TEST_SUITE_P(Seeds, MonotonicCurrentTimeTest,
                         testing::Range<uint32_t>(1, 33));

class ReferenceEvidenceTest : public ReferenceAudioPlayerTest {
 protected:
  ReferenceEvidenceTest() : recorder_(std::make_shared<CollectingRecorder>()) {
    evidence_ = recorder_;
    events_->marks = recorder_.get();
    port_.stamped_frames = true;
    streams_ = {VideoConfig()};
  }

  void RunClock(int64_t milliseconds) {
    for (int64_t elapsed = 0; elapsed < milliseconds; elapsed += 10) {
      Advance(10);
      environment_.FastForwardBy(absl::Milliseconds(10));
    }
  }

  void UseAudioAndVideo() {
    streams_ = {AudioConfig(), VideoConfig()};
    allow_preroll_ = true;
  }

  [[nodiscard]] static uint32_t FrameOf(const EvidenceRecord& record) {
    const std::optional<FrameStamp> stamp = UnpackFrameStamp(record.value);
    EXPECT_TRUE(stamp.has_value());
    EXPECT_EQ(stamp.value_or(FrameStamp{}).stream, kStampStream);
    return stamp.value_or(FrameStamp{}).frame;
  }

  [[nodiscard]] std::vector<StateChanged> StateEvents() const {
    std::vector<StateChanged> result;
    for (const auto& event : events_->events) {
      if (const auto* changed = std::get_if<StateChanged>(&event.detail)) {
        result.push_back(*changed);
      }
    }
    return result;
  }

  void ExpectEveryStateEventHasARecordBeforeIt() {
    const std::vector<EvidenceRecord> records = recorder_->Records();
    const std::vector<size_t> marks = recorder_->StateEventMarks();
    const std::vector<StateChanged> events = StateEvents();
    std::vector<size_t> positions;
    for (size_t index = 0; index < records.size(); ++index) {
      if (records[index].kind == EvidenceKind::kPlayerState) {
        positions.push_back(index);
      }
    }
    ASSERT_EQ(events.size(), marks.size());
    ASSERT_EQ(positions.size(), events.size());
    for (size_t index = 0; index < events.size(); ++index) {
      const EvidenceRecord& record = records[positions[index]];
      EXPECT_LT(positions[index], marks[index]) << index;
      EXPECT_EQ(record.detail, static_cast<uint8_t>(events[index].state))
          << index;
      EXPECT_EQ(record.ticket, kTicket) << index;
      EXPECT_EQ(record.count, events[index].track_id.has_value() ? 1 : 0)
          << index;
      EXPECT_EQ(record.track_id, events[index].track_id.value_or(0)) << index;
      EXPECT_NE(record.clock_time_us, kEvidenceUnknown) << index;
    }
  }

  std::shared_ptr<CollectingRecorder> recorder_;
};

TEST_F(ReferenceEvidenceTest, TheFirstRecordAnnouncesThePortWithItsTicket) {
  Create();
  const std::vector<EvidenceRecord> records = recorder_->Records();
  ASSERT_FALSE(records.empty());
  EXPECT_EQ(records.front().kind, EvidenceKind::kPortAttached);
  EXPECT_EQ(records.front().ticket, kTicket);
  EXPECT_EQ(records.front().value, kApiVersion);
  EXPECT_EQ(recorder_->Of({EvidenceKind::kPortAttached}).size(), 1U);
  Stop();
}

TEST_F(ReferenceEvidenceTest, EveryFrameTheSinkTakesOrLosesLeavesOneRecord) {
  Create();
  ASSERT_EQ(FeedVideo(0, 4), 4);
  Advance(10);
  ASSERT_TRUE(port_.frames->TakeDueFrame(MediaTimeNow()).has_value());
  Advance(60);
  const auto second = port_.frames->TakeDueFrame(MediaTimeNow());
  ASSERT_TRUE(second.has_value());
  EXPECT_EQ(second->presentation_time, MediaTime::FromMicroseconds(66'667));
  RunClock(2150);
  const std::vector<EvidenceRecord> video = recorder_->Of(
      {EvidenceKind::kVideoPresented, EvidenceKind::kVideoDropped});
  ASSERT_EQ(video.size(), 4U);
  const std::array<EvidenceKind, 4> kinds = {
      EvidenceKind::kVideoPresented, EvidenceKind::kVideoDropped,
      EvidenceKind::kVideoPresented, EvidenceKind::kVideoDropped};
  const std::array<int64_t, 4> times = {0, 33'333, 66'667, 100'000};
  for (size_t index = 0; index < video.size(); ++index) {
    EXPECT_EQ(video[index].kind, kinds.at(index)) << index;
    EXPECT_EQ(video[index].ticket, kTicket) << index;
    EXPECT_EQ(video[index].track_id, kVideoTrack) << index;
    EXPECT_EQ(video[index].media_time_us, times.at(index)) << index;
    EXPECT_EQ(video[index].duration_us, 33'000) << index;
    EXPECT_EQ(FrameOf(video[index]), static_cast<uint32_t>(index)) << index;
  }
  EXPECT_EQ(video[0].clock_time_us, 10'000);
  EXPECT_EQ(video[1].clock_time_us, 70'000);
  EXPECT_EQ(video[2].clock_time_us, 70'000);
  EXPECT_GT(video[3].clock_time_us, 2'070'000);
  EXPECT_LE(video[3].clock_time_us, 2'100'000);
  EXPECT_EQ(video[1].detail, static_cast<uint8_t>(VideoDropReason::kLate));
  EXPECT_EQ(video[3].detail, static_cast<uint8_t>(VideoDropReason::kLate));
  EXPECT_EQ(DroppedFrames(), 2U);
  Stop();
}

TEST_F(ReferenceEvidenceTest, ASupersededFrameThatWasNotLateIsStillDropped) {
  sync_.frame_drop_lateness_percent = 1000;
  Create();
  ASSERT_EQ(FeedVideo(0, 3), 3);
  Advance(80);
  const auto taken = port_.frames->TakeDueFrame(MediaTimeNow());
  ASSERT_TRUE(taken.has_value());
  EXPECT_EQ(taken->presentation_time, MediaTime::FromMicroseconds(66'667));
  const std::vector<EvidenceRecord> video = recorder_->Of(
      {EvidenceKind::kVideoPresented, EvidenceKind::kVideoDropped});
  ASSERT_EQ(video.size(), 3U);
  EXPECT_EQ(video[0].kind, EvidenceKind::kVideoDropped);
  EXPECT_EQ(FrameOf(video[0]), 0U);
  EXPECT_EQ(video[1].kind, EvidenceKind::kVideoDropped);
  EXPECT_EQ(FrameOf(video[1]), 1U);
  EXPECT_EQ(video[2].kind, EvidenceKind::kVideoPresented);
  EXPECT_EQ(FrameOf(video[2]), 2U);
  Stop();
}

TEST_F(ReferenceEvidenceTest, AFrameWithoutAReadableStampHasAnUnknownValue) {
  port_.stamped_frames = false;
  Create();
  ASSERT_EQ(FeedVideo(0, 1), 1);
  Advance(10);
  ASSERT_TRUE(port_.frames->TakeDueFrame(MediaTimeNow()).has_value());
  const std::vector<EvidenceRecord> video =
      recorder_->Of({EvidenceKind::kVideoPresented});
  ASSERT_EQ(video.size(), 1U);
  EXPECT_EQ(video[0].value, kEvidenceUnknown);
  EXPECT_EQ(video[0].media_time_us, 0);
  Stop();
}

TEST_F(ReferenceEvidenceTest, ARefusedFrameHasBothRecords) {
  Create();
  ASSERT_EQ(FeedVideo(0, 2), 2);
  Advance(10);
  const auto taken = port_.frames->TakeDueFrame(MediaTimeNow());
  ASSERT_TRUE(taken.has_value());
  port_.frames->OnFrameRefused(*taken);
  const std::vector<EvidenceRecord> video = recorder_->Of(
      {EvidenceKind::kVideoPresented, EvidenceKind::kVideoDropped});
  ASSERT_EQ(video.size(), 2U);
  EXPECT_EQ(video[0].kind, EvidenceKind::kVideoPresented);
  EXPECT_EQ(video[1].kind, EvidenceKind::kVideoDropped);
  EXPECT_EQ(video[1].detail, static_cast<uint8_t>(VideoDropReason::kRefused));
  EXPECT_EQ(video[1].ticket, video[0].ticket);
  EXPECT_EQ(video[1].track_id, video[0].track_id);
  EXPECT_EQ(video[1].media_time_us, video[0].media_time_us);
  EXPECT_EQ(video[1].duration_us, video[0].duration_us);
  EXPECT_EQ(video[1].value, video[0].value);
  Stop();
}

TEST_F(ReferenceEvidenceTest, ASeekLeavesNoRecordForTheFramesItDiscards) {
  Create();
  ASSERT_EQ(FeedVideo(0, 4), 4);
  Advance(10);
  const auto taken = port_.frames->TakeDueFrame(MediaTimeNow());
  ASSERT_TRUE(taken.has_value());
  const size_t before_seek = recorder_->Records().size();
  Run([&] { ASSERT_TRUE(player_->Seek(2, MediaTime::FromSeconds(10)).ok()); });
  port_.frames->OnFrameRefused(*taken);
  ASSERT_TRUE(TryWriteVideo(290, 2));
  ASSERT_TRUE(TryWriteVideo(300, 2));
  const auto later = port_.frames->TakeDueFrame(MediaTimeNow());
  ASSERT_TRUE(later.has_value());
  EXPECT_EQ(later->presentation_time, MediaTime::FromSeconds(10));
  RunClock(200);
  const std::vector<EvidenceRecord> records = recorder_->Records();
  std::vector<EvidenceRecord> video;
  for (size_t index = before_seek; index < records.size(); ++index) {
    const EvidenceRecord& record = records[index];
    if (record.kind == EvidenceKind::kVideoPresented ||
        record.kind == EvidenceKind::kVideoDropped) {
      video.push_back(record);
    } else {
      EXPECT_EQ(record.ticket, 2U) << index;
    }
  }
  ASSERT_EQ(video.size(), 2U);
  EXPECT_EQ(video[0].kind, EvidenceKind::kVideoDropped);
  EXPECT_EQ(video[0].detail, static_cast<uint8_t>(VideoDropReason::kRefused));
  EXPECT_EQ(video[0].ticket, kTicket);
  EXPECT_EQ(FrameOf(video[0]), 0U);
  EXPECT_EQ(video[1].kind, EvidenceKind::kVideoPresented);
  EXPECT_EQ(video[1].ticket, 2U);
  EXPECT_EQ(FrameOf(video[1]), 300U);
  Stop();
}

TEST_F(ReferenceEvidenceTest, EveryStateEventHasARecordWrittenBeforeIt) {
  UseAudioAndVideo();
  Create(1.0);
  ASSERT_EQ(FeedAudio(0, 2), 2);
  ASSERT_TRUE(TryWriteVideo(0));
  Advance(100);
  while (ReadFrames(480) > 0) {
    Advance(10);
  }
  static_cast<void>(MediaTimeNow());
  environment_.FastForwardBy(absl::Milliseconds(20));
  ASSERT_EQ(FeedAudio(200, 3), 3);
  ASSERT_TRUE(TryWriteVideo(8));
  EXPECT_EQ(CountEvents(PlayerState::kStarved), 1U);
  ExpectEveryStateEventHasARecordBeforeIt();
  const std::vector<EvidenceRecord> states =
      recorder_->Of({EvidenceKind::kPlayerState});
  ASSERT_GE(states.size(), 5U);
  EXPECT_EQ(states[0].detail, static_cast<uint8_t>(PlayerState::kReady));
  EXPECT_EQ(states[1].detail, static_cast<uint8_t>(PlayerState::kPresenting));
  EXPECT_EQ(states[2].detail, static_cast<uint8_t>(PlayerState::kStarved));
  Stop();
}

TEST_F(ReferenceEvidenceTest,
       EndOfStreamIsRecordedForEachTrackAndForThePlayer) {
  UseAudioAndVideo();
  Create(1.0);
  ASSERT_EQ(FeedAudio(0, 4), 4);
  ASSERT_TRUE(TryWriteVideo(0));
  ASSERT_TRUE(TryWriteVideo(1));
  ASSERT_TRUE(TryEnd(kAudioTrack));
  ASSERT_TRUE(TryEnd(kVideoTrack));
  for (int step = 0; step < 60; ++step) {
    static_cast<void>(ReadFrames(480));
    static_cast<void>(port_.frames->TakeDueFrame(MediaTimeNow()));
    Advance(10);
    environment_.FastForwardBy(absl::Milliseconds(10));
  }
  EXPECT_EQ(CountEvents(PlayerState::kEndOfStream), 3U);
  ExpectEveryStateEventHasARecordBeforeIt();
  Stop();
}

TEST_F(ReferenceEvidenceTest,
       TheClockIsRecordedWhenItStartsStopsAndChangesRate) {
  UseAudioAndVideo();
  Create(0.0);
  ASSERT_EQ(FeedAudio(0, 2), 2);
  ASSERT_TRUE(TryWriteVideo(0));
  std::vector<EvidenceRecord> clock = recorder_->Of({EvidenceKind::kClock});
  ASSERT_EQ(clock.size(), 1U);
  EXPECT_EQ(clock[0].value, 0);
  EXPECT_EQ(clock[0].clock_time_us, 0);
  Run([&] { ASSERT_TRUE(player_->SetPlaybackRate(1).ok()); });
  clock = recorder_->Of({EvidenceKind::kClock});
  ASSERT_GE(clock.size(), 2U);
  EXPECT_EQ(clock.back().value, 1'000'000);
  const size_t after_start = clock.size();
  Run([&] { ASSERT_TRUE(player_->SetPlaybackRate(2).ok()); });
  clock = recorder_->Of({EvidenceKind::kClock});
  ASSERT_EQ(clock.size(), after_start + 1);
  EXPECT_EQ(clock.back().value, 2'000'000);
  Run([&] { ASSERT_TRUE(player_->SetPlaybackRate(0).ok()); });
  clock = recorder_->Of({EvidenceKind::kClock});
  ASSERT_GT(clock.size(), after_start + 1);
  EXPECT_EQ(clock.back().value, 0);
  for (const EvidenceRecord& record : clock) {
    EXPECT_EQ(record.ticket, kTicket);
    EXPECT_NE(record.clock_time_us, kEvidenceUnknown);
  }
  Stop();
}

TEST_F(ReferenceEvidenceTest, ASeekRecordsTheClockResetUnderTheNewTicket) {
  UseAudioAndVideo();
  Create(1.0);
  ASSERT_EQ(FeedAudio(0, 2), 2);
  ASSERT_TRUE(TryWriteVideo(0));
  Advance(30);
  const size_t before = recorder_->Of({EvidenceKind::kClock}).size();
  Run([&] { ASSERT_TRUE(player_->Seek(2, MediaTime::FromSeconds(20)).ok()); });
  const std::vector<EvidenceRecord> clock =
      recorder_->Of({EvidenceKind::kClock});
  ASSERT_GT(clock.size(), before);
  const EvidenceRecord& reset = clock[before];
  EXPECT_EQ(reset.ticket, 2U);
  EXPECT_EQ(reset.value, 0);
  EXPECT_EQ(reset.clock_time_us, 20'000'000);
  Stop();
}

TEST_F(ReferenceEvidenceTest, AnAudioStallAndItsEndAreRecordedAsAHeldClock) {
  UseAudioAndVideo();
  Create(1.0);
  ASSERT_EQ(FeedAudio(0, 2), 2);
  ASSERT_TRUE(TryWriteVideo(0));
  Advance(100);
  while (ReadFrames(480) > 0) {
    Advance(10);
  }
  static_cast<void>(MediaTimeNow());
  environment_.FastForwardBy(absl::Milliseconds(20));
  std::vector<EvidenceRecord> clock = recorder_->Of({EvidenceKind::kClock});
  ASSERT_FALSE(clock.empty());
  EXPECT_EQ(clock.back().value, 0);
  const size_t held = clock.size();
  ASSERT_EQ(FeedAudio(200, 3), 3);
  ASSERT_TRUE(TryWriteVideo(8));
  ASSERT_EQ(ReadFrames(960), 960U);
  static_cast<void>(MediaTimeNow());
  clock = recorder_->Of({EvidenceKind::kClock});
  ASSERT_GT(clock.size(), held);
  EXPECT_EQ(clock.back().value, 1'000'000);
  Stop();
}

TEST_F(ReferenceEvidenceTest, AResynchronisationJumpOfTheClockIsRecorded) {
  UseAudioAndVideo();
  Create(1.0);
  ASSERT_EQ(FeedAudio(0, 4), 4);
  ASSERT_TRUE(TryWriteVideo(0));
  const size_t before = recorder_->Of({EvidenceKind::kClock}).size();
  Advance(500);
  static_cast<void>(MediaTimeNow());
  EXPECT_EQ(recorder_->Of({EvidenceKind::kClock}).size(), before);
  ASSERT_EQ(ReadFrames(480), 480U);
  static_cast<void>(MediaTimeNow());
  const std::vector<EvidenceRecord> clock =
      recorder_->Of({EvidenceKind::kClock});
  ASSERT_EQ(clock.size(), before + 1);
  EXPECT_EQ(clock.back().ticket, kTicket);
  EXPECT_EQ(clock.back().value, 1'000'000);
  EXPECT_NE(clock.back().clock_time_us, kEvidenceUnknown);
  Stop();
}

TEST_F(ReferenceEvidenceTest, ASinkAndThePollNeverRecordTheSameFrameTwice) {
  constexpr int kRounds = 40;
  constexpr int kFramesPerRound = 8;
  Create();
  std::map<uint32_t, int> outcomes;
  uint32_t fed = 0;
  for (int round = 0; round < kRounds; ++round) {
    const SeekTicket ticket = static_cast<SeekTicket>(round) + 2;
    const int64_t position_s = 10 * (static_cast<int64_t>(round) + 1);
    Run([&] {
      ASSERT_TRUE(
          player_->Seek(ticket, MediaTime::FromSeconds(position_s)).ok());
    });
    const int64_t first_frame = position_s * 30;
    int written = 0;
    for (int attempt = 0; attempt < 4 && written < kFramesPerRound; ++attempt) {
      written +=
          FeedVideo(first_frame + written, kFramesPerRound - written, ticket);
    }
    ASSERT_EQ(written, kFramesPerRound);
    fed += static_cast<uint32_t>(written);
    std::atomic<int64_t> sink_us{position_s * 1'000'000};
    std::atomic<bool> stop{false};
    std::thread sink([&] {
      while (!stop.load()) {
        static_cast<void>(port_.frames->TakeDueFrame(
            MediaTime::FromMicroseconds(sink_us.load())));
      }
    });
    for (int step = 0; step < 60; ++step) {
      sink_us += 10'000;
      RunClock(10);
    }
    stop.store(true);
    sink.join();
    for (int drain = 0; drain < 2; ++drain) {
      static_cast<void>(port_.frames->TakeDueFrame(
          MediaTime::FromMicroseconds(sink_us.load() + 10'000'000)));
    }
  }
  for (const EvidenceRecord& record : recorder_->Of(
           {EvidenceKind::kVideoPresented, EvidenceKind::kVideoDropped})) {
    ++outcomes[FrameOf(record)];
  }
  EXPECT_EQ(outcomes.size(), static_cast<size_t>(fed));
  for (const auto& [frame, count] : outcomes) {
    EXPECT_EQ(count, 1) << frame;
  }
  Stop();
}

TEST_F(ReferenceEvidenceTest,
       TheDevicesReadsAreRecordedAsContiguousAudioSpans) {
  streams_ = {AudioConfig()};
  Create(1.0);
  ASSERT_EQ(FeedAudio(0, 4), 4);
  size_t total = 0;
  while (const size_t frames = ReadFrames(960)) {
    total += frames;
  }
  ASSERT_EQ(total, 4U * 4800U);
  const std::vector<EvidenceRecord> spans =
      recorder_->Of({EvidenceKind::kAudioRendered});
  ASSERT_GE(spans.size(), 4U * 4800U / 960U);
  int64_t frames = 0;
  for (size_t index = 0; index < spans.size(); ++index) {
    EXPECT_EQ(spans[index].ticket, kTicket) << index;
    EXPECT_EQ(spans[index].track_id, kAudioTrack) << index;
    EXPECT_EQ(spans[index].value, 48000) << index;
    frames += spans[index].count;
    if (index > 0) {
      EXPECT_NEAR(static_cast<double>(spans[index - 1].media_time_us +
                                      spans[index - 1].duration_us),
                  static_cast<double>(spans[index].media_time_us), 21.0)
          << index;
    }
  }
  EXPECT_EQ(frames, static_cast<int64_t>(total));
  EXPECT_EQ(spans.front().media_time_us, 0);
  Stop();
}

class StretchedAudioEvidenceTest : public ReferenceEvidenceTest,
                                   public testing::WithParamInterface<double> {
};

TEST_P(StretchedAudioEvidenceTest, ASpanLastsAsLongAsTheMediaItCarries) {
  const double rate = GetParam();
  streams_ = {AudioConfig()};
  port_.stretch_audio = true;
  Create(rate);
  ASSERT_EQ(FeedAudio(0, 4), 4);
  size_t total = 0;
  while (const size_t frames = ReadFrames(960)) {
    total += frames;
  }
  EXPECT_EQ(total, static_cast<size_t>(std::llround(4.0 * 4800.0 / rate)));
  const std::vector<EvidenceRecord> spans =
      recorder_->Of({EvidenceKind::kAudioRendered});
  ASSERT_GE(spans.size(), 2U);
  int64_t duration_us = 0;
  for (size_t index = 0; index < spans.size(); ++index) {
    duration_us += spans[index].duration_us;
    EXPECT_NEAR(static_cast<double>(spans[index].duration_us),
                static_cast<double>(spans[index].count) * 1e6 / 48000 * rate,
                1.0)
        << index;
    if (index > 0) {
      EXPECT_NEAR(static_cast<double>(spans[index - 1].media_time_us +
                                      spans[index - 1].duration_us),
                  static_cast<double>(spans[index].media_time_us), 21.0)
          << index;
    }
  }
  EXPECT_NEAR(static_cast<double>(duration_us), 400'000.0, 50.0);
  Stop();
}

TEST_F(ReferenceEvidenceTest,
       ABufferingConverterKeepsSpansOnTheContentTimeline) {
  streams_ = {AudioConfig()};
  port_.hold_back_audio = true;
  Create(1.0);
  ASSERT_EQ(FeedAudio(0, 4), 4);
  size_t total = 0;
  while (const size_t frames = ReadFrames(960)) {
    total += frames;
  }
  EXPECT_EQ(total, 4U * 4800U);
  for (const EvidenceRecord& silence :
       recorder_->Of({EvidenceKind::kAudioSilence})) {
    EXPECT_GE(silence.media_time_us, 400'000);
  }
  EXPECT_TRUE(recorder_->Of({EvidenceKind::kAudioSkipped}).empty());
  const std::vector<EvidenceRecord> spans =
      recorder_->Of({EvidenceKind::kAudioRendered});
  ASSERT_GE(spans.size(), 2U);
  EXPECT_EQ(spans.front().media_time_us, 0);
  int64_t duration_us = 0;
  for (size_t index = 0; index < spans.size(); ++index) {
    duration_us += spans[index].duration_us;
    if (index > 0) {
      EXPECT_NEAR(static_cast<double>(spans[index - 1].media_time_us +
                                      spans[index - 1].duration_us),
                  static_cast<double>(spans[index].media_time_us), 2.0)
          << index;
    }
  }
  EXPECT_EQ(duration_us, 400'000);
  Stop();
}

TEST_F(ReferenceEvidenceTest,
       AudioStaysOnTheDecodedTimelineWhenStampsDriftApart) {
  streams_ = {AudioConfig()};
  Create(1.0);
  constexpr int kBuffers = 12;
  size_t total = 0;
  for (int buffer = 0; buffer < kBuffers; ++buffer) {
    ASSERT_EQ(FeedAudio(int64_t{buffer} * 105, 1), 1);
    while (const size_t frames = ReadFrames(960)) {
      total += frames;
    }
  }
  EXPECT_EQ(total, static_cast<size_t>(kBuffers) * 4800U);
  EXPECT_TRUE(recorder_->Of({EvidenceKind::kAudioSkipped}).empty());
  const std::vector<EvidenceRecord> spans =
      recorder_->Of({EvidenceKind::kAudioRendered});
  ASSERT_FALSE(spans.empty());
  EXPECT_EQ(spans.front().media_time_us, 0);
  const EvidenceRecord& last = spans.back();
  EXPECT_NEAR(static_cast<double>(last.media_time_us + last.duration_us),
              static_cast<double>(((kBuffers - 1) * 105 + 100) * 1000), 2000.0);
  Stop();
}

TEST_F(ReferenceEvidenceTest, EndOfStreamPlaysTheAudioTheConverterHeldBack) {
  streams_ = {AudioConfig()};
  port_.hold_back_audio = true;
  Create(1.0);
  ASSERT_EQ(FeedAudio(0, 3), 3);
  size_t total = 0;
  while (const size_t frames = ReadFrames(960)) {
    total += frames;
  }
  EXPECT_EQ(total, 2U * 4800U);
  ASSERT_TRUE(TryEnd(kAudioTrack));
  while (const size_t frames = ReadFrames(960)) {
    total += frames;
  }
  EXPECT_EQ(total, 3U * 4800U);
  const std::vector<EvidenceRecord> spans =
      recorder_->Of({EvidenceKind::kAudioRendered});
  ASSERT_FALSE(spans.empty());
  const EvidenceRecord& last = spans.back();
  EXPECT_EQ(last.media_time_us + last.duration_us, 300'000);
  Stop();
}

TEST_F(ReferenceEvidenceTest, DrainsBufferedAudioBeforeATimestampGap) {
  streams_ = {AudioConfig()};
  port_.hold_back_audio = true;
  Create(1.0);
  ASSERT_EQ(FeedAudio(0, 3), 3);
  ASSERT_EQ(FeedAudio(360, 1), 1);
  EXPECT_EQ(ReadFrames(14400), 14400U);
  ASSERT_TRUE(TryEnd(kAudioTrack));
  EXPECT_EQ(ReadFrames(7680), 7680U);
  const std::vector<EvidenceRecord> silence =
      recorder_->Of({EvidenceKind::kAudioSilence});
  ASSERT_EQ(silence.size(), 1U);
  EXPECT_EQ(silence.front().media_time_us, 300'000);
  EXPECT_EQ(silence.front().count, 2880);
  const std::vector<EvidenceRecord> spans =
      recorder_->Of({EvidenceKind::kAudioRendered});
  ASSERT_FALSE(spans.empty());
  EXPECT_EQ(spans.front().media_time_us, 0);
  EXPECT_EQ(spans.back().media_time_us, 360'000);
  Stop();
}

INSTANTIATE_TEST_SUITE_P(Rates, StretchedAudioEvidenceTest,
                         testing::Values(0.5, 2.0));

TEST_F(ReferenceEvidenceTest, ADrainedReadWhilePresentingRecordsAnUnderrun) {
  streams_ = {AudioConfig()};
  Create(1.0);
  ASSERT_EQ(FeedAudio(0, 2), 2);
  ASSERT_EQ(ReadFrames(9000), 9000U);
  ASSERT_EQ(ReadFrames(1000), 600U);
  const std::vector<EvidenceRecord> silence =
      recorder_->Of({EvidenceKind::kAudioSilence});
  ASSERT_EQ(silence.size(), 1U);
  EXPECT_EQ(silence[0].detail,
            static_cast<uint8_t>(AudioSilenceReason::kUnderrun));
  EXPECT_EQ(silence[0].count, 400);
  EXPECT_EQ(silence[0].ticket, kTicket);
  EXPECT_EQ(silence[0].track_id, kAudioTrack);
  EXPECT_EQ(silence[0].media_time_us, 200'000);
  Stop();
}

TEST_F(ReferenceEvidenceTest,
       SilenceWhileTheClockIsHeldForStarvationIsNotRecorded) {
  streams_ = {AudioConfig()};
  Create(1.0);
  ASSERT_EQ(FeedAudio(0, 2), 2);
  Advance(100);
  while (ReadFrames(480) > 0) {
    Advance(10);
  }
  static_cast<void>(MediaTimeNow());
  static_cast<void>(MediaTimeNow());
  const size_t recorded = recorder_->Of({EvidenceKind::kAudioSilence}).size();
  EXPECT_GE(recorded, 1U);
  EXPECT_EQ(ReadFrames(480), 0U);
  EXPECT_EQ(ReadFrames(480), 0U);
  EXPECT_EQ(recorder_->Of({EvidenceKind::kAudioSilence}).size(), recorded);
  Stop();
}

TEST_F(ReferenceEvidenceTest,
       AGapTheContinuityPlannerFillsIsRecordedAsSilence) {
  streams_ = {AudioConfig()};
  Create(1.0);
  WriteAudio(0, 1);
  WriteAudio(300, 1);
  ASSERT_EQ(ReadFrames(19200), 19200U);
  const std::vector<EvidenceRecord> records = recorder_->Of(
      {EvidenceKind::kAudioRendered, EvidenceKind::kAudioSilence});
  ASSERT_GE(records.size(), 3U);
  int64_t gap_frames = 0;
  int64_t gap_start = std::numeric_limits<int64_t>::max();
  int64_t media_frames = 0;
  for (const EvidenceRecord& record : records) {
    if (record.kind == EvidenceKind::kAudioSilence) {
      EXPECT_EQ(record.detail, static_cast<uint8_t>(AudioSilenceReason::kGap));
      gap_frames += record.count;
      gap_start = std::min(gap_start, record.media_time_us);
    } else {
      media_frames += record.count;
    }
  }
  EXPECT_EQ(gap_frames, 9600);
  EXPECT_EQ(gap_start, 100'000);
  EXPECT_EQ(media_frames, 9600);
  const std::vector<EvidenceRecord> spans =
      recorder_->Of({EvidenceKind::kAudioRendered});
  EXPECT_EQ(spans.front().media_time_us, 0);
  EXPECT_EQ(spans.back().media_time_us + spans.back().duration_us, 400'000);
  Stop();
}

TEST_F(ReferenceEvidenceTest,
       ASeekReportsTheAudioItTrimsAndStartsAtThePosition) {
  streams_ = {AudioConfig()};
  Create(1.0);
  ASSERT_EQ(FeedAudio(0, 2), 2);
  ASSERT_EQ(ReadFrames(480), 480U);
  Run([&] {
    ASSERT_TRUE(player_->Seek(2, MediaTime::FromMilliseconds(30050)).ok());
  });
  WriteAudio(30000, 2, 2);
  WriteAudio(30200, 1, 2);
  ASSERT_EQ(ReadFrames(19200), 12000U);
  const std::vector<EvidenceRecord> skipped =
      recorder_->Of({EvidenceKind::kAudioSkipped});
  ASSERT_EQ(skipped.size(), 1U);
  EXPECT_EQ(skipped[0].ticket, 2U);
  EXPECT_EQ(skipped[0].track_id, kAudioTrack);
  EXPECT_EQ(skipped[0].media_time_us, 30'000'000);
  EXPECT_EQ(skipped[0].count, 2400);
  EXPECT_EQ(skipped[0].value, 48000);
  const std::vector<EvidenceRecord> spans =
      recorder_->Of({EvidenceKind::kAudioRendered});
  ASSERT_GE(spans.size(), 2U);
  EXPECT_EQ(spans.front().ticket, kTicket);
  EXPECT_EQ(spans.front().count, 480);
  const auto first_new = std::ranges::find_if(
      spans, [](const EvidenceRecord& span) { return span.ticket == 2; });
  ASSERT_NE(first_new, spans.end());
  EXPECT_EQ(first_new->media_time_us, 30'050'000);
  for (auto it = spans.begin(); it != first_new; ++it) {
    EXPECT_EQ(it->ticket, kTicket);
  }
  Stop();
}

TEST_F(ReferenceEvidenceTest, ASeekPastAWholeBufferRecordsItAsSkipped) {
  streams_ = {AudioConfig()};
  Create(1.0);
  Run([&] { ASSERT_TRUE(player_->Seek(2, MediaTime::FromSeconds(30)).ok()); });
  WriteAudio(29800, 2, 2);
  const std::vector<EvidenceRecord> skipped =
      recorder_->Of({EvidenceKind::kAudioSkipped});
  ASSERT_EQ(skipped.size(), 2U);
  EXPECT_EQ(skipped[0].media_time_us, 29'800'000);
  EXPECT_EQ(skipped[0].count, 4800);
  EXPECT_EQ(skipped[1].media_time_us, 29'900'000);
  EXPECT_EQ(skipped[1].count, 4800);
  Stop();
}

TEST_F(ReferenceEvidenceTest,
       ASeekFarBeyondTheAudioDropsEveryBufferBeforeTheTarget) {
  streams_ = {AudioConfig()};
  Create(1.0);
  Run([&] { ASSERT_TRUE(player_->Seek(2, MediaTime::FromSeconds(30)).ok()); });
  for (int64_t start = 20'000; start < 22'000; start += 200) {
    WriteAudio(start, 2, 2);
  }
  WriteAudio(29'850, 2, 2);
  WriteAudio(30'050, 2, 2);
  const std::vector<EvidenceRecord> skipped =
      recorder_->Of({EvidenceKind::kAudioSkipped});
  ASSERT_EQ(skipped.size(), 22U);
  EXPECT_EQ(skipped.front().media_time_us, 20'000'000);
  EXPECT_EQ(skipped.front().count, 4800);
  EXPECT_EQ(skipped.back().media_time_us, 29'950'000);
  EXPECT_EQ(skipped.back().count, 2400);
  ASSERT_EQ(ReadFrames(12'000), 12'000U);
  const std::vector<EvidenceRecord> spans =
      recorder_->Of({EvidenceKind::kAudioRendered});
  ASSERT_FALSE(spans.empty());
  EXPECT_EQ(spans.front().ticket, 2U);
  EXPECT_EQ(spans.front().media_time_us, 30'000'000);
  Stop();
}

TEST_F(ReferenceEvidenceTest,
       TheOutputLatencyIsRecordedAtStartAndWhenItChanges) {
  streams_ = {AudioConfig()};
  Create(1.0);
  WriteAudioSeconds(0, 10);
  Advance(100);
  EXPECT_TRUE(recorder_->Of({EvidenceKind::kAudioLatency}).empty());
  for (int step = 0; step < 10; ++step) {
    ASSERT_EQ(ReadFrames(480), 480U);
    static_cast<void>(MediaTimeNow());
    Advance(10);
  }
  std::vector<EvidenceRecord> latency =
      recorder_->Of({EvidenceKind::kAudioLatency});
  ASSERT_EQ(latency.size(), 1U);
  EXPECT_EQ(latency[0].duration_us, 25'000);
  EXPECT_EQ(latency[0].track_id, kAudioTrack);
  EXPECT_EQ(latency[0].ticket, kTicket);
  port_.latency = TimeDelta::FromMilliseconds(225);
  for (int step = 0; step < 10; ++step) {
    ASSERT_EQ(ReadFrames(480), 480U);
    static_cast<void>(MediaTimeNow());
    Advance(10);
  }
  latency = recorder_->Of({EvidenceKind::kAudioLatency});
  ASSERT_EQ(latency.size(), 2U);
  EXPECT_EQ(latency[1].duration_us, 225'000);
  Stop();
}

TEST_F(ReferenceEvidenceTest, AReadRacingASeekRecordsTheTicketOfItsAudio) {
  streams_ = {AudioConfig()};
  Create(1.0);
  ASSERT_EQ(FeedAudio(0, 4), 4);
  std::atomic<bool> done{false};
  std::thread device([&] {
    std::vector<uint8_t> bytes(size_t{256} * 2 * sizeof(float));
    while (!done.load()) {
      static_cast<void>(port_.audio->Read(bytes));
    }
  });
  for (SeekTicket ticket = 2; ticket < 40; ++ticket) {
    Run([&] {
      ASSERT_TRUE(player_
                      ->Seek(ticket, MediaTime::FromSeconds(
                                         static_cast<int64_t>(ticket * 10)))
                      .ok());
    });
    WriteAudio(static_cast<int64_t>(ticket) * 10'000, 2, ticket);
  }
  done = true;
  device.join();
  uint64_t previous_ticket = 0;
  for (const EvidenceRecord& span :
       recorder_->Of({EvidenceKind::kAudioRendered})) {
    EXPECT_GE(span.ticket, previous_ticket);
    previous_ticket = span.ticket;
    const int64_t expected_us = static_cast<int64_t>(span.ticket) * 10'000'000;
    if (span.ticket >= 2) {
      EXPECT_GE(span.media_time_us, expected_us);
      EXPECT_LE(span.media_time_us, expected_us + 200'000);
    }
  }
  Stop();
}

TEST_F(ReferenceAudioPlayerTest, AnUnrecordedPlayerAcceptsARefusedFrame) {
  streams_ = {VideoConfig()};
  Create();
  ASSERT_EQ(FeedVideo(0, 2), 2);
  Advance(10);
  const auto taken = port_.frames->TakeDueFrame(MediaTimeNow());
  ASSERT_TRUE(taken.has_value());
  port_.frames->OnFrameRefused(*taken);
  EXPECT_EQ(DroppedFrames(), 0U);
  Stop();
}

}
