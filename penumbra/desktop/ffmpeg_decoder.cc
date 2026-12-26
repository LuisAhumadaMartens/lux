#include "penumbra/desktop/ffmpeg_decoder.h"

#include <algorithm>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "penumbra/desktop/decode_errors.h"
#include "penumbra/desktop/decoder_config.h"
#include "penumbra/desktop/decoder_table.h"
#include "penumbra/desktop/ffmpeg_frame.h"
#include "penumbra/desktop/worker_decoder.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/decoded_frame.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/stream_info.h"
#include "umbra/codec/nal_unit.h"

extern "C" {
#include "libavcodec/avcodec.h"
#include "libavcodec/codec.h"
#include "libavcodec/defs.h"
#include "libavcodec/packet.h"
#include "libavutil/avutil.h"
#include "libavutil/buffer.h"
#include "libavutil/channel_layout.h"
#include "libavutil/error.h"
#include "libavutil/frame.h"
#include "libavutil/hwcontext.h"
#include "libavutil/mem.h"
#include "libavutil/pixfmt.h"
#include "libavutil/rational.h"
}

namespace penumbra::desktop {
namespace {

constexpr size_t kVideoGrantSamples = 8;
constexpr size_t kAudioGrantSamples = 16;
constexpr int kSkipSamplesSideDataSize = 10;
constexpr int kMaxSendAttempts = 2;
constexpr int64_t kBufferAlignmentSlack = 63;

bool IsVideo(CodecId codec) {
  return codec == CodecId::kH264 || codec == CodecId::kHevc ||
         codec == CodecId::kVp8 || codec == CodecId::kVp9 ||
         codec == CodecId::kTheora || codec == CodecId::kAv1;
}

bool AcceptsNewExtradata(CodecId codec) {
  return codec == CodecId::kH264 || codec == CodecId::kHevc;
}

std::optional<AVRational> ToAvRational(Rational value) {
  constexpr int64_t kMax = std::numeric_limits<int>::max();
  if (!value.is_positive() || value.numerator() > kMax ||
      value.denominator() > kMax) {
    return std::nullopt;
  }
  return AVRational{static_cast<int>(value.numerator()),
                    static_cast<int>(value.denominator())};
}

void WriteLittleEndian32(std::span<uint8_t> destination, uint32_t value) {
  for (size_t index = 0; index < 4; ++index) {
    destination[index] = static_cast<uint8_t>(value >> (8 * index));
  }
}

int64_t TrimSamples(Timestamp trim, int sample_rate) {
  if (!trim.is_known() || sample_rate <= 0) {
    return 0;
  }
  const auto period = Rational::Create(1, sample_rate);
  if (!period.has_value()) {
    return 0;
  }
  const auto samples = Rescale(trim, *period, Rounding::kNearest);
  return samples.has_value() ? std::max<int64_t>(samples->value, 0) : 0;
}

AVPixelFormat SelectVideoToolboxFormat(AVCodecContext* /*context*/,
                                       const AVPixelFormat* formats) {
  const auto* found = std::ranges::find_if(
      std::ranges::subrange(formats, std::unreachable_sentinel),
      [](AVPixelFormat format) {
        return format == AV_PIX_FMT_VIDEOTOOLBOX || format == AV_PIX_FMT_NONE;
      });
  return *found;
}

}

void AvCodecContextDeleter::operator()(AVCodecContext* context) const {
  avcodec_free_context(&context);
}

void AvPacketDeleter::operator()(AVPacket* packet) const {
  av_packet_free(&packet);
}

absl::StatusOr<std::unique_ptr<Decoder>> FfmpegDecoder::Create(
    const AVCodec& codec, const StreamConfig& config, SeekTicket ticket,
    std::shared_ptr<DecoderCallbacks> callbacks,
    const FfmpegDecoderOptions& options) {
  if (options.video_threads < 0 || options.video_threads > kMaxVideoThreads) {
    return absl::InvalidArgumentError(
        absl::StrCat("decode.video.threads must be from 0 to ",
                     kMaxVideoThreads, ", not ", options.video_threads));
  }
  if (options.max_video_pixels < 1 ||
      options.max_video_pixels > kMaxPixelLimit) {
    return absl::InvalidArgumentError(
        absl::StrCat("the video pixel limit must be from 1 to ", kMaxPixelLimit,
                     ", not ", options.max_video_pixels));
  }
  absl::Status within_limit =
      CheckVideoPixelLimit(config.info, options.max_video_pixels);
  if (!within_limit.ok()) {
    return within_limit;
  }
  const size_t grant =
      IsVideo(config.info.codec) ? kVideoGrantSamples : kAudioGrantSamples;
  auto decoder = std::make_unique<FfmpegDecoder>(config.info, ticket,
                                                 std::move(callbacks), grant);
  auto status = decoder->Open(codec, config, options);
  if (!status.ok()) {
    return status;
  }
  decoder->Start();
  return decoder;
}

FfmpegDecoder::FfmpegDecoder(StreamInfo info, SeekTicket ticket,
                             std::shared_ptr<DecoderCallbacks> callbacks,
                             size_t grant_samples)
    : WorkerDecoder(info, ticket, std::move(callbacks), grant_samples),
      info_(std::move(info)) {}

FfmpegDecoder::~FfmpegDecoder() { (void)Stop(); }

absl::Status FfmpegDecoder::Open(const AVCodec& codec,
                                 const StreamConfig& config,
                                 const FfmpegDecoderOptions& options) {
  const StreamInfo& info = config.info;
  type_ = IsVideo(info.codec) ? StreamType::kVideo : StreamType::kAudio;
  time_base_ =
      info.time_base.is_positive() ? info.time_base : kMicrosecondTimeBase;
  const auto time_base = ToAvRational(time_base_);
  if (!time_base.has_value()) {
    return DecoderInitializationError("the stream time base is out of range");
  }
  auto extradata = FfmpegExtradata(info);
  if (!extradata.ok()) {
    return extradata.status();
  }
  extradata_ = *std::move(extradata);

  context_.reset(avcodec_alloc_context3(&codec));
  packet_.reset(av_packet_alloc());
  scratch_ = AllocateAvFrame();
  if (context_ == nullptr || packet_ == nullptr || scratch_ == nullptr) {
    return DecoderInitializationError("out of memory");
  }
  context_->pkt_timebase = *time_base;
  if (!extradata_.empty()) {
    auto* buffer = static_cast<uint8_t*>(
        av_mallocz(extradata_.size() + AV_INPUT_BUFFER_PADDING_SIZE));
    if (buffer == nullptr) {
      return DecoderInitializationError("out of memory");
    }
    std::memcpy(buffer, extradata_.data(), extradata_.size());
    context_->extradata = buffer;
    context_->extradata_size = static_cast<int>(extradata_.size());
  }
  if (const auto* video = std::get_if<VideoInfo>(&info.format)) {
    frame_rate_ = video->frame_rate;
    context_->thread_count = options.video_threads;
    context_->thread_type = FF_THREAD_FRAME | FF_THREAD_SLICE;
    max_video_pixels_ = options.max_video_pixels;
    context_->max_pixels =
        max_video_pixels_ +
        (kBufferAlignmentSlack * MaxVideoDimension(max_video_pixels_));
    context_->opaque = this;
    context_->get_buffer2 = RequestBuffer;
    if (options.hardware_frame_wrapper != nullptr) {
      hardware_frame_wrapper_ = options.hardware_frame_wrapper;
      absl::Status hardware = OpenHardware(codec);
      if (!hardware.ok()) {
        return hardware;
      }
    }
  } else if (const auto* audio = std::get_if<AudioInfo>(&info.format)) {
    if (audio->sample_rate > 0) {
      context_->sample_rate = audio->sample_rate;
    }
    if (audio->channel_count > 0) {
      av_channel_layout_default(&context_->ch_layout, audio->channel_count);
    }
  }
  const int opened = avcodec_open2(context_.get(), &codec, nullptr);
  if (opened < 0) {
    return DecoderInitializationError(absl::StrCat(
        "avcodec_open2 for ", codec.name, ": ", AvErrorText(opened)));
  }
  return absl::OkStatus();
}

absl::Status FfmpegDecoder::OpenHardware(const AVCodec& codec) {
  if (!HasVideoToolboxCandidate(info_.codec)) {
    return DecoderInitializationError(
        absl::StrCat("VideoToolbox decoding is not offered for ", codec.name));
  }
  AVBufferRef* device = nullptr;
  const int created = av_hwdevice_ctx_create(
      &device, AV_HWDEVICE_TYPE_VIDEOTOOLBOX, nullptr, nullptr, 0);
  if (created < 0) {
    return DecoderInitializationError(
        absl::StrCat("the VideoToolbox device: ", AvErrorText(created)));
  }
  context_->hw_device_ctx = device;
  context_->get_format = SelectVideoToolboxFormat;
  context_->thread_count = 1;
  context_->thread_type = 0;
  return absl::OkStatus();
}

int FfmpegDecoder::RequestBuffer(AVCodecContext* context, AVFrame* frame,
                                 int flags) {
  const auto* decoder = static_cast<const FfmpegDecoder*>(context->opaque);
  if (!WithinVideoPictureLimit(frame->width, frame->height,
                               decoder->max_video_pixels_)) {
    return AVERROR(EINVAL);
  }
  return avcodec_default_get_buffer2(context, frame, flags);
}

int64_t FfmpegDecoder::ToStreamTicks(Timestamp timestamp) const {
  if (!timestamp.is_known()) {
    return AV_NOPTS_VALUE;
  }
  if (timestamp.time_base == time_base_) {
    return timestamp.value;
  }
  const auto converted = Rescale(timestamp, time_base_, Rounding::kNearest);
  return converted.has_value() ? converted->value : AV_NOPTS_VALUE;
}

absl::Status FfmpegDecoder::CheckConfigChange(const StreamInfo& from,
                                              const StreamInfo& to) const {
  if (to.codec != from.codec || to.type() != from.type()) {
    return absl::UnimplementedError(
        "a codec change needs a new decoder instance");
  }
  const auto* audio_from = std::get_if<AudioInfo>(&from.format);
  const auto* audio_to = std::get_if<AudioInfo>(&to.format);
  if (to.codec == CodecId::kPcm && audio_from != nullptr &&
      audio_to != nullptr &&
      (audio_from->sample_format != audio_to->sample_format ||
       audio_from->sample_rate != audio_to->sample_rate ||
       audio_from->channel_count != audio_to->channel_count)) {
    return absl::UnimplementedError(
        "a PCM layout change needs a new decoder instance");
  }
  const auto before = FfmpegExtradata(from);
  const auto after = FfmpegExtradata(to);
  if (!after.ok()) {
    return after.status();
  }
  if (before.ok() && *before != *after &&
      (!AcceptsNewExtradata(to.codec) || hardware_frame_wrapper_ != nullptr)) {
    return absl::UnimplementedError(
        "this decoder cannot take a new configuration in place");
  }
  return absl::OkStatus();
}

absl::Status FfmpegDecoder::ApplyConfigChange(
    AVPacket& packet, std::vector<uint8_t>& new_extradata) {
  if (!config_pending_) {
    return absl::OkStatus();
  }
  if (const auto* video = std::get_if<VideoInfo>(&info_.format)) {
    frame_rate_ = video->frame_rate;
  }
  auto extradata = FfmpegExtradata(info_);
  if (!extradata.ok() || *extradata == extradata_ || extradata->empty() ||
      !AcceptsNewExtradata(info_.codec)) {
    return absl::OkStatus();
  }
  uint8_t* side = av_packet_new_side_data(&packet, AV_PKT_DATA_NEW_EXTRADATA,
                                          extradata->size());
  if (side == nullptr) {
    return StatusFromAvError(AVERROR(ENOMEM), "av_packet_new_side_data");
  }
  std::ranges::copy(*extradata,
                    std::span<uint8_t>(side, extradata->size()).begin());
  new_extradata = *std::move(extradata);
  return absl::OkStatus();
}

absl::Status FfmpegDecoder::PreparePacketData(
    const EncodedSample& sample, std::vector<uint8_t>& owned_data,
    std::span<const uint8_t>& data) const {
  data = sample.data.span();
  if ((info_.codec == CodecId::kH264 || info_.codec == CodecId::kHevc) &&
      info_.nal_unit_framing == NalUnitFraming::kAnnexB) {
    if (info_.codec_config.empty() && extradata_.empty()) {
      return absl::OkStatus();
    }
    if (info_.nal_length_size < 1 || info_.nal_length_size > 4) {
      return CorruptSampleError("an invalid NAL length size");
    }
    auto converted =
        umbra::codec::AnnexBToLengthPrefixed(data, info_.nal_length_size);
    if (!converted.ok()) {
      return CorruptSampleError("an invalid Annex B NAL sample");
    }
    owned_data = std::move(*converted);
    data = owned_data;
    return absl::OkStatus();
  }
  if (info_.codec == CodecId::kAac && info_.aac_framing == AacFraming::kAdts) {
    constexpr size_t kAdtsHeaderSize = 7;
    constexpr size_t kAdtsCrcHeaderSize = 9;
    if (data.size() < kAdtsHeaderSize || data[0] != 0xFF ||
        (data[1] & 0xF6U) != 0xF0U) {
      return CorruptSampleError("an invalid ADTS AAC sample");
    }
    const size_t header_size =
        (data[1] & 1U) != 0 ? kAdtsHeaderSize : kAdtsCrcHeaderSize;
    const size_t frame_size = (static_cast<size_t>(data[3] & 0x03U) << 11U) |
                              (static_cast<size_t>(data[4]) << 3U) |
                              (static_cast<size_t>(data[5] >> 5U));
    if (data.size() < header_size || frame_size != data.size()) {
      return CorruptSampleError("an invalid ADTS AAC frame length");
    }
    data = data.subspan(header_size);
  }
  return absl::OkStatus();
}

absl::Status FfmpegDecoder::AttachTrim(AVPacket& packet,
                                       const EncodedSample& sample) {
  if (type_ != StreamType::kAudio ||
      (!sample.trim_start.is_known() && !sample.trim_end.is_known())) {
    return absl::OkStatus();
  }
  const int rate = context_->sample_rate;
  const int64_t start = TrimSamples(sample.trim_start, rate);
  const int64_t end = TrimSamples(sample.trim_end, rate);
  if (start <= 0 && end <= 0) {
    return absl::OkStatus();
  }
  uint8_t* side = av_packet_new_side_data(&packet, AV_PKT_DATA_SKIP_SAMPLES,
                                          kSkipSamplesSideDataSize);
  if (side == nullptr) {
    return StatusFromAvError(AVERROR(ENOMEM), "av_packet_new_side_data");
  }
  const std::span<uint8_t> data(side, kSkipSamplesSideDataSize);
  std::ranges::fill(data, 0);
  WriteLittleEndian32(data.first(4), static_cast<uint32_t>(start));
  WriteLittleEndian32(data.subspan(4, 4), static_cast<uint32_t>(end));
  return absl::OkStatus();
}

absl::Status FfmpegDecoder::Decode(const EncodedSample& sample) {
  AVPacket* packet = packet_.get();
  av_packet_unref(packet);
  if (sample.config_change != nullptr) {
    absl::Status within_limit =
        CheckVideoPixelLimit(*sample.config_change, max_video_pixels_);
    if (!within_limit.ok()) {
      return within_limit;
    }
    info_ = *sample.config_change;
    config_pending_ = true;
  }
  std::vector<uint8_t> owned_data;
  std::span<const uint8_t> data;
  absl::Status prepared_data = PreparePacketData(sample, owned_data, data);
  if (!prepared_data.ok()) {
    return prepared_data;
  }
  if (data.empty()) {
    return CorruptSampleError("an empty sample");
  }
  if (data.size() > static_cast<size_t>(std::numeric_limits<int>::max())) {
    return CorruptSampleError("a sample is too large");
  }
  const int allocated = av_new_packet(packet, static_cast<int>(data.size()));
  if (allocated < 0) {
    return StatusFromAvError(allocated, "av_new_packet");
  }
  std::memcpy(packet->data, data.data(), data.size());
  packet->pts = ToStreamTicks(sample.pts);
  packet->dts = ToStreamTicks(sample.dts);
  const int64_t duration = ToStreamTicks(sample.duration);
  packet->duration = duration == AV_NOPTS_VALUE ? 0 : duration;
  if (sample.key_frame) {
    packet->flags |= AV_PKT_FLAG_KEY;
  }
  std::vector<uint8_t> new_extradata;
  auto prepared = ApplyConfigChange(*packet, new_extradata);
  if (!prepared.ok()) {
    return prepared;
  }
  prepared = AttachTrim(*packet, sample);
  if (!prepared.ok()) {
    return prepared;
  }

  int sent = AVERROR(EAGAIN);
  absl::Status received;
  for (int attempt = 0; attempt < kMaxSendAttempts && sent == AVERROR(EAGAIN);
       ++attempt) {
    sent = avcodec_send_packet(context_.get(), packet);
    auto drained = ReceiveFrames();
    if (received.ok()) {
      received = std::move(drained);
    }
  }
  if (sent < 0) {
    return StatusFromAvError(sent, "avcodec_send_packet");
  }
  if (!new_extradata.empty()) {
    extradata_ = std::move(new_extradata);
  }
  config_pending_ = false;
  return received;
}

absl::Status FfmpegDecoder::Drain() {
  const int sent = avcodec_send_packet(context_.get(), nullptr);
  if (sent < 0 && sent != AVERROR_EOF) {
    return StatusFromAvError(sent, "avcodec_send_packet");
  }
  return ReceiveFrames();
}

void FfmpegDecoder::Reset() {
  if (context_ != nullptr) {
    avcodec_flush_buffers(context_.get());
  }
  next_audio_time_ = MediaTime::Unknown();
}

absl::Status FfmpegDecoder::ReceiveFrames() {
  absl::Status first_error;
  while (true) {
    const int received = avcodec_receive_frame(context_.get(), scratch_.get());
    if (received == AVERROR(EAGAIN) || received == AVERROR_EOF) {
      return first_error;
    }
    if (received < 0) {
      return first_error.ok()
                 ? StatusFromAvError(received, "avcodec_receive_frame")
                 : first_error;
    }
    AvFramePtr frame = AllocateAvFrame();
    if (frame == nullptr) {
      return StatusFromAvError(AVERROR(ENOMEM), "av_frame_alloc");
    }
    av_frame_move_ref(frame.get(), scratch_.get());
    if (IsCorruptFrame(*frame)) {
      if (first_error.ok()) {
        first_error =
            CorruptSampleError("the decoder flagged a frame as corrupt");
      }
      continue;
    }
    auto status = Output(std::move(frame));
    if (!status.ok()) {
      return status;
    }
  }
}

absl::Status FfmpegDecoder::Output(AvFramePtr frame) {
  if (type_ == StreamType::kVideo) {
    auto wrapped =
        frame->format == AV_PIX_FMT_VIDEOTOOLBOX
            ? WrapVideoToolboxFrame(std::move(frame), time_base_, frame_rate_,
                                    hardware_frame_wrapper_)
            : WrapVideoFrame(std::move(frame), time_base_, frame_rate_);
    if (!wrapped.ok()) {
      return wrapped.status();
    }
    return Emit(*std::move(wrapped));
  }
  auto wrapped = WrapAudioFrame(std::move(frame), time_base_, next_audio_time_);
  if (!wrapped.ok()) {
    return wrapped.status();
  }
  if (wrapped->presentation_time != MediaTime::Unknown() &&
      wrapped->sample_rate > 0) {
    const int64_t micros =
        int64_t{wrapped->frame_count} * 1'000'000 / wrapped->sample_rate;
    next_audio_time_ =
        wrapped->presentation_time + TimeDelta::FromMicroseconds(micros);
  }
  return Emit(*std::move(wrapped));
}

}
