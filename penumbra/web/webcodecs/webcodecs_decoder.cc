#include "penumbra/web/webcodecs/webcodecs_decoder.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <map>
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
#include "penumbra/interface/callback_dispatcher.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/decoder_types.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/web/webcodecs/codec_configuration.h"
#include "penumbra/web/webcodecs/frame_output.h"

namespace penumbra::web {
namespace {

constexpr std::string_view kCandidate = "webcodecs";
constexpr std::string_view kHardwareCandidate = "webcodecs-hardware";
constexpr std::string_view kSoftwareCandidate = "webcodecs-software";
constexpr size_t kMaxTimingEntries = 256;
constexpr size_t kOpusPreSkipLowByte = 10;
constexpr size_t kOpusPreSkipHighByte = 11;

using EventDetail = std::variant<NeedsData, DecodedVideoFrame,
                                 DecodedAudioBuffer, StateChanged, PortError>;

struct SampleTiming {
  MediaTime presentation = MediaTime::Unknown();
  TimeDelta duration = TimeDelta::Unknown();
  Timestamp trim_start;
  Timestamp trim_end;
};

std::optional<HardwareAcceleration> AccelerationOf(std::string_view name) {
  if (name == kCandidate) {
    return HardwareAcceleration::kNoPreference;
  }
  if (name == kHardwareCandidate) {
    return HardwareAcceleration::kPreferHardware;
  }
  if (name == kSoftwareCandidate) {
    return HardwareAcceleration::kPreferSoftware;
  }
  return std::nullopt;
}

DecoderCandidate MakeCandidate(std::string_view name, DecoderKind kind,
                               StreamType type) {
  DecoderCandidate candidate;
  candidate.name = std::string(name);
  candidate.kind = kind;
  if (type == StreamType::kVideo) {
    candidate.output = DecoderOutput::kGpuSurface;
    candidate.codecs = {CodecId::kH264, CodecId::kHevc, CodecId::kVp8,
                        CodecId::kVp9, CodecId::kAv1};
  } else {
    candidate.output = DecoderOutput::kCpuBuffer;
    candidate.codecs = {CodecId::kAac,    CodecId::kMp3,  CodecId::kOpus,
                        CodecId::kVorbis, CodecId::kFlac, CodecId::kUnknown};
  }
  return candidate;
}

std::optional<int64_t> MicrosOf(Timestamp timestamp) {
  if (!timestamp.is_known()) {
    return std::nullopt;
  }
  const auto time = ToMediaTime(timestamp, Rounding::kNearest);
  if (!time.has_value() || !time->is_finite()) {
    return std::nullopt;
  }
  return time->InMicroseconds();
}

size_t TrimFrames(Timestamp trim, Rational period, size_t frames) {
  if (!trim.is_known() || trim.value <= 0) {
    return 0;
  }
  const auto scaled = Rescale(trim, period, Rounding::kNearest);
  if (!scaled.has_value()) {
    return frames;
  }
  return static_cast<size_t>(
      std::clamp<int64_t>(scaled->value, 0, static_cast<int64_t>(frames)));
}

class WebCodecsDecoder final : public Decoder {
 public:
  WebCodecsDecoder(std::shared_ptr<FrameOutput> output,
                   std::shared_ptr<DecoderCallbacks> callbacks,
                   const StreamConfig& config, CodecConfiguration configuration,
                   SeekTicket ticket)
      : output_(std::move(output)),
        callbacks_(std::move(callbacks)),
        info_(config.info),
        configuration_(std::move(configuration)),
        track_id_(config.info.track_id),
        type_(config.info.type()),
        ticket_(ticket),
        need_key_(config.info.type() == StreamType::kVideo) {}

  ~WebCodecsDecoder() override { static_cast<void>(WebCodecsDecoder::Stop()); }

  WebCodecsDecoder(const WebCodecsDecoder&) = delete;
  WebCodecsDecoder& operator=(const WebCodecsDecoder&) = delete;
  WebCodecsDecoder(WebCodecsDecoder&&) = delete;
  WebCodecsDecoder& operator=(WebCodecsDecoder&&) = delete;

  absl::Status Start() {
    receiver_ = std::make_shared<Receiver>(this, output_);
    auto driver = output_->CreateCodecDriver(type_, receiver_);
    if (!driver.ok()) {
      return driver.status();
    }
    driver_ = *std::move(driver);
    return Configure();
  }

