#include "penumbra/web/port/web_port.h"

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
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "penumbra/interface/callback_dispatcher.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/decoder_types.h"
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
#include "penumbra/interface/task_runner.h"
#include "penumbra/reference_player/player.h"
#include "penumbra/reference_player/portable_audio_converter.h"
#include "penumbra/reference_player/presentation_controller.h"
#include "penumbra/web/mse/fragment_muxer.h"
#include "penumbra/web/mse/mp4_fragment_muxer.h"
#include "penumbra/web/mse/mse_player.h"
#include "penumbra/web/port/http_byte_stream_provider.h"
#include "penumbra/web/webcodecs/canvas_video_sink.h"
#include "penumbra/web/webcodecs/codec_configuration.h"
#include "penumbra/web/webcodecs/frame_output.h"
#include "penumbra/web/webcodecs/output_path.h"
#include "penumbra/web/webcodecs/web_audio_sink.h"
#include "penumbra/web/webcodecs/webcodecs_decoder.h"

namespace penumbra::web {
namespace {

bool IsFragmentedMp4Codec(CodecId codec) {
  switch (codec) {
    case CodecId::kH264:
    case CodecId::kHevc:
    case CodecId::kVp9:
    case CodecId::kAv1:
    case CodecId::kAac:
    case CodecId::kOpus:
    case CodecId::kAc3:
    case CodecId::kEac3:
    case CodecId::kFlac:
      return true;
    case CodecId::kUnknown:
    case CodecId::kMp3:
    case CodecId::kVp8:
    case CodecId::kVorbis:
    case CodecId::kTheora:
      return false;
  }
  return false;
}

std::string MimeTypeFor(const StreamInfo& stream) {
  std::string container =
      stream.type() == StreamType::kVideo ? "video/mp4" : "audio/mp4";
  if (stream.codec_string.empty()) {
    return container;
  }
  return absl::StrCat(container, "; codecs=\"", stream.codec_string, "\"");
}

constexpr size_t kWebCodecsVideoMaxUnits = 6;

struct Lease {
  bool held = false;
  OutputPath path = OutputPath::kMse;
};

struct WebCodecsSession {
  Player* player = nullptr;
  std::shared_ptr<PlayerCallbacks> callbacks;
  SeekTicket ticket = 0;
  double rate = 1.0;
  std::optional<VideoInfo> video;
  WebAudioSink* audio = nullptr;
};

class SessionAudioSink final : public AudioSink {
 public:
  SessionAudioSink(std::unique_ptr<WebAudioSink> sink,
                   std::shared_ptr<WebCodecsSession> session)
      : sink_(std::move(sink)), session_(std::move(session)) {
    session_->audio = sink_.get();
  }

  SessionAudioSink(const SessionAudioSink&) = delete;
  SessionAudioSink& operator=(const SessionAudioSink&) = delete;

  ~SessionAudioSink() override {
    if (session_->audio == sink_.get()) {
      session_->audio = nullptr;
    }
  }

  absl::Status Start(AudioInfo format,
                     std::shared_ptr<AudioSource> audio) override {
    return sink_->Start(format, std::move(audio));
  }
  [[nodiscard]] absl::StatusOr<TimeDelta> GetOutputLatency() const override {
    return sink_->GetOutputLatency();
  }
  absl::Status Stop() override { return sink_->Stop(); }

 private:
  std::unique_ptr<WebAudioSink> sink_;
  std::shared_ptr<WebCodecsSession> session_;
};

class LeasedPlayer final : public Player {
 public:
  LeasedPlayer(std::unique_ptr<Player> player, std::shared_ptr<Lease> lease,
               std::shared_ptr<WebCodecsSession> session = nullptr)
      : player_(std::move(player)),
        lease_(std::move(lease)),
        session_(std::move(session)) {}

  LeasedPlayer(const LeasedPlayer&) = delete;
  LeasedPlayer& operator=(const LeasedPlayer&) = delete;

