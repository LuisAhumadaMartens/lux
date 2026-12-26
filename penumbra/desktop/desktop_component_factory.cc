#include "penumbra/desktop/desktop_component_factory.h"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "penumbra/desktop/dav1d_decoder.h"
#include "penumbra/desktop/decoder_probe.h"
#include "penumbra/desktop/decoder_table.h"
#include "penumbra/desktop/ffmpeg_decoder.h"
#include "penumbra/desktop/software_decoder_probe.h"
#include "penumbra/interface/components.h"
#include "penumbra/interface/decoder_types.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"

extern "C" {
#include "libavcodec/codec.h"
}

namespace penumbra::desktop {
namespace {

bool IsVideoCodec(CodecId codec) {
  return codec == CodecId::kH264 || codec == CodecId::kHevc ||
         codec == CodecId::kVp8 || codec == CodecId::kVp9 ||
         codec == CodecId::kTheora || codec == CodecId::kAv1;
}

const DecoderEntry* EntryForCandidate(const DecoderCandidate& candidate) {
  for (const DecoderEntry& entry : SoftwareDecoderTable()) {
    if (SoftwareCandidate(entry).name == candidate.name ||
        (HasVideoToolboxCandidate(entry.codec) &&
         VideoToolboxCandidate(entry).name == candidate.name)) {
      return &entry;
    }
  }
  return nullptr;
}

}

DesktopComponentFactory::DesktopComponentFactory(
    DesktopDecoderOptions options, std::shared_ptr<const DecoderProbe> probe)
    : options_(std::move(options)),
      probe_(probe != nullptr ? std::move(probe)
                              : std::make_shared<SoftwareDecoderProbe>()) {}

absl::StatusOr<std::vector<DecoderCandidate>>
DesktopComponentFactory::GetDecoderCandidates(StreamType type) const {
  std::vector<DecoderCandidate> candidates;
  if (type == StreamType::kText) {
    return candidates;
  }
  for (const DecoderEntry& entry : SoftwareDecoderTable()) {
    if (IsVideoCodec(entry.codec) != (type == StreamType::kVideo)) {
      continue;
    }
    auto compiled = probe_->IsCompiledIn(entry.decoder_name);
    if (!compiled.ok()) {
      return compiled.status();
    }
    if (!*compiled) {
      continue;
    }
    DecoderCandidate candidate = SoftwareCandidate(entry);
    if (entry.codec == CodecId::kAv1) {
      candidates.insert(candidates.begin(), std::move(candidate));
    } else {
      candidates.push_back(std::move(candidate));
    }
  }
  if (type == StreamType::kVideo &&
      options_.videotoolbox_frame_wrapper != nullptr) {
    size_t position = 0;
    for (const DecoderEntry& entry : SoftwareDecoderTable()) {
      if (!HasVideoToolboxCandidate(entry.codec) ||
          !probe_->IsHardwareDecodeSupported(entry.codec)) {
        continue;
      }
      candidates.insert(
          candidates.begin() + static_cast<std::ptrdiff_t>(position++),
          VideoToolboxCandidate(entry));
    }
  }
  return candidates;
}

absl::StatusOr<std::unique_ptr<Decoder>> DesktopComponentFactory::CreateDecoder(
    const DecoderCandidate& candidate, StreamConfig config, SeekTicket ticket,
    std::shared_ptr<DecoderCallbacks> callbacks) {
  if (callbacks == nullptr) {
    return absl::InvalidArgumentError("a decoder needs callbacks");
  }
  if (ticket == 0) {
    return absl::InvalidArgumentError("a decoder needs a nonzero ticket");
  }
  const DecoderEntry* entry = EntryForCandidate(candidate);
  if (entry == nullptr) {
    return absl::NotFoundError(
        absl::StrCat("unknown decoder candidate ", candidate.name));
  }
  if (config.info.codec != entry->codec ||
      std::ranges::find(candidate.codecs, config.info.codec) ==
          candidate.codecs.end()) {
    return absl::InvalidArgumentError(
        absl::StrCat(candidate.name, " does not decode ", config.info.codec));
  }
  if (config.encryption_scheme.has_value()) {
    return absl::FailedPreconditionError(
        "a software decoder cannot decrypt a protected stream");
  }
  const bool hardware = candidate.name.starts_with(kVideoToolboxDecoderPrefix);
  if (hardware && options_.videotoolbox_frame_wrapper == nullptr) {
    return absl::FailedPreconditionError(
        "this presenter does not take hardware surfaces");
  }
  if (entry->codec == CodecId::kAv1 && !hardware) {
    return Dav1dDecoder::Create(
        config, ticket, std::move(callbacks),
        {.threads = options_.video_threads,
         .apply_film_grain = options_.av1_apply_film_grain,
         .max_frame_delay = options_.av1_max_frame_delay,
         .operating_point = options_.av1_operating_point,
         .max_video_pixels = options_.max_video_pixels});
  }
  const std::string name(hardware ? entry->settings_name
                                  : SoftwareDecoderName(*entry, config.info));
  if (name.empty()) {
    return absl::InvalidArgumentError(
        "a PCM stream needs an interleaved sample format");
  }
  const AVCodec* codec = avcodec_find_decoder_by_name(name.c_str());
  if (codec == nullptr || av_codec_is_decoder(codec) == 0) {
    return absl::UnimplementedError(absl::StrCat(
        "LUX-4001: FFmpeg was built without the ", name, " decoder"));
  }
  return FfmpegDecoder::Create(
      *codec, config, ticket, std::move(callbacks),
      {.video_threads = options_.video_threads,
       .max_video_pixels = options_.max_video_pixels,
       .hardware_frame_wrapper = hardware ? options_.videotoolbox_frame_wrapper
                                          : HardwareFrameWrapper()});
}

absl::StatusOr<std::unique_ptr<VideoSink>>
DesktopComponentFactory::CreateVideoSink([[maybe_unused]] OutputMode mode) {
  return absl::UnimplementedError(
      "the desktop video sink arrives with the SDL renderer");
}

absl::StatusOr<std::unique_ptr<AudioSink>>
DesktopComponentFactory::CreateAudioSink() {
  return absl::UnimplementedError(
      "the desktop audio sink arrives with the SDL audio output");
}

}