  absl::Status WriteSamples(SeekTicket ticket,
                            std::span<const EncodedSample> samples) override {
    PortCallScope const scope;
    if (auto status = CheckUsable(ticket); !status.ok() || ticket < ticket_) {
      return status;
    }
    if (grant_ == 0 || eos_requested_) {
      return absl::FailedPreconditionError("write without an active grant");
    }
    if (samples.empty() || samples.size() > grant_) {
      return absl::InvalidArgumentError("write does not match the grant");
    }
    auto chunks = PrepareChunks(samples);
    if (!chunks.ok()) {
      return chunks.status();
    }
    grant_ = 0;
    for (const PendingChunk& pending : *chunks) {
      if (need_key_ && !pending.chunk.key) {
        continue;
      }
      need_key_ = false;
      Remember(pending);
      if (auto status = driver_->Decode(pending.chunk); !status.ok()) {
        return status;
      }
    }
    MaybeGrant();
    return delivery_;
  }

  absl::Status EndOfStream(SeekTicket ticket) override {
    PortCallScope const scope;
    if (auto status = CheckUsable(ticket); !status.ok() || ticket < ticket_) {
      return status;
    }
    if (grant_ == 0 || eos_requested_) {
      return absl::FailedPreconditionError("end of stream without a grant");
    }
    grant_ = 0;
    eos_requested_ = true;
    if (configured_) {
      driver_->Flush();
    }
    return delivery_;
  }

  absl::Status Flush(SeekTicket ticket) override {
    PortCallScope const scope;
    if (stopped_) {
      return absl::FailedPreconditionError("decoder is stopped");
    }
    if (ticket <= ticket_) {
      return absl::InvalidArgumentError("flush ticket must increase");
    }
    ticket_ = ticket;
    failed_ = false;
    grant_ = 0;
    eos_requested_ = false;
    eos_reported_ = false;
    need_key_ = type_ == StreamType::kVideo;
    ForgetTiming();
    configured_ = false;
    driver_->Reset();
    if (auto status = Configure(); !status.ok()) {
      failed_ = true;
      return status;
    }
    return delivery_;
  }

  absl::Status Stop() override {
    PortCallScope const scope;
    if (stopped_) {
      return absl::OkStatus();
    }
    stopped_ = true;
    if (receiver_ != nullptr) {
      receiver_->Detach();
    }
    if (driver_ != nullptr) {
      driver_->Close();
    }
    ForgetTiming();
    return absl::OkStatus();
  }

 private:
  struct PendingChunk {
    EncodedChunk chunk;
    SampleTiming timing;
  };

  class Receiver final : public CodecDriverSink {
   public:
    Receiver(WebCodecsDecoder* owner, std::weak_ptr<FrameOutput> output)
        : owner_(owner), output_(std::move(output)) {}

    void Detach() { owner_ = nullptr; }

    void OnConfigured(uint64_t configuration) override {
      if (owner_ != nullptr) {
        owner_->OnConfigured(configuration);
      }
    }

    void OnVideoFrame(const VideoFrameOutput& frame) override {
      auto output = output_.lock();
      if (output == nullptr) {
        return;
      }
      auto storage = MakeFrameStorage(std::move(output), frame.frame);
      if (owner_ != nullptr) {
        owner_->OnVideoFrame(frame, std::move(storage));
      }
    }

    void OnAudioData(const AudioDataOutput& data) override {
      if (owner_ != nullptr) {
        owner_->OnAudioData(data);
      }
    }

    void OnDequeue(uint64_t configuration, size_t decode_queue_size) override {
      static_cast<void>(decode_queue_size);
      if (owner_ != nullptr) {
        owner_->OnDequeue(configuration);
      }
    }

    void OnFlushed(uint64_t configuration) override {
      if (owner_ != nullptr) {
        owner_->OnFlushed(configuration);
      }
    }

    void OnFault(uint64_t configuration, CodecFault fault,
                 std::string_view message) override {
      if (owner_ != nullptr) {
        owner_->OnFault(configuration, fault, message);
      }
    }

   private:
    WebCodecsDecoder* owner_;
    std::weak_ptr<FrameOutput> output_;
  };

  absl::Status CheckUsable(SeekTicket ticket) const {
    if (stopped_) {
      return absl::FailedPreconditionError("decoder is stopped");
    }
    if (failed_) {
      return absl::FailedPreconditionError("decoder has failed");
    }
    if (!delivery_.ok()) {
      return delivery_;
    }
    if (ticket > ticket_) {
      return absl::InvalidArgumentError("wrong decoder ticket");
    }
    return absl::OkStatus();
  }

