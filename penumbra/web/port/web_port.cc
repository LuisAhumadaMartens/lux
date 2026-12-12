#include "penumbra/web/port/web_port.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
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
#include "penumbra/web/mse/fragment_muxer.h"
#include "penumbra/web/mse/mp4_fragment_muxer.h"
#include "penumbra/web/mse/mse_player.h"
#include "penumbra/web/port/http_byte_stream_provider.h"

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

class LeasedPlayer final : public Player {
 public:
  LeasedPlayer(std::unique_ptr<Player> player, std::shared_ptr<bool> lease)
      : player_(std::move(player)), lease_(std::move(lease)) {}

  LeasedPlayer(const LeasedPlayer&) = delete;
  LeasedPlayer& operator=(const LeasedPlayer&) = delete;

  ~LeasedPlayer() override {
    static_cast<void>(player_->Stop());
    player_.reset();
    *lease_ = false;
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
  absl::Status TruncateTrack(SeekTicket ticket, uint32_t track_id,
                             MediaTime from) override {
    return player_->TruncateTrack(ticket, track_id, from);
  }
  absl::Status SetPlaybackRate(double rate) override {
    return player_->SetPlaybackRate(rate);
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
  absl::Status Stop() override { return player_->Stop(); }

 private:
  std::unique_ptr<Player> player_;
  std::shared_ptr<bool> lease_;
};

class WebPort final : public Port {
 public:
  explicit WebPort(WebPortOptions options)
      : options_(std::move(options)),
        muxers_(options_.muxers ? std::move(options_.muxers)
                                : CreateMp4FragmentMuxerFactory()),
        lease_(std::make_shared<bool>(false)),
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
    if (*lease_) {
      return absl::ResourceExhaustedError("the web port has one media element");
    }
    if (control_runner_ == nullptr) {
      return absl::FailedPreconditionError(
          "set a control task runner before creating a player");
    }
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
    *lease_ = true;
    return std::unique_ptr<Player>(
        std::make_unique<LeasedPlayer>(*std::move(created), lease_));
  }

  absl::StatusOr<DecodingCapability> QueryDecoding(
      const CapabilityRequest& request) const override {
    DecodingCapability capability;
    capability.preferred_output_mode = OutputMode::kPunchOut;
    capability.accepts_fragments = false;
    if (options_.output == nullptr || !request.key_system.empty() ||
        request.encryption_scheme.has_value() ||
        !IsFragmentedMp4Codec(request.stream.codec) ||
        request.stream.type() == StreamType::kText) {
      return capability;
    }
    capability.supported =
        options_.output->IsTypeSupported(MimeTypeFor(request.stream));
    capability.smooth = capability.supported;
    return capability;
  }

  absl::StatusOr<bool> CanChangeType(const StreamConfig& from,
                                     const StreamConfig& to) const override {
    if (options_.output == nullptr || from.info.type() != to.info.type() ||
        !IsFragmentedMp4Codec(to.info.codec)) {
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
    static_cast<void>(type);
    return std::vector<DecoderCandidate>{};
  }

  absl::StatusOr<std::unique_ptr<Decoder>> CreateDecoder(
      const DecoderCandidate& candidate, StreamConfig config, SeekTicket ticket,
      std::shared_ptr<DecoderCallbacks> callbacks) override {
    static_cast<void>(candidate);
    static_cast<void>(config);
    static_cast<void>(ticket);
    static_cast<void>(callbacks);
    return absl::UnimplementedError("the web port decodes in the browser");
  }

  absl::StatusOr<std::unique_ptr<VideoSink>> CreateVideoSink(
      OutputMode mode) override {
    static_cast<void>(mode);
    return absl::UnimplementedError("the media element is the video output");
  }

  absl::StatusOr<std::unique_ptr<AudioSink>> CreateAudioSink() override {
    return absl::UnimplementedError("the media element is the audio output");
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
  WebPortOptions options_;
  std::shared_ptr<FragmentMuxerFactory> muxers_;
  std::shared_ptr<bool> lease_;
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