  ~LeasedPlayer() override {
    static_cast<void>(Stop());
    player_.reset();
    lease_->held = false;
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
    const absl::Status status = player_->Seek(ticket, position);
    if (status.ok()) {
      NoteDiscontinuity(ticket);
    }
    return status;
  }
  absl::Status Flush(SeekTicket ticket) override {
    const absl::Status status = player_->Flush(ticket);
    if (status.ok()) {
      NoteDiscontinuity(ticket);
    }
    return status;
  }
  absl::Status TruncateTrack(SeekTicket ticket, uint32_t track_id,
                             MediaTime from) override {
    return player_->TruncateTrack(ticket, track_id, from);
  }
  absl::Status SetPlaybackRate(double rate) override {
    const absl::Status status = player_->SetPlaybackRate(rate);
    if (status.ok() && session_ != nullptr) {
      session_->rate = rate;
      if (session_->audio != nullptr) {
        if (rate > 0.0) {
          session_->audio->Resume();
        } else {
          session_->audio->Pause();
        }
      }
    }
    return status;
  }
  absl::Status SetPreservesPitch(bool preserves_pitch) override {
    return player_->SetPreservesPitch(preserves_pitch);
  }
  absl::Status SetVolume(double volume) override {
    return player_->SetVolume(volume);
  }
  absl::Status SetBounds(uint32_t track_id, OutputBounds bounds) override {
    return player_->SetBounds(track_id, bounds);
  }
  [[nodiscard]] absl::StatusOr<PlaybackSnapshot> GetSnapshot() const override {
    return player_->GetSnapshot();
  }
  [[nodiscard]] absl::StatusOr<std::optional<DecodedVideoFrame>>
  GetCurrentFrame(uint32_t track_id) const override {
    return player_->GetCurrentFrame(track_id);
  }
  absl::Status Stop() override {
    const auto status = player_->Stop();
    if (status.ok() && session_ != nullptr) {
      session_->player = nullptr;
      session_->callbacks.reset();
    }
    return status;
  }

 private:
  void NoteDiscontinuity(SeekTicket ticket) {
    if (session_ == nullptr) {
      return;
    }
    session_->ticket = ticket;
    if (session_->audio != nullptr) {
      session_->audio->Flush();
    }
  }

  std::unique_ptr<Player> player_;
  std::shared_ptr<Lease> lease_;
  std::shared_ptr<WebCodecsSession> session_;
};

class WebPort final : public Port, public PortableAudioConverterProvider {
 public:
  explicit WebPort(WebPortOptions options)
      : options_(std::move(options)),
        muxers_(options_.muxers ? std::move(options_.muxers)
                                : CreateMp4FragmentMuxerFactory()),
        lease_(std::make_shared<Lease>()),
        http_provider_(std::make_shared<HttpByteStreamProvider>(
            options_.transport, options_.http)) {}

  absl::StatusOr<PortLimits> GetLimits() const override {
    return PortLimits{.api_version = kApiVersion,
                      .max_players = 1,
                      .truncation_guard = options_.mse.truncation_guard};
  }

  absl::StatusOr<std::unique_ptr<Player>> CreatePlayer(
      PlayerConfig config,
      std::shared_ptr<PlayerCallbacks> callbacks) override {
    if (options_.output == nullptr) {
      return absl::FailedPreconditionError(
          "attach a media element before creating a player");
    }
    if (lease_->held) {
      return absl::ResourceExhaustedError("the web port has one media element");
    }
    if (control_runner_ == nullptr) {
      return absl::FailedPreconditionError(
          "set a control task runner before creating a player");
    }
    OutputPath path = OutputPath::kMse;
    bool preference_unavailable = options_.frame_output == nullptr &&
                                  options_.output->PreferredOutputPath() ==
                                      OutputPathPreference::kWebCodecs;
    if (options_.frame_output != nullptr) {
      auto choice = ChooseOutputPath(config);
      if (!choice.ok()) {
        return choice.status();
      }
      path = choice->path;
      preference_unavailable = choice->preference_unavailable;
    }
    if (preference_unavailable) {
      static_cast<void>(
          Log(LogLevel::kWarning,
              "the preferred web output path cannot play this media"));
    }
    return path == OutputPath::kMse
               ? CreateMediaSourcePlayer(std::move(config),
                                         std::move(callbacks))
               : CreateWebCodecsPlayer(std::move(config), std::move(callbacks));
  }