  absl::Status Configure() {
    CodecConfiguration browser_configuration = configuration_;
    if (info_.codec == CodecId::kOpus &&
        !browser_configuration.description.empty()) {
      browser_configuration.description.at(kOpusPreSkipLowByte) = 0;
      browser_configuration.description.at(kOpusPreSkipHighByte) = 0;
    }
    auto configuration = driver_->Configure(browser_configuration);
    if (!configuration.ok()) {
      return configuration.status();
    }
    configuration_number_ = *configuration;
    return absl::OkStatus();
  }

  absl::StatusOr<std::vector<PendingChunk>> PrepareChunks(
      std::span<const EncodedSample> samples) {
    std::vector<PendingChunk> chunks;
    chunks.reserve(samples.size());
    for (const EncodedSample& sample : samples) {
      if (sample.track_id != track_id_ || sample.data.empty()) {
        return absl::InvalidArgumentError("invalid sample for the decoder");
      }
      if (sample.encryption.has_value()) {
        return absl::UnimplementedError(
            "encrypted samples are not decoded through WebCodecs");
      }
      if (sample.config_change != nullptr) {
        auto status = CheckConfigChange(*sample.config_change);
        if (!status.ok()) {
          return status;
        }
      }
      const auto micros =
          MicrosOf(sample.pts.is_known() ? sample.pts : sample.dts);
      if (!micros.has_value()) {
        return absl::InvalidArgumentError("sample has no usable timestamp");
      }
      PendingChunk pending;
      pending.timing.presentation = MediaTime::FromMicroseconds(*micros);
      pending.timing.trim_start = sample.trim_start;
      pending.timing.trim_end = sample.trim_end;
      pending.chunk.timestamp_us = *micros;
      pending.chunk.key = type_ == StreamType::kAudio || sample.key_frame;
      pending.chunk.data = sample.data.span();
      if (const auto duration =
              ToTimeDelta(sample.duration, Rounding::kNearest);
          duration.has_value() && duration->is_finite() &&
          *duration >= TimeDelta::Zero()) {
        pending.timing.duration = *duration;
        pending.chunk.duration_us = duration->InMicroseconds();
      }
      chunks.push_back(pending);
    }
    return chunks;
  }

  absl::Status CheckConfigChange(const StreamInfo& next) const {
    auto configuration =
        MakeCodecConfiguration(next, HardwareAcceleration::kNoPreference);
    if (!configuration.ok()) {
      return configuration.status();
    }
    const CodecConfiguration& current = configuration_;
    if (next.track_id != track_id_ || configuration->type != current.type ||
        configuration->codec != current.codec ||
        configuration->description != current.description ||
        configuration->coded_width != current.coded_width ||
        configuration->coded_height != current.coded_height ||
        configuration->display_width != current.display_width ||
        configuration->display_height != current.display_height ||
        configuration->sample_rate != current.sample_rate ||
        configuration->channel_count != current.channel_count ||
        (next.codec == CodecId::kAv1 &&
         !std::ranges::equal(next.codec_config.span(),
                             info_.codec_config.span())) ||
        next.nal_unit_framing != info_.nal_unit_framing ||
        next.nal_length_size != info_.nal_length_size ||
        next.aac_framing != info_.aac_framing || OutputMetadataChanged(next)) {
      return absl::UnimplementedError(
          "the stream configuration changed; recreate the decoder");
    }
    return absl::OkStatus();
  }

  [[nodiscard]] bool OutputMetadataChanged(const StreamInfo& next) const {
    if (const auto* video = std::get_if<VideoInfo>(&info_.format)) {
      return video->color != std::get<VideoInfo>(next.format).color;
    }
    return std::get<AudioInfo>(info_.format).channel_mask !=
           std::get<AudioInfo>(next.format).channel_mask;
  }

  void Remember(const PendingChunk& pending) {
    if (type_ == StreamType::kAudio) {
      if (audio_timing_.size() >= kMaxTimingEntries) {
        audio_timing_.pop_front();
      }
      audio_timing_.push_back(pending.timing);
      return;
    }
    if (timing_.size() >= kMaxTimingEntries) {
      timing_.erase(timing_.begin());
    }
    timing_.emplace(pending.chunk.timestamp_us, pending.timing);
  }

  void ForgetTiming() {
    timing_.clear();
    audio_timing_.clear();
    audio_offset_.reset();
    audio_next_output_.reset();
  }

