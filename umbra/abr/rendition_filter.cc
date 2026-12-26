#include "umbra/abr/rendition_filter.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"
#include "umbra/codec/codec_string.h"
#include "umbra/manifest/presentation.h"
#include "umbra/settings/settings_keys.h"
#include "umbra/settings/store.h"

namespace umbra::abr {
namespace {

std::string MimeType(const manifest::Track& track) {
  if (const auto* extension =
          std::get_if<manifest::DashTrackExtension>(&track.extension);
      extension != nullptr && extension->mime_type.has_value()) {
    return *extension->mime_type;
  }
  return "video/mp4";
}

std::string HdrFormat(manifest::VideoRange range, bool dolby_vision) {
  if (dolby_vision) {
    return "dolby-vision";
  }
  switch (range) {
    case manifest::VideoRange::kPq:
      return "pq";
    case manifest::VideoRange::kHlg:
      return "hlg";
    case manifest::VideoRange::kUnspecified:
    case manifest::VideoRange::kSdr:
      return "";
  }
  return "";
}

bool IsVideoCodec(penumbra::CodecId codec_id) {
  switch (codec_id) {
    case penumbra::CodecId::kH264:
    case penumbra::CodecId::kHevc:
    case penumbra::CodecId::kVp8:
    case penumbra::CodecId::kVp9:
    case penumbra::CodecId::kTheora:
    case penumbra::CodecId::kAv1:
      return true;
    case penumbra::CodecId::kUnknown:
    case penumbra::CodecId::kAac:
    case penumbra::CodecId::kVorbis:
    case penumbra::CodecId::kOpus:
    case penumbra::CodecId::kAc3:
    case penumbra::CodecId::kEac3:
    case penumbra::CodecId::kFlac:
    case penumbra::CodecId::kMp3:
    case penumbra::CodecId::kPcm:
    case penumbra::CodecId::kAlac:
      return false;
  }
  return false;
}

bool HasCompatibleSupplementalDolbyVision(const manifest::Track& track) {
  const auto* format = std::get_if<manifest::VideoTrackFormat>(&track.format);
  const auto* hls = std::get_if<manifest::HlsTrackExtension>(&track.extension);
  if (format == nullptr || !format->dolby_vision.has_value() ||
      (format->range != manifest::VideoRange::kPq &&
       format->range != manifest::VideoRange::kHlg) ||
      hls == nullptr || !hls->supplemental_codecs.has_value()) {
    return false;
  }
  const auto base = std::ranges::find_if(track.codecs, [](const auto& codec) {
    return IsVideoCodec(codec::CodecIdOf(codec));
  });
  if (base == track.codecs.end() ||
      std::holds_alternative<codec::DolbyVisionCodec>(*base)) {
    return false;
  }
  const auto supplemental =
      codec::ParseSupplementalCodecList(*hls->supplemental_codecs);
  if (!supplemental.ok()) {
    return false;
  }
  if (std::ranges::count_if(*supplemental, [](const auto& entry) {
        return std::holds_alternative<codec::DolbyVisionCodec>(entry.codec);
      }) != 1) {
    return false;
  }
  const penumbra::CodecId base_id = codec::CodecIdOf(*base);
  return std::ranges::any_of(
      *supplemental, [format, base_id](const auto& entry) {
        const auto* dolby = std::get_if<codec::DolbyVisionCodec>(&entry.codec);
        const bool compatible_profile =
            dolby != nullptr &&
            ((dolby->profile == 8 && base_id == penumbra::CodecId::kHevc) ||
             (dolby->profile == 10 && base_id == penumbra::CodecId::kAv1));
        const std::string_view required_brand =
            format->range == manifest::VideoRange::kPq ? "db1p" : "db4h";
        return compatible_profile && codec::CodecIdOf(entry.codec) == base_id &&
               entry.compatibility_brands.size() == 1 &&
               entry.compatibility_brands.front() == required_brand &&
               dolby->profile == format->dolby_vision->profile &&
               dolby->level == format->dolby_vision->level;
      });
}

penumbra::CapabilityRequest MakeCapabilityRequest(
    const manifest::Track& track) {
  penumbra::CapabilityRequest request;
  request.mime_type = MimeType(track);
  request.bitrate = track.bandwidth_bps.value_or(0);
  penumbra::VideoInfo video;
  if (const auto* format =
          std::get_if<manifest::VideoTrackFormat>(&track.format)) {
    video.coded_width = format->width;
    video.coded_height = format->height;
    video.display_width = format->width;
    video.display_height = format->height;
    if (format->frame_rate.has_value()) {
      video.frame_rate = *format->frame_rate;
    }
    video.color = format->color;
    video.dolby_vision = format->dolby_vision;
    request.hdr_format =
        HdrFormat(format->range, format->dolby_vision.has_value());
  }
  request.stream.track_id = 0;
  request.stream.format = video;
  for (const auto& codec : track.codecs) {
    const penumbra::CodecId codec_id = codec::CodecIdOf(codec);
    if (IsVideoCodec(codec_id)) {
      request.stream.codec = codec_id;
      request.stream.codec_string = codec::FormatCodecString(codec);
      break;
    }
  }
  return request;
}

penumbra::CapabilityRequest MakeAudioCapabilityRequest(
    const manifest::Track& track, const codec::CodecDescription& codec) {
  penumbra::CapabilityRequest request;
  request.mime_type = "audio/mp4";
  penumbra::AudioInfo audio;
  if (const auto* format =
          std::get_if<manifest::AudioTrackFormat>(&track.format)) {
    audio.sample_rate = format->sample_rate;
    audio.channel_count = format->channels.channel_count;
    request.bitrate = track.bandwidth_bps.value_or(0);
  }
  request.stream.track_id = 0;
  request.stream.format = audio;
  request.stream.codec = codec::CodecIdOf(codec);
  request.stream.codec_string = codec::FormatCodecString(codec);
  return request;
}

bool IsAudioCodec(penumbra::CodecId codec_id) {
  return codec_id != penumbra::CodecId::kUnknown && !IsVideoCodec(codec_id);
}

penumbra::OutputModes OutputModesOf(
    const penumbra::DecodingCapability& capability) {
  penumbra::OutputModes modes = capability.output_modes;
  if (capability.preferred_output_mode == penumbra::OutputMode::kTexture) {
    modes.texture = true;
  } else {
    modes.punch_out = true;
  }
  return modes;
}

std::optional<penumbra::OutputModes> StatedOutputModes(
    const RenditionCapability& capability) {
  if (!capability.supported) {
    return std::nullopt;
  }
  return capability.output_modes;
}

absl::Status NarrowToMuxedAudio(
    const manifest::Track& track,
    const penumbra::CapabilityProvider& capabilities,
    penumbra::OutputModes& modes) {
  const auto muxed = QueryAudioCapabilities(track, capabilities);
  if (!muxed.ok()) {
    return muxed.status();
  }
  for (const RenditionCapability& audio : *muxed) {
    const auto audio_modes = StatedOutputModes(audio);
    if (!audio_modes.has_value()) {
      continue;
    }
    modes.texture = modes.texture && audio_modes->texture;
    modes.punch_out = modes.punch_out && audio_modes->punch_out;
  }
  return absl::OkStatus();
}

const RenditionCapability* FindCapability(
    std::span<const RenditionCapability> capabilities, std::string_view id) {
  const auto found = std::ranges::find_if(
      capabilities,
      [id](const auto& capability) { return capability.id == id; });
  return found == capabilities.end() ? nullptr : &*found;
}

std::int32_t ViewportCap(std::span<const RenditionDescriptor> renditions,
                         std::span<const RenditionCapability> capabilities,
                         const FilterPolicy& policy,
                         std::optional<penumbra::OutputMode> output_mode) {
  if (!policy.cap_to_viewport || policy.viewport_height_pixels == 0) {
    return 0;
  }
  std::int32_t smallest_sufficient = 0;
  std::int32_t largest_available = 0;
  for (const RenditionDescriptor& rendition : renditions) {
    const RenditionCapability* capability =
        FindCapability(capabilities, rendition.id);
    if (capability == nullptr || !capability->supported ||
        !capability->smooth || !PlaysInOutputMode(*capability, output_mode) ||
        rendition.height <= 0) {
      continue;
    }
    largest_available = std::max(largest_available, rendition.height);
    if (rendition.height >= policy.viewport_height_pixels &&
        (smallest_sufficient == 0 || rendition.height < smallest_sufficient)) {
      smallest_sufficient = rendition.height;
    }
  }
  return smallest_sufficient == 0 ? largest_available : smallest_sufficient;
}

std::optional<FilterReason> FindExclusionReason(
    const RenditionDescriptor& rendition, const RenditionCapability* capability,
    std::int32_t viewport_cap, const FilterPolicy& policy,
    std::optional<penumbra::OutputMode> output_mode) {
  if (capability == nullptr || !capability->supported) {
    return FilterReason::kUnsupported;
  }
  if (!PlaysInOutputMode(*capability, output_mode)) {
    return FilterReason::kOutputMode;
  }
  if (!capability->smooth) {
    return FilterReason::kNotSmooth;
  }
  if (policy.manual_selection.has_value() &&
      rendition.id != *policy.manual_selection) {
    return FilterReason::kManualSelection;
  }
  if (policy.max_height > 0 && rendition.height > policy.max_height) {
    return FilterReason::kMaximumHeight;
  }
  if (policy.max_bitrate_bps > 0 &&
      rendition.bitrate_bps > policy.max_bitrate_bps) {
    return FilterReason::kMaximumBitrate;
  }
  if (policy.data_saver_max_bitrate_bps.has_value() &&
      *policy.data_saver_max_bitrate_bps > 0 &&
      rendition.bitrate_bps > *policy.data_saver_max_bitrate_bps) {
    return FilterReason::kDataSaver;
  }
  if (policy.cmsd_max_bitrate_bps > 0 &&
      rendition.bitrate_bps > policy.cmsd_max_bitrate_bps) {
    return FilterReason::kCmsd;
  }
  if (policy.decode_drop_max_height > 0 &&
      rendition.height > policy.decode_drop_max_height) {
    return FilterReason::kDecodeDropCap;
  }
  if (viewport_cap > 0 && rendition.height > viewport_cap) {
    return FilterReason::kViewport;
  }
  return std::nullopt;
}

}

FilterPolicy ReadFilterPolicy(const settings::Snapshot& load_settings,
                              bool cap_to_viewport,
                              std::int32_t viewport_height_pixels,
                              std::optional<std::string> manual_selection) {
  return FilterPolicy{
      .max_height =
          static_cast<std::int32_t>(load_settings.Get(settings::kAbrMaxHeight)),
      .max_bitrate_bps = load_settings.Get(settings::kAbrMaxBitrateBps),
      .data_saver_max_bitrate_bps = std::nullopt,
      .cmsd_max_bitrate_bps = 0,
      .decode_drop_max_height = 0,
      .cap_to_viewport = cap_to_viewport,
      .viewport_height_pixels = cap_to_viewport ? viewport_height_pixels : 0,
      .manual_selection = std::move(manual_selection),
      .output_mode = std::nullopt};
}

absl::StatusOr<std::vector<RenditionCapability>> QueryRenditionCapabilities(
    std::span<const manifest::Track* const> tracks,
    const penumbra::CapabilityProvider& capabilities) {
  std::vector<RenditionCapability> results;
  results.reserve(tracks.size());
  for (const manifest::Track* track : tracks) {
    if (track == nullptr || track->type() != penumbra::StreamType::kVideo) {
      return absl::InvalidArgumentError("rendition must be a video track");
    }
    auto request = MakeCapabilityRequest(*track);
    if (request.stream.codec == penumbra::CodecId::kUnknown) {
      results.push_back(RenditionCapability{
          .id = track->id.Value(), .supported = true, .smooth = true});
      continue;
    }
    auto result = capabilities.QueryDecoding(request);
    if (!result.ok()) {
      return result.status();
    }
    if (!result->supported && HasCompatibleSupplementalDolbyVision(*track)) {
      const auto& format = std::get<manifest::VideoTrackFormat>(track->format);
      request.hdr_format = HdrFormat(format.range, false);
      std::get<penumbra::VideoInfo>(request.stream.format).dolby_vision.reset();
      result = capabilities.QueryDecoding(request);
      if (!result.ok()) {
        return result.status();
      }
    }
    penumbra::OutputModes modes = OutputModesOf(*result);
    if (result->supported) {
      if (absl::Status status = NarrowToMuxedAudio(*track, capabilities, modes);
          !status.ok()) {
        return status;
      }
    }
    results.push_back(RenditionCapability{
        .id = track->id.Value(),
        .supported = result->supported,
        .smooth = result->smooth,
        .output_modes = modes,
        .preferred_output_mode = result->preferred_output_mode});
  }
  return results;
}

absl::StatusOr<std::vector<RenditionCapability>> QueryAudioCapabilities(
    const manifest::Track& track,
    const penumbra::CapabilityProvider& capabilities) {
  std::vector<RenditionCapability> results;
  for (const auto& codec : track.codecs) {
    if (!IsAudioCodec(codec::CodecIdOf(codec))) {
      continue;
    }
    const auto result =
        capabilities.QueryDecoding(MakeAudioCapabilityRequest(track, codec));
    if (!result.ok()) {
      return result.status();
    }
    results.push_back(RenditionCapability{
        .id = track.id.Value(),
        .supported = result->supported,
        .smooth = result->smooth,
        .output_modes = OutputModesOf(*result),
        .preferred_output_mode = result->preferred_output_mode});
  }
  return results;
}

bool PlaysInOutputMode(const RenditionCapability& capability,
                       std::optional<penumbra::OutputMode> output_mode) {
  return !output_mode.has_value() || !capability.output_modes.has_value() ||
         capability.output_modes->Contains(*output_mode);
}

std::optional<penumbra::OutputMode> ChooseOutputMode(
    std::span<const RenditionCapability> required,
    std::span<const RenditionCapability> renditions) {
  penumbra::OutputModes allowed{.texture = true, .punch_out = true};
  penumbra::OutputModes offered{.texture = false, .punch_out = false};
  std::optional<penumbra::OutputMode> preference;
  bool stated = false;
  bool rendition_stated = false;
  const auto note_preference = [&preference](const penumbra::OutputModes& modes,
                                             penumbra::OutputMode preferred) {
    if (!preference.has_value() && modes.texture && modes.punch_out) {
      preference = preferred;
    }
  };
  for (const RenditionCapability& stream : required) {
    const auto modes = StatedOutputModes(stream);
    if (!modes.has_value()) {
      continue;
    }
    stated = true;
    allowed.texture = allowed.texture && modes->texture;
    allowed.punch_out = allowed.punch_out && modes->punch_out;
    note_preference(*modes, stream.preferred_output_mode);
  }
  for (const RenditionCapability& rendition : renditions) {
    const auto modes = StatedOutputModes(rendition);
    if (!modes.has_value()) {
      continue;
    }
    stated = true;
    rendition_stated = true;
    offered.texture = offered.texture || modes->texture;
    offered.punch_out = offered.punch_out || modes->punch_out;
    note_preference(*modes, rendition.preferred_output_mode);
  }
  if (!stated) {
    return std::nullopt;
  }
  if (rendition_stated) {
    allowed.texture = allowed.texture && offered.texture;
    allowed.punch_out = allowed.punch_out && offered.punch_out;
  }
  if (allowed.texture != allowed.punch_out) {
    return allowed.texture ? penumbra::OutputMode::kTexture
                           : penumbra::OutputMode::kPunchOut;
  }
  if (!allowed.texture) {
    return std::nullopt;
  }
  return preference.value_or(penumbra::OutputMode::kPunchOut);
}

bool SameRenditionCapabilityInputs(const manifest::Track& a,
                                   const manifest::Track& b) {
  return a.bandwidth_bps == b.bandwidth_bps && a.codecs == b.codecs &&
         a.format == b.format && MimeType(a) == MimeType(b) &&
         HasCompatibleSupplementalDolbyVision(a) ==
             HasCompatibleSupplementalDolbyVision(b);
}

absl::StatusOr<FilterResult> FilterRenditions(
    std::span<const RenditionDescriptor> renditions,
    std::span<const RenditionCapability> capabilities,
    const FilterPolicy& policy) {
  if (policy.max_height < 0 || policy.max_bitrate_bps < 0 ||
      (policy.data_saver_max_bitrate_bps.has_value() &&
       *policy.data_saver_max_bitrate_bps < 0) ||
      policy.cmsd_max_bitrate_bps < 0 || policy.decode_drop_max_height < 0 ||
      policy.viewport_height_pixels < 0) {
    return absl::InvalidArgumentError("rendition caps must not be negative");
  }

  std::optional<penumbra::OutputMode> output_mode = policy.output_mode;
  if (!output_mode.has_value()) {
    std::vector<RenditionCapability> offered;
    offered.reserve(renditions.size());
    for (const RenditionDescriptor& rendition : renditions) {
      if (const RenditionCapability* capability =
              FindCapability(capabilities, rendition.id);
          capability != nullptr) {
        offered.push_back(*capability);
      }
    }
    output_mode = ChooseOutputMode({}, offered);
  }
  const std::int32_t viewport_cap =
      ViewportCap(renditions, capabilities, policy, output_mode);

  FilterResult result;
  result.eligible_indices.reserve(renditions.size());
  result.excluded.reserve(renditions.size());
  for (std::size_t index = 0; index < renditions.size(); ++index) {
    const RenditionDescriptor& rendition = renditions[index];
    if (rendition.id.empty() || rendition.height < 0 ||
        rendition.bitrate_bps < 0) {
      return absl::InvalidArgumentError("rendition fields are invalid");
    }
    const RenditionCapability* capability =
        FindCapability(capabilities, rendition.id);
    const std::optional<FilterReason> reason = FindExclusionReason(
        rendition, capability, viewport_cap, policy, output_mode);
    if (reason.has_value()) {
      result.excluded.push_back(
          ExcludedRendition{.id = rendition.id, .reason = *reason});
    } else {
      result.eligible_indices.push_back(index);
    }
  }
  return result;
}

}