  absl::StatusOr<DecodingCapability> QueryDecoding(
      const CapabilityRequest& request) const override {
    DecodingCapability capability;
    capability.preferred_output_mode = OutputMode::kPunchOut;
    capability.accepts_fragments = false;
    if (options_.output == nullptr || !request.key_system.empty() ||
        request.encryption_scheme.has_value() ||
        request.stream.type() == StreamType::kText) {
      return capability;
    }
    if (MediaSourcePlays(request.stream)) {
      capability.supported = true;
      capability.smooth = true;
      return capability;
    }
    if (options_.output->DeviceRequiresMse() || !request.hdr_format.empty() ||
        IsHighDynamicRange(request.stream)) {
      return capability;
    }
    const CodecSupport support = WebCodecsSupport(request.stream);
    if (support != CodecSupport::kUnsupported) {
      capability.supported = true;
      capability.smooth = support == CodecSupport::kSupported;
      capability.preferred_output_mode = OutputMode::kTexture;
    }
    return capability;
  }

  absl::StatusOr<bool> CanChangeType(const StreamConfig& from,
                                     const StreamConfig& to) const override {
    if (options_.output == nullptr || from.info.type() != to.info.type()) {
      return false;
    }
    if (lease_->held && lease_->path == OutputPath::kWebCodecs) {
      return !to.encryption_scheme.has_value() &&
             !IsHighDynamicRange(to.info) &&
             WebCodecsSupport(to.info) != CodecSupport::kUnsupported;
    }
    if (!IsFragmentedMp4Codec(to.info.codec)) {
      return false;
    }
    const std::string target = MimeTypeFor(to.info);
    if (target == MimeTypeFor(from.info)) {
      return true;
    }
    return options_.output->SupportsChangeType() &&
           options_.output->IsTypeSupported(target);
  }

  absl::StatusOr<std::vector<DecoderCandidate>> GetDecoderCandidates(
      StreamType type) const override {
    if (options_.frame_output == nullptr ||
        (type != StreamType::kAudio && type != StreamType::kVideo)) {
      return std::vector<DecoderCandidate>{};
    }
    return GetWebCodecsCandidates(type, decoder_settings_);
  }

  absl::StatusOr<std::unique_ptr<Decoder>> CreateDecoder(
      const DecoderCandidate& candidate, StreamConfig config, SeekTicket ticket,
      std::shared_ptr<DecoderCallbacks> callbacks) override {
    if (options_.frame_output == nullptr) {
      return absl::UnimplementedError("the web port decodes in the browser");
    }
    return CreateWebCodecsDecoder(options_.frame_output, candidate, config,
                                  ticket, std::move(callbacks));
  }

  absl::StatusOr<std::unique_ptr<VideoSink>> CreateVideoSink(
      OutputMode mode) override {
    if (options_.frame_output == nullptr || mode != OutputMode::kTexture) {
      return absl::UnimplementedError("the media element is the video output");
    }
    const auto session = session_.lock();
    if (session == nullptr) {
      return absl::FailedPreconditionError(
          "a canvas video sink belongs to a WebCodecs player");
    }
    auto driver = options_.frame_output->CreateCanvasDriver();
    if (!driver.ok()) {
      return driver.status();
    }
    auto sink = std::make_unique<CanvasVideoSink>(
        std::shared_ptr<CanvasDriver>(*std::move(driver)),
        MediaClockOf(session));
    if (session->video.has_value()) {
      sink->SetVideoInfo(*session->video);
    }
    return std::unique_ptr<VideoSink>(std::move(sink));
  }

  absl::StatusOr<std::unique_ptr<AudioSink>> CreateAudioSink() override {
    if (options_.frame_output == nullptr) {
      return absl::UnimplementedError("the media element is the audio output");
    }
    const auto session = session_.lock();
    if (session == nullptr) {
      return absl::FailedPreconditionError(
          "a web audio sink belongs to a WebCodecs player");
    }
    auto driver = options_.frame_output->CreateAudioOutputDriver();
    if (!driver.ok()) {
      return driver.status();
    }
    const std::weak_ptr<WebCodecsSession> weak = session_;
    auto sink = std::make_unique<WebAudioSink>(
        *std::move(driver), [weak](PortError error) {
          const auto session = weak.lock();
          if (session == nullptr || session->callbacks == nullptr) {
            return;
          }
          const CallbackScope scope;
          static_cast<void>(session->callbacks->OnEvent(PlayerEvent{
              .ticket = session->ticket, .detail = std::move(error)}));
        });
    return std::unique_ptr<AudioSink>(
        std::make_unique<SessionAudioSink>(std::move(sink), session));
  }