  [[nodiscard]] std::deque<SampleTiming>::iterator FindAudioPacket(
      MediaTime timestamp, int64_t output_micros) {
    const MediaTime target =
        timestamp - audio_offset_.value_or(TimeDelta::FromMicroseconds(0));
    auto match = audio_timing_.end();
    TimeDelta closest = TimeDelta::Infinite();
    for (auto entry = audio_timing_.begin(); entry != audio_timing_.end();
         ++entry) {
      const TimeDelta distance = AbsoluteDistance(target, entry->presentation);
      if (distance < closest &&
          distance <=
              TimeDelta::FromMicroseconds(HalfSpan(*entry, output_micros))) {
        match = entry;
        closest = distance;
      }
    }
    return match;
  }

  [[nodiscard]] bool ContinuesAudioTimeline(MediaTime timestamp,
                                            int64_t output_micros) const {
    return audio_next_output_.has_value() &&
           AbsoluteDistance(timestamp, *audio_next_output_) <=
               TimeDelta::FromMicroseconds(output_micros / 2);
  }

  [[nodiscard]] static TimeDelta AbsoluteDistance(MediaTime a, MediaTime b) {
    return a < b ? b - a : a - b;
  }

  [[nodiscard]] static int64_t HalfSpan(const SampleTiming& packet,
                                        int64_t output_micros) {
    int64_t span = output_micros;
    if (packet.duration.is_finite()) {
      span = std::max(span, packet.duration.InMicroseconds());
    }
    return span / 2;
  }

  SampleTiming TakeAudioTiming(int64_t timestamp_us, int64_t output_micros) {
    SampleTiming unmatched;
    unmatched.presentation = MediaTime::FromMicroseconds(timestamp_us);
    const MediaTime timestamp = unmatched.presentation;
    const bool continues = ContinuesAudioTimeline(timestamp, output_micros);
    audio_next_output_ = timestamp + TimeDelta::FromMicroseconds(output_micros);
    auto match = FindAudioPacket(timestamp, output_micros);
    if (match == audio_timing_.end() && continues && !audio_timing_.empty()) {
      match = audio_timing_.begin();
    }
    if (match == audio_timing_.end()) {
      return unmatched;
    }
    const SampleTiming matched = *match;
    audio_offset_ = timestamp - matched.presentation;
    audio_timing_.erase(audio_timing_.begin(), match + 1);
    return matched;
  }

  SampleTiming TakeTiming(int64_t timestamp_us,
                          std::optional<int64_t> duration_us) {
    SampleTiming timing;
    timing.presentation = MediaTime::FromMicroseconds(timestamp_us);
    if (duration_us.has_value()) {
      timing.duration = TimeDelta::FromMicroseconds(*duration_us);
    }
    const auto found = timing_.lower_bound(timestamp_us);
    if (found != timing_.end() && found->first == timestamp_us) {
      const TimeDelta driver_duration = timing.duration;
      timing = found->second;
      if (timing.duration.is_unknown()) {
        timing.duration = driver_duration;
      }
      timing_.erase(found);
    }
    return timing;
  }

  void Deliver(EventDetail detail) {
    CallbackScope const scope;
    auto status =
        callbacks_->OnDecoded({.ticket = ticket_, .detail = std::move(detail)});
    if (!status.ok()) {
      delivery_ = std::move(status);
    }
  }

  void Fail(absl::Status status, PortErrorCategory category,
            RecoveryHint recovery) {
    failed_ = true;
    configured_ = false;
    Deliver(PortError{.status = std::move(status),
                      .category = category,
                      .recovery = recovery});
  }

  void MaybeGrant() {
    if (stopped_ || failed_ || !configured_ || eos_requested_ || grant_ != 0) {
      return;
    }
    const size_t queued = driver_->DecodeQueueSize();
    if (queued >= kMaxChunksInFlight) {
      return;
    }
    grant_ = kMaxChunksInFlight - queued;
    Deliver(NeedsData{.track_id = track_id_, .max_samples = grant_});
  }

  [[nodiscard]] bool Accepts(uint64_t configuration) const {
    return !stopped_ && !failed_ && configuration == configuration_number_;
  }

  void OnConfigured(uint64_t configuration) {
    if (!Accepts(configuration) || configured_) {
      return;
    }
    configured_ = true;
    if (eos_requested_) {
      driver_->Flush();
      return;
    }
    MaybeGrant();
  }

  void OnDequeue(uint64_t configuration) {
    if (Accepts(configuration)) {
      MaybeGrant();
    }
  }

