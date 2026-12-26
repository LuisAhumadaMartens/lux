#include "penumbra/android/capability_provider.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/ascii.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "penumbra/android/media_codec_profiles.h"
#include "penumbra/android/platform_probe.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/stream_info.h"
#include "penumbra/reference_player/codec_string.h"
#include "penumbra/reference_player/decoder_blocklist.h"

namespace penumbra::android {
namespace {

constexpr size_t kMaximumCachedQueries = 512;
constexpr double kSoftwareSmoothLumaSamplesPerSecond = 1920.0 * 1080.0 * 60.0;
constexpr double kAssumedFrameRate = 60.0;

constexpr std::array<std::string_view, 16> kContainerTypes = {
    "video/mp4",        "audio/mp4",      "video/webm",
    "audio/webm",       "video/mp2t",     "video/x-matroska",
    "audio/x-matroska", "video/matroska", "audio/matroska",
    "audio/mpeg",       "audio/mp3",      "audio/flac",
    "audio/ogg",        "audio/aac",      "audio/x-flac",
    "application/mp4"};

enum class HdrKind : uint8_t { kNone, kPq, kHlg, kUnsupported };

HdrKind ClassifyHdr(std::string_view format) {
  if (format.empty()) {
    return HdrKind::kNone;
  }
  if (format == "pq" || format == "smpteSt2084" || format == "hdr10") {
    return HdrKind::kPq;
  }
  if (format == "hlg" || format == "arib-std-b67") {
    return HdrKind::kHlg;
  }
  return HdrKind::kUnsupported;
}

bool KnownContainer(std::string_view mime_type) {
  const std::string container = absl::AsciiStrToLower(
      absl::StripAsciiWhitespace(mime_type.substr(0, mime_type.find(';'))));
  return container.empty() ||
         std::ranges::find(kContainerTypes, container) != kContainerTypes.end();
}

bool DecodesSampleRate(const DecoderDescription& decoder, int32_t rate) {
  return rate <= 0 || decoder.sample_rates.empty() ||
         std::ranges::any_of(
             decoder.sample_rates, [rate](const SampleRateRange& range) {
               return rate >= range.minimum_hz && rate <= range.maximum_hz;
             });
}

bool DecodesChannelCount(const DecoderDescription& decoder, int32_t count) {
  return count <= 0 || decoder.input_channels.empty() ||
         std::ranges::any_of(
             decoder.input_channels, [count](const ChannelCountRange& range) {
               return count >= range.minimum && count <= range.maximum;
             });
}

bool DecodesAudio(const DecoderDescription& decoder,
                  const reference_player::ParsedCodec& codec,
                  const AudioInfo* audio) {
  if (!DecoderListsCodec(decoder, codec)) {
    return false;
  }
  if (audio == nullptr) {
    return true;
  }
  return DecodesChannelCount(decoder, audio->channel_count) &&
         DecodesSampleRate(decoder, audio->sample_rate);
}

bool Servable(const CapabilityRequest& request) {
  return KnownContainer(request.mime_type) && request.key_system.empty() &&
         !request.encryption_scheme.has_value() &&
         request.stream.type() != StreamType::kText;
}

absl::Status Validate(const CapabilityRequest& request) {
  if (request.bitrate < 0) {
    return absl::InvalidArgumentError("bitrate must not be negative");
  }
  if (const auto* video = std::get_if<VideoInfo>(&request.stream.format)) {
    if (video->coded_width < 0 || video->coded_height < 0 ||
        video->display_width < 0 || video->display_height < 0) {
      return absl::InvalidArgumentError("video size must not be negative");
    }
    if (video->frame_rate.numerator() < 0) {
      return absl::InvalidArgumentError("frame rate must not be negative");
    }
  }
  if (const auto* audio = std::get_if<AudioInfo>(&request.stream.format)) {
    if (audio->sample_rate < 0) {
      return absl::InvalidArgumentError("sample rate must not be negative");
    }
    if (audio->channel_count < 0) {
      return absl::InvalidArgumentError("channel count must not be negative");
    }
  }
  return absl::OkStatus();
}

std::string CacheKey(const CapabilityRequest& request) {
  const StreamInfo& stream = request.stream;
  std::string key;
  for (const std::string_view text : {std::string_view(request.mime_type),
                                      std::string_view(stream.codec_string),
                                      std::string_view(request.key_system),
                                      std::string_view(request.hdr_format)}) {
    absl::StrAppend(&key, text.size(), ":", text);
  }
  absl::StrAppend(&key, "|", static_cast<int>(stream.codec), "|",
                  request.encryption_scheme.has_value() ? 1 : 0);
  if (const auto* video = std::get_if<VideoInfo>(&stream.format)) {
    absl::StrAppend(&key, "|v", video->coded_width, "x", video->coded_height,
                    "x", video->display_width, "x", video->display_height, "@",
                    video->frame_rate.numerator(), "/",
                    video->frame_rate.denominator());
  } else if (const auto* audio = std::get_if<AudioInfo>(&stream.format)) {
    absl::StrAppend(&key, "|a", audio->channel_count, "@", audio->sample_rate);
  } else {
    absl::StrAppend(&key, "|t");
  }
  return key;
}

std::optional<reference_player::ParsedCodec> CodecOf(const StreamInfo& stream) {
  if (stream.codec_string.empty()) {
    return reference_player::ParsedCodec{.codec = stream.codec,
                                         .profile = -1,
                                         .level = -1,
                                         .bit_depth = 0,
                                         .constraints = 0,
                                         .high_tier = false};
  }
  std::optional<reference_player::ParsedCodec> parsed =
      reference_player::ParseCodecString(stream.codec_string);
  if (!parsed.has_value() ||
      (stream.codec != CodecId::kUnknown && stream.codec != parsed->codec)) {
    return std::nullopt;
  }
  return parsed;
}

}

AndroidCapabilityProvider::AndroidCapabilityProvider(
    std::shared_ptr<PlatformProbe> probe, DecodePolicy policy)
    : probe_(std::move(probe)), policy_(std::move(policy)) {
  probe_->SetPlatformChangeListener([this] { NotifyPlatformChanged(); });
}

AndroidCapabilityProvider::~AndroidCapabilityProvider() {
  probe_->SetPlatformChangeListener(nullptr);
}

void AndroidCapabilityProvider::SetChangeObserver(
    std::function<void()> observer) {
  const std::scoped_lock lock(observer_mutex_);
  observer_ = std::move(observer);
}

void AndroidCapabilityProvider::NotifyPlatformChanged() {
  platform_epoch_.fetch_add(1);
  std::function<void()> observer;
  {
    const std::scoped_lock lock(observer_mutex_);
    observer = observer_;
  }
  if (observer) {
    observer();
  }
}

void AndroidCapabilityProvider::DropStaleLocked() const {
  const uint64_t epoch = platform_epoch_.load();
  if (epoch == cached_epoch_) {
    return;
  }
  cached_epoch_ = epoch;
  decoders_.reset();
  output_.reset();
  cache_.clear();
}

absl::StatusOr<const std::vector<DecoderDescription>*>
AndroidCapabilityProvider::DecodersLocked() const {
  if (!decoders_.has_value()) {
    absl::StatusOr<std::vector<DecoderDescription>> listed =
        probe_->ListDecoders();
    if (!listed.ok()) {
      return listed.status();
    }
    decoders_ = *std::move(listed);
  }
  return &*decoders_;
}

absl::StatusOr<OutputCapabilities> AndroidCapabilityProvider::OutputLocked()
    const {
  if (!output_.has_value()) {
    absl::StatusOr<DisplayDescription> display = probe_->DescribeDisplay();
    if (!display.ok()) {
      return display.status();
    }
    absl::StatusOr<AudioOutputDescription> audio =
        probe_->DescribeAudioOutput();
    if (!audio.ok()) {
      return audio.status();
    }
    output_ = OutputCapabilities{.display = *std::move(display),
                                 .audio = *std::move(audio)};
  }
  return *output_;
}

absl::StatusOr<OutputCapabilities> AndroidCapabilityProvider::QueryOutput()
    const {
  const std::scoped_lock lock(mutex_);
  DropStaleLocked();
  return OutputLocked();
}

absl::StatusOr<const DeviceProfile*> AndroidCapabilityProvider::DeviceLocked()
    const {
  if (!device_.has_value()) {
    absl::StatusOr<DeviceProfile> described = probe_->DescribeDevice();
    if (!described.ok()) {
      return described.status();
    }
    device_ = *std::move(described);
  }
  return &*device_;
}

absl::StatusOr<std::optional<AndroidCapabilityProvider::Match>>
AndroidCapabilityProvider::MatchVideoLocked(
    const DecoderDescription& decoder,
    const reference_player::ParsedCodec& codec,
    const CapabilityRequest& request) const {
  std::optional<ListedProfiles> listed = ListedProfilesFor(decoder, codec);
  if (!listed.has_value()) {
    return std::nullopt;
  }
  const auto* video = std::get_if<VideoInfo>(&request.stream.format);
  if (video == nullptr) {
    return std::nullopt;
  }
  const int32_t width =
      video->coded_width > 0 ? video->coded_width : video->display_width;
  const int32_t height =
      video->coded_height > 0 ? video->coded_height : video->display_height;
  if (width <= 0 || height <= 0) {
    return Match{.decoder = &decoder, .smooth = decoder.hardware_accelerated};
  }
  const double frame_rate =
      video->frame_rate.is_positive()
          ? static_cast<double>(video->frame_rate.numerator()) /
                static_cast<double>(video->frame_rate.denominator())
          : 0.0;
  const absl::StatusOr<VideoSupport> support =
      probe_->QueryVideoSupport({.decoder_name = decoder.name,
                                 .mime_type = decoder.mime_type,
                                 .width = width,
                                 .height = height,
                                 .frame_rate = frame_rate,
                                 .profiles = std::move(listed->profiles),
                                 .level = listed->level});
  if (!support.ok()) {
    return support.status();
  }
  if (!support->size_supported) {
    return std::nullopt;
  }
  const double luma_rate = static_cast<double>(width) *
                           static_cast<double>(height) *
                           (frame_rate > 0 ? frame_rate : kAssumedFrameRate);
  const bool fast_enough =
      (frame_rate <= 0 || support->rate_supported) &&
      support->covered_by_performance_point.value_or(true) &&
      (decoder.hardware_accelerated ||
       luma_rate <= kSoftwareSmoothLumaSamplesPerSecond);
  return Match{.decoder = &decoder, .smooth = fast_enough};
}

absl::StatusOr<bool> AndroidCapabilityProvider::OutputShowsLocked(
    std::string_view hdr_format, CodecId codec) const {
  const HdrKind hdr = ClassifyHdr(hdr_format);
  if (hdr == HdrKind::kNone) {
    return true;
  }
  if (hdr == HdrKind::kUnsupported ||
      (codec != CodecId::kHevc && codec != CodecId::kVp9 &&
       codec != CodecId::kAv1)) {
    return false;
  }
  const absl::StatusOr<OutputCapabilities> output = OutputLocked();
  if (!output.ok()) {
    return output.status();
  }
  return hdr == HdrKind::kPq ? output->display.hdr10 : output->display.hlg;
}

absl::StatusOr<std::vector<AndroidCapabilityProvider::Match>>
AndroidCapabilityProvider::MatchesLocked(
    const CapabilityRequest& request) const {
  const StreamInfo& stream = request.stream;
  std::vector<Match> matches;
  if (!Servable(request)) {
    return matches;
  }
  const std::optional<reference_player::ParsedCodec> codec = CodecOf(stream);
  if (!codec.has_value()) {
    return matches;
  }
  const std::optional<std::string_view> mime = MimeTypeFor(codec->codec);
  const bool video = stream.type() == StreamType::kVideo;
  if (!mime.has_value() ||
      !absl::StartsWith(*mime, video ? "video/" : "audio/")) {
    return matches;
  }
  const absl::StatusOr<bool> shown =
      OutputShowsLocked(request.hdr_format, codec->codec);
  if (!shown.ok()) {
    return shown.status();
  }
  if (!*shown) {
    return matches;
  }
  const absl::StatusOr<const std::vector<DecoderDescription>*> decoders =
      DecodersLocked();
  if (!decoders.ok()) {
    return decoders.status();
  }
  const absl::StatusOr<const DeviceProfile*> device = DeviceLocked();
  if (!device.ok()) {
    return device.status();
  }
  for (const DecoderDescription& decoder : **decoders) {
    if (!absl::EqualsIgnoreCase(decoder.mime_type, *mime) ||
        decoder.secure_only || decoder.tunneled_only ||
        (decoder.software_only && !policy_.allow_software_decoders) ||
        FindBlocklistEntry(policy_.blocklist, decoder.name, codec->codec,
                           **device,
                           policy_.ignored_blocklist_entries) != nullptr) {
      continue;
    }
    if (!video) {
      if (!DecodesAudio(decoder, *codec,
                        std::get_if<AudioInfo>(&stream.format))) {
        continue;
      }
      matches.push_back({.decoder = &decoder, .smooth = true});
      continue;
    }
    absl::StatusOr<std::optional<Match>> match =
        MatchVideoLocked(decoder, *codec, request);
    if (!match.ok()) {
      return match.status();
    }
    if (match->has_value()) {
      matches.push_back(**match);
    }
  }
  return matches;
}

absl::StatusOr<DecodingCapability> AndroidCapabilityProvider::EvaluateLocked(
    const CapabilityRequest& request) const {
  const absl::StatusOr<std::vector<Match>> matches = MatchesLocked(request);
  if (!matches.ok()) {
    return matches.status();
  }
  DecodingCapability capability;
  if (matches->empty()) {
    return capability;
  }
  const Match& best =
      *std::ranges::max_element(*matches, {}, [](const Match& match) {
        return std::tuple(match.smooth, match.decoder->hardware_accelerated);
      });
  capability.supported = true;
  capability.smooth = best.smooth;
  capability.power_efficient = best.decoder->hardware_accelerated ||
                               request.stream.type() == StreamType::kAudio;
  if (request.stream.type() == StreamType::kVideo) {
    capability.output_modes.punch_out = true;
    capability.preferred_output_mode = OutputMode::kPunchOut;
  } else {
    capability.output_modes.texture = true;
  }
  capability.accepts_fragments = false;
  return capability;
}

absl::StatusOr<DecodingCapability> AndroidCapabilityProvider::QueryDecoding(
    const CapabilityRequest& request) const {
  if (absl::Status status = Validate(request); !status.ok()) {
    return status;
  }
  const std::string key = CacheKey(request);
  const std::scoped_lock lock(mutex_);
  DropStaleLocked();
  if (const auto found = cache_.find(key); found != cache_.end()) {
    return found->second;
  }
  absl::StatusOr<DecodingCapability> result = EvaluateLocked(request);
  if (!result.ok()) {
    return result;
  }
  if (cache_.size() >= kMaximumCachedQueries) {
    cache_.clear();
  }
  cache_.emplace(key, *result);
  return result;
}

absl::StatusOr<bool> AndroidCapabilityProvider::CanChangeType(
    const StreamConfig& from, const StreamConfig& to) const {
  if (from.info.type() != to.info.type() || from.info.codec != to.info.codec ||
      from.info.track_id != to.info.track_id || from.encryption_scheme ||
      to.encryption_scheme || from.output_mode != to.output_mode) {
    return false;
  }
  const auto* video_from = std::get_if<VideoInfo>(&from.info.format);
  const auto* video_to = std::get_if<VideoInfo>(&to.info.format);
  const bool video = video_from != nullptr && video_to != nullptr;
  const bool adaptable_video =
      video && from.info.nal_unit_framing == to.info.nal_unit_framing &&
      video_from->color == video_to->color;
  const auto* audio_from = std::get_if<AudioInfo>(&from.info.format);
  const auto* audio_to = std::get_if<AudioInfo>(&to.info.format);
  const bool same_aac = audio_from != nullptr && audio_to != nullptr &&
                        from.info.codec == CodecId::kAac &&
                        from.info.aac_framing == to.info.aac_framing &&
                        audio_from->sample_rate == audio_to->sample_rate &&
                        audio_from->channel_count == audio_to->channel_count &&
                        !from.info.codec_config.empty() &&
                        std::ranges::equal(from.info.codec_config.span(),
                                           to.info.codec_config.span());
  if (!adaptable_video && !same_aac) {
    return false;
  }
  CapabilityRequest before;
  before.stream = from.info;
  CapabilityRequest after;
  after.stream = to.info;
  for (const CapabilityRequest* request : {&before, &after}) {
    if (absl::Status status = Validate(*request); !status.ok()) {
      return status;
    }
  }
  const std::scoped_lock lock(mutex_);
  DropStaleLocked();
  const absl::StatusOr<std::vector<Match>> current = MatchesLocked(before);
  if (!current.ok()) {
    return current.status();
  }
  const absl::StatusOr<std::vector<Match>> next = MatchesLocked(after);
  if (!next.ok()) {
    return next.status();
  }
  return std::ranges::any_of(*next, [&](const Match& candidate) {
    if (video && !candidate.decoder->adaptive_playback) {
      return false;
    }
    return std::ranges::any_of(*current, [&](const Match& existing) {
      return existing.decoder == candidate.decoder;
    });
  });
}

}