  absl::StatusOr<std::shared_ptr<ControlTaskRunner>> CreateTaskRunner(
      TaskPriority priority, BlockingPolicy blocking) override {
    static_cast<void>(priority);
    static_cast<void>(blocking);
    return absl::UnimplementedError(
        "the embedder supplies the control task runner");
  }

  absl::StatusOr<std::shared_ptr<HttpTransport>> GetHttpTransport() override {
    if (options_.transport == nullptr) {
      return absl::FailedPreconditionError("the web port has no transport");
    }
    return options_.transport;
  }

  [[nodiscard]] std::vector<std::shared_ptr<ByteStreamProvider>>
  ByteStreamProviders() const override {
    return {http_provider_};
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
    return FallbackProbe{.supported = false, .container = {}};
  }

  absl::StatusOr<std::unique_ptr<FallbackDemuxer>> OpenFallbackDemuxer(
      FallbackDemuxerRequest request,
      std::shared_ptr<FallbackByteSource> source,
      std::shared_ptr<FallbackDemuxerCallbacks> callbacks) override {
    static_cast<void>(request);
    static_cast<void>(source);
    static_cast<void>(callbacks);
    return absl::UnimplementedError("the web port has no fallback demuxer");
  }

  absl::Status Log(LogLevel level, std::string_view redacted_message) override {
    if (options_.log) {
      options_.log(level, redacted_message);
    }
    return absl::OkStatus();
  }

  absl::StatusOr<CaptionPreferences> GetCaptionPreferences() const override {
    return CaptionPreferences{};
  }

  absl::Status SetCaptionPreferencesObserver(
      std::shared_ptr<CaptionPreferencesObserver> observer) override {
    caption_observer_ = std::move(observer);
    return absl::OkStatus();
  }

  [[nodiscard]] BufferBudgets GetBufferBudgets() const override {
    return options_.buffer_budgets;
  }

  absl::Status SetControlTaskRunner(
      const std::shared_ptr<ControlTaskRunner>& runner) override {
    if (runner == nullptr) {
      return absl::InvalidArgumentError("a control task runner is required");
    }
    control_runner_ = runner;
    return absl::OkStatus();
  }

  absl::Status SetMemoryPressureObserver(
      std::shared_ptr<MemoryPressureObserver> observer) override {
    pressure_observer_ = std::move(observer);
    return absl::OkStatus();
  }

 private:
  static MediaClock MediaClockOf(const std::shared_ptr<WebCodecsSession>& s) {
    const std::weak_ptr<WebCodecsSession> weak = s;
    return [weak]() -> std::optional<MediaClockReading> {
      const auto session = weak.lock();
      if (session == nullptr || session->player == nullptr) {
        return std::nullopt;
      }
      const auto snapshot = session->player->GetSnapshot();
      if (!snapshot.ok()) {
        return std::nullopt;
      }
      return MediaClockReading{.time = snapshot->media_time,
                               .rate = session->rate};
    };
  }

  [[nodiscard]] bool MediaSourcePlays(const StreamInfo& info) const {
    return options_.output != nullptr && IsFragmentedMp4Codec(info.codec) &&
           info.type() != StreamType::kText &&
           options_.output->IsTypeSupported(MimeTypeFor(info));
  }

  [[nodiscard]] CodecSupport WebCodecsSupport(const StreamInfo& info) const {
    if (options_.frame_output == nullptr ||
        (info.type() != StreamType::kAudio &&
         info.type() != StreamType::kVideo)) {
      return CodecSupport::kUnsupported;
    }
    const std::optional<std::string> codec = WebCodecsCodecString(info);
    if (!codec.has_value()) {
      return CodecSupport::kUnsupported;
    }
    return options_.frame_output->SupportsCodec(info.type(), *codec);
  }

  absl::StatusOr<OutputPathChoice> ChooseOutputPath(
      const PlayerConfig& config) const {
    OutputPathInputs inputs;
    inputs.preference = options_.output->PreferredOutputPath();
    inputs.device_requires_mse = options_.output->DeviceRequiresMse();
    bool media = false;
    for (const StreamConfig& stream : config.streams) {
      media = media || stream.info.type() == StreamType::kAudio ||
              stream.info.type() == StreamType::kVideo;
      inputs.streams.push_back(DescribeStream(
          stream, MediaSourcePlays(stream.info),
          !stream.encryption_scheme.has_value() &&
              !IsHighDynamicRange(stream.info) &&
              WebCodecsSupport(stream.info) != CodecSupport::kUnsupported));
    }
    if (!media) {
      return OutputPathChoice{.path = OutputPath::kMse,
                              .reason = OutputPathReason::kPreferred,
                              .preference_unavailable = false};
    }
    return SelectOutputPath(inputs);
  }