  void OnFlushed(uint64_t configuration) {
    if (!Accepts(configuration) || !configured_ || !eos_requested_ ||
        eos_reported_) {
      return;
    }
    eos_reported_ = true;
    Deliver(StateChanged{.state = PlayerState::kEndOfStream,
                         .track_id = track_id_});
  }

  void OnVideoFrame(const VideoFrameOutput& frame,
                    std::shared_ptr<const void> storage) {
    if (!Accepts(frame.configuration)) {
      return;
    }
    const SampleTiming timing =
        TakeTiming(frame.timestamp_us, frame.duration_us);
    DecodedVideoFrame decoded;
    decoded.presentation_time = timing.presentation;
    decoded.duration = timing.duration;
    decoded.width =
        frame.display_width > 0 ? frame.display_width : frame.coded_width;
    decoded.height =
        frame.display_height > 0 ? frame.display_height : frame.coded_height;
    decoded.format = PixelFormat::kOpaque;
    if (const auto* video = std::get_if<VideoInfo>(&info_.format)) {
      decoded.color = video->color;
    }
    decoded.storage = std::move(storage);
    has_output_ = true;
    Deliver(std::move(decoded));
  }

  void OnAudioData(const AudioDataOutput& data) {
    if (!Accepts(data.configuration)) {
      return;
    }
    const auto channels = static_cast<size_t>(std::max(data.channel_count, 0));
    const auto frames = static_cast<size_t>(std::max(data.frame_count, 0));
    const auto period = Rational::Create(1, data.sample_rate);
    if (channels == 0 || channels > DecodedAudioBuffer::kMaxPlanes ||
        frames == 0 || data.sample_rate <= 0 || !period.has_value() ||
        data.planes.size() % channels != 0 ||
        data.planes.size() / channels != frames) {
      Fail(absl::InternalError("the browser produced an unusable audio buffer"),
           PortErrorCategory::kDecode, RecoveryHint::kRecreate);
      return;
    }
    const int64_t output_micros =
        static_cast<int64_t>(frames) * 1'000'000 / data.sample_rate;
    const SampleTiming timing =
        TakeAudioTiming(data.timestamp_us, output_micros);
    const size_t start = TrimFrames(timing.trim_start, *period, frames);
    const size_t end = TrimFrames(timing.trim_end, *period, frames - start);
    const size_t kept = frames - start - end;
    if (kept == 0) {
      return;
    }
    auto samples = std::make_shared<const std::vector<float>>(
        data.planes.begin(), data.planes.end());
    DecodedAudioBuffer buffer;
    buffer.presentation_time =
        timing.presentation + ToTimeDelta({.value = static_cast<int64_t>(start),
                                           .time_base = *period},
                                          Rounding::kNearest)
                                  .value_or(TimeDelta::Unknown());
    buffer.frame_count = static_cast<int32_t>(kept);
    buffer.sample_rate = data.sample_rate;
    buffer.channel_count = data.channel_count;
    if (const auto* audio = std::get_if<AudioInfo>(&info_.format);
        audio != nullptr &&
        std::cmp_equal(std::popcount(audio->channel_mask), channels)) {
      buffer.channel_mask = audio->channel_mask;
    }
    buffer.format = SampleFormat::kF32Planar;
    const std::span<const float> all(*samples);
    for (size_t channel = 0; channel < channels; ++channel) {
      buffer.planes.at(channel) = reinterpret_cast<const uint8_t*>(
          all.subspan((channel * frames) + start, kept).data());
    }
    buffer.storage = std::move(samples);
    has_output_ = true;
    Deliver(std::move(buffer));
  }

  void OnFault(uint64_t configuration, CodecFault fault,
               std::string_view message) {
    if (!Accepts(configuration)) {
      return;
    }
    switch (fault) {
      case CodecFault::kNotSupported:
        Fail(absl::UnimplementedError(absl::StrCat(
                 "the browser does not decode this stream: ", message)),
             PortErrorCategory::kCapability, RecoveryHint::kFatal);
        return;
      case CodecFault::kDecode:
        if (has_output_) {
          Resynchronise(message);
          return;
        }
        Fail(absl::InternalError(absl::StrCat(
                 "the browser failed before its first output: ", message)),
             PortErrorCategory::kDecode, RecoveryHint::kRecreate);
        return;
      case CodecFault::kReclaimed:
      case CodecFault::kInternal:
        Fail(absl::InternalError(
                 absl::StrCat("the browser codec failed: ", message)),
             PortErrorCategory::kDecode, RecoveryHint::kRecreate);
        return;
    }
  }

