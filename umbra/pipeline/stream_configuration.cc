#include "umbra/pipeline/stream_configuration.h"

#include <algorithm>
#include <variant>

#include "penumbra/interface/stream_info.h"

namespace umbra::pipeline {
namespace {

bool SameVideoInfo(const penumbra::VideoInfo& a, const penumbra::VideoInfo& b) {
  return a.coded_width == b.coded_width && a.coded_height == b.coded_height &&
         a.display_width == b.display_width &&
         a.display_height == b.display_height &&
         a.sample_aspect_ratio == b.sample_aspect_ratio &&
         a.frame_rate == b.frame_rate && a.color == b.color &&
         a.hdr_static_metadata == b.hdr_static_metadata &&
         a.dolby_vision == b.dolby_vision && a.rotation == b.rotation;
}

bool SameAudioInfo(const penumbra::AudioInfo& a, const penumbra::AudioInfo& b) {
  return a.sample_rate == b.sample_rate && a.channel_count == b.channel_count &&
         a.channel_mask == b.channel_mask && a.sample_format == b.sample_format;
}

}

bool SameStreamConfiguration(const penumbra::StreamInfo& a,
                             const penumbra::StreamInfo& b) {
  if (a.codec != b.codec || a.codec_string != b.codec_string ||
      !std::ranges::equal(a.codec_config.span(), b.codec_config.span()) ||
      a.nal_unit_framing != b.nal_unit_framing ||
      a.nal_length_size != b.nal_length_size ||
      a.aac_framing != b.aac_framing || a.time_base != b.time_base ||
      a.language != b.language || a.type() != b.type()) {
    return false;
  }
  if (const auto* video = std::get_if<penumbra::VideoInfo>(&a.format)) {
    return SameVideoInfo(*video, std::get<penumbra::VideoInfo>(b.format));
  }
  if (const auto* audio = std::get_if<penumbra::AudioInfo>(&a.format)) {
    return SameAudioInfo(*audio, std::get<penumbra::AudioInfo>(b.format));
  }
  return true;
}

bool ContinuousStreamConfiguration(const penumbra::StreamInfo& a,
                                   const penumbra::StreamInfo& b) {
  if (a.codec != b.codec || a.type() != b.type() ||
      !std::ranges::equal(a.codec_config.span(), b.codec_config.span()) ||
      a.nal_unit_framing != b.nal_unit_framing ||
      a.nal_length_size != b.nal_length_size ||
      a.aac_framing != b.aac_framing) {
    return false;
  }
  if (const auto* video = std::get_if<penumbra::VideoInfo>(&a.format)) {
    return SameVideoInfo(*video, std::get<penumbra::VideoInfo>(b.format));
  }
  if (const auto* audio = std::get_if<penumbra::AudioInfo>(&a.format)) {
    return SameAudioInfo(*audio, std::get<penumbra::AudioInfo>(b.format));
  }
  return true;
}

}