  absl::StatusOr<std::unique_ptr<Player>> CreateMediaSourcePlayer(
      PlayerConfig config, std::shared_ptr<PlayerCallbacks> callbacks) {
    for (StreamConfig& stream : config.streams) {
      if (stream.info.type() == StreamType::kVideo) {
        stream.output_mode = OutputMode::kPunchOut;
      }
    }
    auto created = CreateMsePlayer(config, std::move(callbacks),
                                   {.driver = options_.output->CreateDriver(),
                                    .muxers = muxers_,
                                    .control = control_runner_,
                                    .now = options_.now,
                                    .options = options_.mse});
    if (!created.ok()) {
      return created.status();
    }
    session_.reset();
    lease_->held = true;
    lease_->path = OutputPath::kMse;
    return std::unique_ptr<Player>(
        std::make_unique<LeasedPlayer>(*std::move(created), lease_));
  }

  absl::StatusOr<std::unique_ptr<Player>> CreateWebCodecsPlayer(
      PlayerConfig config, std::shared_ptr<PlayerCallbacks> callbacks) {
    const auto stream_type = [](const StreamConfig& stream) noexcept {
      return stream.info.type();
    };
    if (std::ranges::count(config.streams, StreamType::kVideo, stream_type) >
            1 ||
        std::ranges::count(config.streams, StreamType::kAudio, stream_type) >
            1) {
      return absl::UnimplementedError(
          "one video and one audio stream are supported");
    }
    auto session = std::make_shared<WebCodecsSession>();
    session->callbacks = callbacks;
    session->ticket = config.initial_ticket;
    session->rate = config.playback_rate;
    for (StreamConfig& stream : config.streams) {
      if (stream.info.type() != StreamType::kVideo) {
        continue;
      }
      stream.output_mode = OutputMode::kTexture;
      if (!session->video.has_value()) {
        if (const auto* video = std::get_if<VideoInfo>(&stream.info.format)) {
          session->video = *video;
        }
      }
    }
    decoder_settings_ = config.decoder;
    ClearAudioConverters();
    session_ = session;
    StreamFlowLimits video_limits =
        PresentationController::DefaultLimits(StreamType::kVideo);
    video_limits.max_units = kWebCodecsVideoMaxUnits;
    const auto now = options_.now;
    auto created = CreateReferencePlayer(
        std::move(config), std::move(callbacks), *this, control_runner_,
        [now] { return absl::ToInt64Microseconds(now()); },
        ReferencePlayerOptions{.video_limits = video_limits,
                               .audio_limits = std::nullopt,
                               .has_pending_audio = [session] {
                                 return session->audio != nullptr &&
                                        session->audio->HasPendingFrames();
                               }});
    if (!created.ok()) {
      session_.reset();
      return created.status();
    }
    session->player = created->get();
    lease_->held = true;
    lease_->path = OutputPath::kWebCodecs;
    return std::unique_ptr<Player>(std::make_unique<LeasedPlayer>(
        *std::move(created), lease_, std::move(session)));
  }

  WebPortOptions options_;
  std::shared_ptr<FragmentMuxerFactory> muxers_;
  std::shared_ptr<Lease> lease_;
  std::weak_ptr<WebCodecsSession> session_;
  DecoderSettings decoder_settings_;
  std::shared_ptr<HttpByteStreamProvider> http_provider_;
  std::shared_ptr<ControlTaskRunner> control_runner_;
  std::shared_ptr<CaptionPreferencesObserver> caption_observer_;
  std::shared_ptr<MemoryPressureObserver> pressure_observer_;
};

}

absl::StatusOr<std::unique_ptr<Port>> CreateWebPort(WebPortOptions options) {
  if (!options.now) {
    return absl::InvalidArgumentError("the web port needs a clock");
  }
  return std::unique_ptr<Port>(std::make_unique<WebPort>(std::move(options)));
}

}