  void Resynchronise(std::string_view message) {
    Deliver(PortError{.status = absl::DataLossError(absl::StrCat(
                          "the browser could not decode a sample: ", message)),
                      .category = PortErrorCategory::kDecode,
                      .recovery = RecoveryHint::kTransient});
    need_key_ = type_ == StreamType::kVideo;
    ForgetTiming();
    configured_ = false;
    driver_->Reset();
    if (auto status = Configure(); !status.ok()) {
      Fail(std::move(status), PortErrorCategory::kDecode,
           RecoveryHint::kRecreate);
    }
  }

  std::shared_ptr<FrameOutput> output_;
  std::shared_ptr<DecoderCallbacks> callbacks_;
  StreamInfo info_;
  CodecConfiguration configuration_;
  uint32_t track_id_ = 0;
  StreamType type_ = StreamType::kVideo;
  SeekTicket ticket_ = 0;
  std::shared_ptr<Receiver> receiver_;
  std::unique_ptr<CodecDriver> driver_;
  uint64_t configuration_number_ = 0;
  size_t grant_ = 0;
  bool configured_ = false;
  bool need_key_ = false;
  bool has_output_ = false;
  bool eos_requested_ = false;
  bool eos_reported_ = false;
  bool failed_ = false;
  bool stopped_ = false;
  absl::Status delivery_;
  std::multimap<int64_t, SampleTiming> timing_;
  std::deque<SampleTiming> audio_timing_;
  std::optional<TimeDelta> audio_offset_;
  std::optional<MediaTime> audio_next_output_;
};

}

std::vector<DecoderCandidate> GetWebCodecsCandidates(
    StreamType type, const DecoderSettings& settings) {
  std::vector<DecoderCandidate> candidates;
  if (type == StreamType::kText) {
    return candidates;
  }
  if (type == StreamType::kAudio) {
    candidates.push_back(
        MakeCandidate(kCandidate, DecoderKind::kPlatformSoftware, type));
    return candidates;
  }
  switch (settings.prefer_hardware) {
    case HardwarePreference::kAuto:
      candidates.push_back(
          MakeCandidate(kCandidate, DecoderKind::kPlatformSoftware, type));
      break;
    case HardwarePreference::kAlways:
      candidates.push_back(
          MakeCandidate(kHardwareCandidate, DecoderKind::kHardware, type));
      candidates.push_back(MakeCandidate(kSoftwareCandidate,
                                         DecoderKind::kPlatformSoftware, type));
      break;
    case HardwarePreference::kNever:
      candidates.push_back(MakeCandidate(kSoftwareCandidate,
                                         DecoderKind::kPlatformSoftware, type));
      break;
  }
  return candidates;
}

absl::StatusOr<std::unique_ptr<Decoder>> CreateWebCodecsDecoder(
    std::shared_ptr<FrameOutput> output, const DecoderCandidate& candidate,
    const StreamConfig& config, SeekTicket ticket,
    std::shared_ptr<DecoderCallbacks> callbacks) {
  if (output == nullptr || callbacks == nullptr || ticket == 0) {
    return absl::InvalidArgumentError("invalid WebCodecs decoder arguments");
  }
  const StreamType type = config.info.type();
  if (type == StreamType::kText) {
    return absl::InvalidArgumentError("a text stream has no decoder");
  }
  const auto acceleration = AccelerationOf(candidate.name);
  if (!acceleration.has_value()) {
    return absl::InvalidArgumentError(
        absl::StrCat("unknown WebCodecs candidate ", candidate.name));
  }
  if (config.encryption_scheme.has_value()) {
    return absl::UnimplementedError(
        "encrypted streams are not decoded through WebCodecs");
  }
  auto configuration = MakeCodecConfiguration(
      config.info, type == StreamType::kVideo
                       ? *acceleration
                       : HardwareAcceleration::kNoPreference);
  if (!configuration.ok()) {
    return configuration.status();
  }
  if (output->SupportsCodec(type, configuration->codec) ==
      CodecSupport::kUnsupported) {
    return absl::UnimplementedError(
        absl::StrCat("the browser has no decoder for ", configuration->codec));
  }
  auto decoder = std::make_unique<WebCodecsDecoder>(
      std::move(output), std::move(callbacks), config,
      *std::move(configuration), ticket);
  if (auto status = decoder->Start(); !status.ok()) {
    return status;
  }
  return std::unique_ptr<Decoder>(std::move(decoder));
}

}
