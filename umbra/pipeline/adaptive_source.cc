#include "umbra/pipeline/adaptive_source.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <ranges>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/match.h"
#include "absl/strings/str_cat.h"
#include "absl/time/clock.h"
#include "absl/time/time.h"
#include "penumbra/interface/crypto_provider.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/evidence.h"
#include "penumbra/interface/http_transport.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra/interface/stream_info.h"
#include "umbra/abr/bandwidth_estimator.h"
#include "umbra/abr/output_caps.h"
#include "umbra/abr/policy.h"
#include "umbra/abr/rendition_filter.h"
#include "umbra/base/error_catalogue.h"
#include "umbra/base/error_detail.h"
#include "umbra/base/status.h"
#include "umbra/base/tick_clock.h"
#include "umbra/base/time_ticks.h"
#include "umbra/base/url_redactor.h"
#include "umbra/codec/codec_string.h"
#include "umbra/demux/demuxer.h"
#include "umbra/demux/ebml.h"
#include "umbra/demux/mkv_demuxer.h"
#include "umbra/demux/mp4_demuxer.h"
#include "umbra/demux/packed_audio_demuxer.h"
#include "umbra/demux/ts_demuxer.h"
#include "umbra/demux/ts_framing.h"
#include "umbra/drm/hls_sample_aes.h"
#include "umbra/drm/sample_decryption.h"
#include "umbra/fetch/backoff.h"
#include "umbra/fetch/content_steering.h"
#include "umbra/fetch/fetch_failure.h"
#include "umbra/fetch/fetch_types.h"
#include "umbra/fetch/recovery_errors.h"
#include "umbra/fetch/recovery_ladder.h"
#include "umbra/fetch/segment_fetcher.h"
#include "umbra/manifest/dash_live.h"
#include "umbra/manifest/hls_live.h"
#include "umbra/manifest/hls_low_latency.h"
#include "umbra/manifest/hls_refresh.h"
#include "umbra/manifest/ids.h"
#include "umbra/manifest/presentation.h"
#include "umbra/manifest/refresh.h"
#include "umbra/manifest/segment.h"
#include "umbra/manifest/segment_index.h"
#include "umbra/observability/evidence_format.h"
#include "umbra/observability/log.h"
#include "umbra/observability/trace.h"
#include "umbra/pipeline/buffer_manager.h"
#include "umbra/pipeline/cmcd_options.h"
#include "umbra/pipeline/dash_index_resolver.h"
#include "umbra/pipeline/hls_index_resolver.h"
#include "umbra/pipeline/live_timeline.h"
#include "umbra/pipeline/live_timeline_builder.h"
#include "umbra/pipeline/producer_clock.h"
#include "umbra/pipeline/sample_rendition.h"
#include "umbra/pipeline/sample_source.h"
#include "umbra/pipeline/stream_configuration.h"
#include "umbra/player/statistics.h"
#include "umbra/player/tracks.h"
#include "umbra/settings/settings_keys.h"
#include "umbra/settings/store.h"
#include "umbra/source/cmcd.h"
#include "umbra/source/url.h"

namespace umbra::pipeline {
namespace {

constexpr size_t kMaxDemuxSteps = 100000;
constexpr size_t kMaxHeldTimedMetadata = 64;
constexpr uint32_t kVideoPipelineTrack = 1;
constexpr uint32_t kAudioPipelineTrack = 2;
constexpr std::int64_t kUnknownBufferMs = -1;
constexpr std::int64_t kFallbackSegmentDurationMs = 4000;
constexpr absl::Duration kPlayheadPollInterval = absl::Milliseconds(250);
constexpr absl::Duration kDefaultLiveTimelineTick = absl::Seconds(2);
constexpr absl::Duration kMinimumLiveTimelineTick = absl::Milliseconds(500);
constexpr absl::Duration kEarlyAvailabilityMargin = absl::Milliseconds(50);
constexpr penumbra::TimeDelta kBufferedGapTolerance =
    penumbra::TimeDelta::FromMilliseconds(100);

base::ErrorDetail ErrorFor(const absl::Status& status) {
  const base::UrlRedactor redactor;
  const auto attached = base::GetErrorDetail(status);
  if (attached.ok() && attached->has_value()) {
    base::ErrorDetail detail = **attached;
    detail.context["status_message"] = redactor.RedactText(status.message());
    detail.context["status_code"] =
        std::string(absl::StatusCodeToString(status.code()));
    return detail;
  }
  const base::ErrorCode code =
      status.code() == absl::StatusCode::kInvalidArgument ||
              status.code() == absl::StatusCode::kFailedPrecondition
          ? base::ErrorCode::kManifestInvalid
          : base::ErrorCode::kMediaCorrupt;
  const base::ErrorCatalogueEntry* entry = base::FindError(code);
  assert(entry != nullptr);
  return {code,
          entry->category,
          entry->severity,
          entry->retryable,
          {{"status", std::string(absl::StatusCodeToString(status.code()))},
           {"status_message", redactor.RedactText(status.message())}},
          nullptr};
}

bool IsInvalidManifestStatus(const absl::Status& status) {
  const auto detail = base::GetErrorDetail(status);
  return detail.ok() && detail->has_value() &&
         detail->value().code == base::ErrorCode::kManifestInvalid;
}

std::shared_ptr<const manifest::Track> FindTrackOfType(
    const manifest::Presentation& presentation, penumbra::StreamType type,
    const manifest::TrackId& track_id) {
  for (const auto& period : presentation.periods) {
    for (const auto& set : period->switching_sets) {
      if (set->type != type) {
        continue;
      }
      for (const auto& track : set->tracks) {
        if (track->id == track_id) {
          return track;
        }
      }
    }
  }
  return nullptr;
}

std::optional<std::string_view> HlsAudioGroup(const manifest::Track& track) {
  const auto* extension =
      std::get_if<manifest::HlsTrackExtension>(&track.extension);
  if (extension == nullptr || !extension->audio_group.has_value()) {
    return std::nullopt;
  }
  return *extension->audio_group;
}

bool HasMuxedOnlyHlsAudio(const manifest::Presentation& presentation,
                          const manifest::Track* video) {
  if (presentation.protocol != manifest::Protocol::kHls ||
      !presentation.hls.has_value() || video == nullptr) {
    return false;
  }
  const auto* extension =
      std::get_if<manifest::HlsTrackExtension>(&video->extension);
  if (extension == nullptr || !extension->audio_group.has_value()) {
    return false;
  }
  bool found = false;
  for (const auto& rendition : presentation.hls->renditions) {
    if (rendition.type == manifest::RenditionType::kAudio &&
        rendition.group_id == *extension->audio_group) {
      if (rendition.uri.has_value()) {
        return false;
      }
      found = true;
    }
  }
  return found;
}

bool HasMuxedDefaultHlsAudio(const manifest::Presentation& presentation,
                             const manifest::Track* video) {
  if (presentation.protocol != manifest::Protocol::kHls ||
      !presentation.hls.has_value() || video == nullptr) {
    return false;
  }
  const auto* extension =
      std::get_if<manifest::HlsTrackExtension>(&video->extension);
  if (extension == nullptr || !extension->audio_group.has_value()) {
    return false;
  }
  return std::ranges::any_of(
      presentation.hls->renditions, [&](const manifest::HlsRendition& value) {
        return value.type == manifest::RenditionType::kAudio &&
               value.group_id == *extension->audio_group && value.is_default &&
               !value.uri.has_value();
      });
}

bool IsHlsAudioSelectionAllowed(
    const manifest::Presentation& presentation, const manifest::Track* video,
    const std::shared_ptr<const manifest::Track>& audio) {
  if (audio->IsMuxedAudio() && video != nullptr) {
    return HlsAudioGroup(*audio) == HlsAudioGroup(*video);
  }
  if (HasMuxedOnlyHlsAudio(presentation, video)) {
    return false;
  }
  if (presentation.protocol != manifest::Protocol::kHls || video == nullptr ||
      video->allowed_audio.empty()) {
    return true;
  }
  const manifest::SwitchingSet* original_set = nullptr;
  for (const auto& period : presentation.periods) {
    for (const auto& set : period->switching_sets) {
      if (set->type != penumbra::StreamType::kAudio) {
        continue;
      }
      if (std::ranges::find(set->tracks, audio) != set->tracks.end()) {
        return std::ranges::find(video->allowed_audio, set->id) !=
               video->allowed_audio.end();
      }
      if (original_set == nullptr &&
          std::ranges::any_of(set->tracks, [&](const auto& track) {
            return track->id == audio->id;
          })) {
        original_set = set.get();
      }
    }
  }
  return original_set != nullptr &&
         std::ranges::find(video->allowed_audio, original_set->id) !=
             video->allowed_audio.end();
}

std::shared_ptr<const manifest::Track> AudioForVideo(
    const manifest::Presentation& presentation, const manifest::Track& video,
    const std::shared_ptr<const manifest::Track>& audio) {
  if (audio == nullptr ||
      IsHlsAudioSelectionAllowed(presentation, &video, audio)) {
    return audio;
  }
  if (audio->IsMuxedAudio()) {
    const auto& declarations =
        std::get<manifest::HlsTrackExtension>(audio->extension)
            .embedded_audio_declarations;
    const auto group = HlsAudioGroup(video);
    if (!declarations.empty() && group) {
      auto candidate =
          FindTrackOfType(presentation, penumbra::StreamType::kAudio,
                          manifest::HlsEmbeddedAudioTrackId(*group));
      if (candidate != nullptr && candidate->IsMuxedAudio() &&
          std::get<manifest::HlsTrackExtension>(candidate->extension)
                  .embedded_audio_declarations == declarations) {
        return candidate;
      }
      return nullptr;
    }
    for (const auto& period : presentation.periods) {
      const auto* set = period->FindSwitchingSetOf(audio->id);
      if (set == nullptr) {
        continue;
      }
      for (const auto& candidate : set->tracks) {
        if (candidate->IsMuxedAudio() &&
            HlsAudioGroup(*candidate) == HlsAudioGroup(video)) {
          return candidate;
        }
      }
    }
  }
  return nullptr;
}

std::shared_ptr<const manifest::Track> FindSwitchingSetRendition(
    const manifest::Presentation& presentation, const manifest::Track& current,
    const manifest::TrackId& track_id) {
  for (const auto& period : presentation.periods) {
    const manifest::SwitchingSet* set = period->FindSwitchingSetOf(current.id);
    if (set == nullptr || set->type != current.type()) {
      continue;
    }
    for (const auto& candidate : set->tracks) {
      if (candidate->id == track_id) {
        return candidate;
      }
    }
  }
  return nullptr;
}

bool HasRole(const manifest::SwitchingSet& set, manifest::Role role) {
  return std::ranges::find(set.roles, role) != set.roles.end();
}

umbra::player::AudioTrackKind AudioKindFor(const manifest::SwitchingSet& set) {
  if (HasRole(set, manifest::Role::kDescription)) {
    return umbra::player::AudioTrackKind::kDescriptions;
  }
  if (HasRole(set, manifest::Role::kCommentary)) {
    return umbra::player::AudioTrackKind::kCommentary;
  }
  if (HasRole(set, manifest::Role::kDub)) {
    return umbra::player::AudioTrackKind::kDub;
  }
  if (HasRole(set, manifest::Role::kSign)) {
    return umbra::player::AudioTrackKind::kSign;
  }
  if (HasRole(set, manifest::Role::kEmergency)) {
    return umbra::player::AudioTrackKind::kEmergency;
  }
  if (HasRole(set, manifest::Role::kMain)) {
    return umbra::player::AudioTrackKind::kMain;
  }
  return umbra::player::AudioTrackKind::kAlternative;
}

umbra::player::VideoTrackKind VideoKindFor(const manifest::SwitchingSet& set) {
  if (HasRole(set, manifest::Role::kDescription)) {
    return umbra::player::VideoTrackKind::kDescriptions;
  }
  if (HasRole(set, manifest::Role::kCommentary)) {
    return umbra::player::VideoTrackKind::kCommentary;
  }
  if (HasRole(set, manifest::Role::kEmergency)) {
    return umbra::player::VideoTrackKind::kEmergency;
  }
  if (HasRole(set, manifest::Role::kCaption)) {
    return umbra::player::VideoTrackKind::kCaptions;
  }
  if (HasRole(set, manifest::Role::kSubtitle)) {
    return umbra::player::VideoTrackKind::kSubtitles;
  }
  if (HasRole(set, manifest::Role::kSign)) {
    return umbra::player::VideoTrackKind::kSign;
  }
  if (HasRole(set, manifest::Role::kMain)) {
    return umbra::player::VideoTrackKind::kMain;
  }
  return umbra::player::VideoTrackKind::kAlternative;
}

std::shared_ptr<const manifest::Track> PickTrack(
    const manifest::Presentation& presentation, penumbra::StreamType type,
    const std::optional<manifest::TrackId>& requested = std::nullopt) {
  if (requested.has_value()) {
    if (auto track = FindTrackOfType(presentation, type, *requested);
        track != nullptr) {
      return track;
    }
  }
  for (const auto& period : presentation.periods) {
    for (const auto& set : period->switching_sets) {
      if (set->type != type || set->tracks.empty()) {
        continue;
      }
      return set->tracks.front();
    }
  }
  return nullptr;
}

std::shared_ptr<const manifest::Track> InitialAudioTrack(
    const AdaptiveSourceConfig& config, const manifest::Track* video) {
  auto audio = PickTrack(*config.presentation, penumbra::StreamType::kAudio,
                         config.initial_audio_track);
  const bool only_muxed = HasMuxedOnlyHlsAudio(*config.presentation, video);
  const bool prefer_muxed =
      only_muxed || (!config.initial_audio_track.has_value() &&
                     HasMuxedDefaultHlsAudio(*config.presentation, video));
  if (!prefer_muxed &&
      (audio == nullptr || !audio->IsMuxedAudio() ||
       IsHlsAudioSelectionAllowed(*config.presentation, video, audio))) {
    return audio;
  }
  for (const auto& period : config.presentation->periods) {
    for (const auto& set : period->switching_sets) {
      if (set->type != penumbra::StreamType::kAudio) {
        continue;
      }
      for (const auto& track : set->tracks) {
        if ((!prefer_muxed || track->IsMuxedAudio()) &&
            IsHlsAudioSelectionAllowed(*config.presentation, video, track)) {
          return track;
        }
      }
    }
  }
  return nullptr;
}

fetch::ChunkMeasurement ChunkMeasurementFromSetting(
    settings::AbrLlEstimator estimator) {
  switch (estimator) {
    case settings::AbrLlEstimator::kChunkBurst:
      return fetch::ChunkMeasurement::kChunkBurst;
    case settings::AbrLlEstimator::kRequest:
      return fetch::ChunkMeasurement::kRequest;
    case settings::AbrLlEstimator::kAuto:
      break;
  }
  return fetch::ChunkMeasurement::kAuto;
}

std::shared_ptr<abr::BandwidthEstimator> MakeBandwidthEstimator(
    const AdaptiveSourceConfig& config) {
  if (config.bandwidth_estimator == nullptr) {
    abr::BandwidthEstimatorConfig estimator =
        config.settings.has_value()
            ? abr::ReadBandwidthEstimatorConfig(*config.settings)
            : abr::BandwidthEstimatorConfig{};
    estimator.min_sample_bytes = config.fetch.link_min_sample_bytes;
    return abr::CreateBandwidthEstimator(estimator);
  }
  if (config.settings.has_value()) {
    config.bandwidth_estimator->Reconfigure(
        abr::ReadBandwidthEstimatorConfig(*config.settings));
  }
  return config.bandwidth_estimator;
}

std::shared_ptr<const manifest::Track> FindManifestTrack(
    const manifest::Presentation& presentation,
    const manifest::TrackId& track_id,
    const std::optional<manifest::PeriodId>& period_id = std::nullopt) {
  for (const auto& period : presentation.periods) {
    if (period == nullptr ||
        (period_id.has_value() && period->id != *period_id)) {
      continue;
    }
    for (const auto& set : period->switching_sets) {
      if (set == nullptr) {
        continue;
      }
      for (const auto& track : set->tracks) {
        if (track != nullptr && track->id == track_id) {
          return track;
        }
      }
    }
  }
  return nullptr;
}

bool SameSwitchingSet(const manifest::Presentation& presentation,
                      const std::shared_ptr<const manifest::Track>& first,
                      const std::shared_ptr<const manifest::Track>& second) {
  for (const auto& period : presentation.periods) {
    for (const auto& set : period->switching_sets) {
      if (std::ranges::find(set->tracks, first) != set->tracks.end() &&
          std::ranges::find(set->tracks, second) != set->tracks.end()) {
        return true;
      }
    }
  }
  return false;
}

std::string TrackBaseUrl(const manifest::Track& track,
                         const std::string& manifest_url) {
  const auto* dash =
      std::get_if<manifest::DashTrackExtension>(&track.extension);
  if (dash != nullptr && !dash->base_urls.empty() &&
      !dash->base_urls.front().empty()) {
    return dash->base_urls.front();
  }
  return manifest_url;
}

std::optional<penumbra::MediaTime> FinitePeriodEnd(
    const manifest::Period& period) {
  const penumbra::MediaTime end = period.End();
  if (!end.is_finite()) {
    return std::nullopt;
  }
  return end;
}

struct DashPathway {
  std::string id;
  std::string base_url;
};

std::vector<DashPathway> DashPathways(const manifest::DashTrackExtension& dash,
                                      const std::string& manifest_url) {
  const bool declared = dash.base_url_ids.size() == dash.base_urls.size();
  std::vector<DashPathway> pathways;
  pathways.reserve(dash.base_urls.size());
  for (size_t index = 0; index < dash.base_urls.size(); ++index) {
    const std::string& url = dash.base_urls[index];
    const std::string& base_url = url.empty() ? manifest_url : url;
    pathways.push_back({.id = declared && !dash.base_url_ids[index].empty()
                                  ? dash.base_url_ids[index]
                                  : base_url,
                        .base_url = base_url});
  }
  return pathways;
}

struct PeriodBounds {
  std::optional<penumbra::MediaTime> end;
  bool closed = false;
  bool has_successor = false;
};

PeriodBounds TrackPeriodBounds(
    const manifest::Presentation& presentation,
    const std::shared_ptr<const manifest::Track>& track,
    std::optional<penumbra::MediaTime> live_edge) {
  PeriodBounds bounds;
  if (presentation.protocol != manifest::Protocol::kDash) {
    return bounds;
  }
  const auto& periods = presentation.periods;
  for (size_t index = 0; index < periods.size(); ++index) {
    for (const auto& set : periods[index]->switching_sets) {
      if (std::ranges::find(set->tracks, track) == set->tracks.end()) {
        continue;
      }
      bounds.end = FinitePeriodEnd(*periods[index]);
      bounds.has_successor = index + 1 < periods.size();
      bounds.closed =
          bounds.has_successor &&
          (!live_edge.has_value() || periods[index + 1]->start <= *live_edge);
      return bounds;
    }
  }
  return bounds;
}

bool SameIndexUrl(const std::string& first_base, const std::string& second_base,
                  const manifest::IndexLocation& location) {
  const auto first = source::ResolveReference(first_base, location.uri);
  const auto second = source::ResolveReference(second_base, location.uri);
  return first.ok() && second.ok() && first->ToString() == second->ToString();
}

class FixedLoadPolicy final : public fetch::LoadPolicy {
 public:
  explicit FixedLoadPolicy(BufferManager::Config config) : config_(config) {}

  [[nodiscard]] fetch::LoadWindow WindowFor(
      fetch::StreamKind kind) const override {
    auto until = position_ +
                 penumbra::TimeDelta::FromMilliseconds(config_.forward_goal_ms);
    for (const auto& gap : gaps_.at(static_cast<size_t>(kind))) {
      if (until <= gap.start) {
        break;
      }
      until = until + (gap.end - std::max(position_, gap.start));
    }
    return {.demand_until = until,
            .prefetch_until = until,
            .byte_budget = kind == fetch::StreamKind::kAudio
                               ? config_.audio_max_bytes
                               : config_.video_max_bytes,
            .max_queued_segments = kind == fetch::StreamKind::kVideo
                                       ? startup_video_limit_.value_or(
                                             std::numeric_limits<int>::max())
                                       : std::numeric_limits<int>::max()};
  }

  void BeginVideoDiscovery() { startup_video_limit_ = 1; }

  void WaitForAudioConfiguration() {
    if (startup_video_limit_.has_value()) {
      startup_video_limit_ = 0;
    }
  }

  bool FinishVideoDiscovery() {
    return std::exchange(startup_video_limit_, std::nullopt).has_value();
  }

  void SetPosition(penumbra::MediaTime position) {
    position_ = position;
    for (auto& gaps : gaps_) {
      while (!gaps.empty() && gaps.front().end <= position) {
        gaps.pop_front();
      }
    }
  }

  void Reset(penumbra::MediaTime position) {
    gaps_ = {};
    position_ = position;
  }

  void CrossPeriodBoundary(fetch::StreamKind kind,
                           penumbra::MediaTime previous_end,
                           penumbra::MediaTime next_start) {
    const auto gap_start = previous_end.is_finite() ? previous_end : position_;
    if (gap_start < next_start && position_ < next_start) {
      auto& gaps = gaps_.at(static_cast<size_t>(kind));
      if (!gaps.empty() && gap_start <= gaps.back().end) {
        gaps.back().end = std::max(gaps.back().end, next_start);
      } else {
        gaps.push_back({.start = gap_start, .end = next_start});
      }
    }
  }

 private:
  struct Gap {
    penumbra::MediaTime start;
    penumbra::MediaTime end;
  };
  std::optional<int> startup_video_limit_;
  BufferManager::Config config_;
  penumbra::MediaTime position_ = penumbra::MediaTime::Zero();
  std::array<std::deque<Gap>, fetch::kStreamKindCount> gaps_;
};

std::string EncodeQueryValue(std::string_view value) {
  constexpr std::array<char, 16> kHex = {'0', '1', '2', '3', '4', '5',
                                         '6', '7', '8', '9', 'A', 'B',
                                         'C', 'D', 'E', 'F'};
  std::string encoded;
  for (const unsigned char character : value) {
    if ((character >= 'a' && character <= 'z') ||
        (character >= 'A' && character <= 'Z') ||
        (character >= '0' && character <= '9') || character == '-' ||
        character == '_' || character == '.' || character == '~') {
      encoded.push_back(static_cast<char>(character));
    } else {
      encoded.push_back('%');
      encoded.push_back(kHex.at(character >> 4));
      encoded.push_back(kHex.at(character & 0x0f));
    }
  }
  return encoded;
}

std::string CloneUri(std::string uri, const fetch::PathwayClone& clone) {
  const size_t scheme = uri.find("://");
  if (!clone.host.empty() && scheme != std::string::npos) {
    const size_t authority = scheme + 3;
    const size_t end = uri.find_first_of("/?#", authority);
    uri.replace(authority,
                end == std::string::npos ? std::string::npos : end - authority,
                clone.host);
  }
  const size_t fragment_position = uri.find('#');
  const std::string fragment = fragment_position == std::string::npos
                                   ? std::string()
                                   : uri.substr(fragment_position);
  if (fragment_position != std::string::npos) {
    uri.resize(fragment_position);
  }
  for (const auto& [key, value] : clone.query_parameters) {
    uri.push_back(uri.find('?') == std::string::npos ? '?' : '&');
    uri.append(EncodeQueryValue(key));
    uri.push_back('=');
    uri.append(EncodeQueryValue(value));
  }
  uri.append(fragment);
  return uri;
}

std::shared_ptr<const manifest::Track> CloneTrack(
    const std::shared_ptr<const manifest::Track>& track,
    const fetch::PathwayClone& clone) {
  const manifest::SegmentIndex* index = track->segments.Index();
  if (index == nullptr ||
      index->IndexKind() != manifest::SegmentIndex::Kind::kExplicit) {
    return nullptr;
  }
  manifest::ExplicitSegmentIndexParameters parameters;
  parameters.first_sequence_number = index->FirstSequenceNumber();
  parameters.init_sections = index->InitSections();
  parameters.key_references = index->KeyReferences();
  for (manifest::InitSection& section : parameters.init_sections) {
    section.uri = CloneUri(std::move(section.uri), clone);
  }
  for (manifest::KeyReference& key : parameters.key_references) {
    key.uri = CloneUri(std::move(key.uri), clone);
  }
  parameters.segments.reserve(index->size());
  for (size_t position = 0; position < index->size(); ++position) {
    manifest::Segment segment = index->At(position);
    segment.uri = CloneUri(std::move(segment.uri), clone);
    for (manifest::HlsPart& part : segment.hls_parts) {
      part.uri = CloneUri(std::move(part.uri), clone);
    }
    parameters.segments.push_back(std::move(segment));
  }
  if (const manifest::HlsOpenSegment* open = index->OpenSegment();
      open != nullptr) {
    parameters.open_segment = *open;
    for (manifest::HlsPart& part : parameters.open_segment->segment.hls_parts) {
      part.uri = CloneUri(std::move(part.uri), clone);
    }
    if (parameters.open_segment->part_hint.has_value()) {
      parameters.open_segment->part_hint->uri =
          CloneUri(std::move(parameters.open_segment->part_hint->uri), clone);
    }
  }
  auto cloned_index =
      manifest::ExplicitSegmentIndex::Create(std::move(parameters));
  if (!cloned_index.ok()) {
    return nullptr;
  }
  manifest::Track cloned = *track;
  cloned.segments = manifest::SegmentIndexProvider::Resolved(*cloned_index);
  auto* extension = std::get_if<manifest::HlsTrackExtension>(&cloned.extension);
  if (extension != nullptr) {
    extension->pathway_id = clone.id;
  }
  return manifest::Freeze(std::move(cloned));
}

class PresentationRecovery final : public fetch::RedundancyProvider,
                                   public fetch::RenditionControl {
 public:
  PresentationRecovery(std::shared_ptr<const manifest::Presentation> model,
                       std::string base_url)
      : model_(std::move(model)), base_url_(std::move(base_url)) {}

  void SetActivePeriod(fetch::StreamKind kind, const manifest::Period* period) {
    active_period_ids_.at(static_cast<size_t>(kind)) =
        period == nullptr ? std::nullopt
                          : std::optional<manifest::PeriodId>(period->id);
  }

  void SetActivePeriods(const manifest::Period* period) {
    SetActivePeriod(fetch::StreamKind::kVideo, period);
    SetActivePeriod(fetch::StreamKind::kAudio, period);
  }

  void SetPresentation(
      std::shared_ptr<const manifest::Presentation> presentation,
      std::string base_url) {
    model_ = std::move(presentation);
    base_url_ = std::move(base_url);
  }

  std::vector<fetch::RedundantSource> SourcesFor(
      fetch::StreamKind kind, const manifest::TrackId& id) override {
    if (model_->protocol == manifest::Protocol::kDash &&
        ActivePeriod(kind) == nullptr) {
      return {};
    }
    std::vector<std::shared_ptr<const manifest::Track>> tracks =
        TracksWithId(kind, id);
    if (tracks.empty()) {
      return {};
    }
    const auto& primary = tracks.front();
    if (const auto* hls =
            std::get_if<manifest::HlsTrackExtension>(&primary->extension)) {
      return HlsSources(*hls, primary);
    }
    if (const auto* dash =
            std::get_if<manifest::DashTrackExtension>(&primary->extension);
        dash != nullptr && !dash->base_urls.empty()) {
      return DashSources(primary, *dash, base_url_);
    }
    return {{.pathway_id = base_url_,
             .track = primary,
             .base_url = base_url_,
             .cloned = false}};
  }

  void OnPathwayClones(
      const std::vector<fetch::PathwayClone>& clones) override {
    clones_ = clones;
  }

  void ExcludeRendition(fetch::StreamKind kind, const manifest::TrackId& track,
                        base::TimeTicks until) override {
    static_cast<void>(kind);
    excluded_[track] = until;
  }

  void RestoreRendition(fetch::StreamKind kind,
                        const manifest::TrackId& track) override {
    static_cast<void>(kind);
    excluded_.erase(track);
  }

  std::optional<fetch::StreamSelection> SelectAlternative(
      fetch::StreamKind kind, const manifest::TrackId& failed) override {
    if (model_->protocol == manifest::Protocol::kDash &&
        ActivePeriod(kind) == nullptr) {
      return std::nullopt;
    }
    const penumbra::StreamType type = kind == fetch::StreamKind::kVideo
                                          ? penumbra::StreamType::kVideo
                                          : penumbra::StreamType::kAudio;
    if (const manifest::Period* period = ActivePeriod(kind);
        period != nullptr) {
      return AlternativeForPeriod(*period, type, failed);
    }
    for (const auto& period : model_->periods) {
      if (auto selection = AlternativeForPeriod(*period, type, failed);
          selection.has_value()) {
        return selection;
      }
    }
    return std::nullopt;
  }

 private:
  [[nodiscard]] std::optional<fetch::StreamSelection> AlternativeForPeriod(
      const manifest::Period& period, penumbra::StreamType type,
      const manifest::TrackId& failed) const {
    if (model_->protocol == manifest::Protocol::kHls &&
        type == penumbra::StreamType::kAudio) {
      return std::nullopt;
    }
    for (const auto& set : period.switching_sets) {
      if (set->type != type) {
        continue;
      }
      for (const auto& track : set->tracks) {
        if (track->id != failed && !excluded_.contains(track->id)) {
          return fetch::StreamSelection{
              .track = track,
              .base_url = base_url_,
              .dynamic = model_->type == manifest::PresentationType::kDynamic,
              .period_end = FinitePeriodEnd(period),
              .period_start = std::nullopt};
        }
      }
    }
    return std::nullopt;
  }

  [[nodiscard]] std::vector<std::shared_ptr<const manifest::Track>>
  TracksWithId(fetch::StreamKind kind, const manifest::TrackId& id) const {
    std::vector<std::shared_ptr<const manifest::Track>> tracks;
    if (const manifest::Period* period = ActivePeriod(kind);
        period != nullptr) {
      for (const auto& set : period->switching_sets) {
        for (const auto& track : set->tracks) {
          if (track->id == id) {
            tracks.push_back(track);
          }
        }
      }
      return tracks;
    }
    for (const auto& period : model_->periods) {
      for (const auto& set : period->switching_sets) {
        for (const auto& track : set->tracks) {
          if (track->id == id) {
            tracks.push_back(track);
          }
        }
      }
    }
    return tracks;
  }

  [[nodiscard]] const manifest::Period* ActivePeriod(
      fetch::StreamKind kind) const {
    const auto& id = active_period_ids_.at(static_cast<size_t>(kind));
    return id.has_value() ? model_->FindPeriodById(*id) : nullptr;
  }

  [[nodiscard]] static bool IsHlsRedundant(
      const manifest::HlsTrackExtension& primary,
      const manifest::Track& candidate,
      const manifest::HlsTrackExtension* extension,
      const manifest::Track& primary_track) {
    if (extension == nullptr) {
      return false;
    }
    if (primary.stable_variant_id.has_value()) {
      return extension->stable_variant_id == primary.stable_variant_id;
    }
    return candidate.bandwidth_bps == primary_track.bandwidth_bps &&
           candidate.codecs == primary_track.codecs &&
           candidate.type() == primary_track.type();
  }

  [[nodiscard]] std::vector<fetch::RedundantSource> HlsSources(
      const manifest::HlsTrackExtension& primary,
      const std::shared_ptr<const manifest::Track>& primary_track) const {
    std::vector<fetch::RedundantSource> sources;
    if (primary_track->type() == penumbra::StreamType::kAudio) {
      sources.push_back({.pathway_id = primary.pathway_id.value_or(""),
                         .track = primary_track,
                         .base_url = base_url_});
      AddClones(primary_track, primary, sources);
      return sources;
    }
    for (const auto& period : model_->periods) {
      for (const auto& set : period->switching_sets) {
        for (const auto& track : set->tracks) {
          const auto* extension =
              std::get_if<manifest::HlsTrackExtension>(&track->extension);
          if (!IsHlsRedundant(primary, *track, extension, *primary_track)) {
            continue;
          }
          sources.push_back({.pathway_id = extension->pathway_id.value_or(""),
                             .track = track,
                             .base_url = base_url_,
                             .cloned = false});
          AddClones(track, *extension, sources);
        }
      }
    }
    return sources;
  }

  void AddClones(const std::shared_ptr<const manifest::Track>& track,
                 const manifest::HlsTrackExtension& extension,
                 std::vector<fetch::RedundantSource>& sources) const {
    for (const fetch::PathwayClone& clone : clones_) {
      if (extension.pathway_id != clone.base_id) {
        continue;
      }
      std::shared_ptr<const manifest::Track> cloned = CloneTrack(track, clone);
      if (cloned != nullptr) {
        sources.push_back({.pathway_id = clone.id,
                           .track = std::move(cloned),
                           .base_url = base_url_,
                           .cloned = true});
      }
    }
  }

  [[nodiscard]] static std::vector<fetch::RedundantSource> DashSources(
      const std::shared_ptr<const manifest::Track>& track,
      const manifest::DashTrackExtension& dash,
      const std::string& manifest_url) {
    std::vector<fetch::RedundantSource> sources;
    for (DashPathway& pathway : DashPathways(dash, manifest_url)) {
      sources.push_back({.pathway_id = std::move(pathway.id),
                         .track = track,
                         .base_url = std::move(pathway.base_url),
                         .cloned = false});
    }
    return sources;
  }

  std::shared_ptr<const manifest::Presentation> model_;
  std::string base_url_;
  std::array<std::optional<manifest::PeriodId>, fetch::kStreamKindCount>
      active_period_ids_;
  std::vector<fetch::PathwayClone> clones_;
  std::map<manifest::TrackId, base::TimeTicks> excluded_;
};

class AdaptiveRecoveryTarget final : public fetch::RecoveryTarget {
 public:
  using SelectionCallback = std::function<absl::Status(
      fetch::StreamKind, const fetch::StreamSelection&, fetch::SwitchMode)>;

  AdaptiveRecoveryTarget(fetch::SegmentFetcher* fetcher,
                         SelectionCallback select)
      : fetcher_(fetcher), select_(std::move(select)) {}

  absl::Status SelectTrack(fetch::StreamKind kind,
                           fetch::StreamSelection selection,
                           fetch::SwitchMode mode) override {
    return select_(kind, selection, mode);
  }

  void Retry(fetch::StreamKind kind) override { fetcher_->Retry(kind); }
  void Resync(fetch::StreamKind kind) override { fetcher_->Retry(kind); }
  void ClearTrack(fetch::StreamKind kind) override {
    fetcher_->ClearTrack(kind);
  }

 private:
  fetch::SegmentFetcher* fetcher_;
  SelectionCallback select_;
};

}

class AdaptiveSource::Impl final : public fetch::SegmentSink,
                                   public fetch::TransferTimingSink,
                                   public std::enable_shared_from_this<Impl> {
 private:
  struct BufferedRange {
    penumbra::MediaTime start;
    penumbra::MediaTime end;
  };
  struct Queue;
  struct PendingSeek {
    penumbra::SeekTicket ticket;
    penumbra::MediaTime position;
    uint64_t epoch;
  };
  struct SeekSelection {
    const manifest::Period* period = nullptr;
    std::shared_ptr<const manifest::Track> video;
    std::shared_ptr<const manifest::Track> audio;
    std::shared_ptr<const manifest::Track> automatic_video;
    bool changed = false;
  };
  struct PresentationUpdate {
    std::shared_ptr<const manifest::Presentation> presentation;
    std::string manifest_url;
  };

 public:
  class OutputAdapter final : public demux::DemuxerOutput {
   public:
    OutputAdapter(Impl* owner, fetch::StreamKind kind)
        : owner_(owner), kind_(kind) {}

    void OnStreams(std::vector<penumbra::StreamInfo> streams) override {
      owner_->OnDemuxStreams(kind_, std::move(streams));
    }
    void OnMetadataStream(const demux::MetadataStreamInfo& stream) override {
      if (!owner_->closed_ && !owner_->pending_seek_.has_value() &&
          owner_->config_.text_observer != nullptr) {
        owner_->config_.text_observer->OnMetadataStream(stream);
      }
    }
    void OnSeekMap(std::shared_ptr<const demux::SeekMap> seek_map) override {
      static_cast<void>(seek_map);
    }
    void OnSample(penumbra::EncodedSample sample) override {
      owner_->OnDemuxSample(kind_, std::move(sample));
    }
    void OnTimedMetadata(demux::TimedMetadataItem item) override {
      owner_->OnDemuxTimedMetadata(kind_, std::move(item));
    }
    void OnProducerReferenceTime(
        const demux::ProducerReferenceTime& reference) override {
      owner_->OnDemuxProducerReference(kind_, reference);
    }

   private:
    Impl* owner_;
    fetch::StreamKind kind_;
  };

  explicit Impl(AdaptiveSourceConfig config)
      : config_(std::move(config)),
        fixed_policy_(std::make_shared<FixedLoadPolicy>(config_.buffer)),
        policy_(config_.load_policy == nullptr
                    ? std::static_pointer_cast<fetch::LoadPolicy>(fixed_policy_)
                    : config_.load_policy),
        video_track_(
            PickTrack(*config_.presentation, penumbra::StreamType::kVideo)),
        automatic_video_track_(video_track_),
        audio_track_(InitialAudioTrack(config_, video_track_.get())),
        bandwidth_estimator_(MakeBandwidthEstimator(config_)),
        abr_policy_(config_.abr_policy != nullptr
                        ? config_.abr_policy
                        : abr::CreateAbrPolicy(
                              config_.settings.has_value()
                                  ? abr::ReadAbrPolicyConfig(*config_.settings)
                                  : abr::AbrPolicyConfig{})),
        hls_live_timeline_(config_.presentation->protocol ==
                               manifest::Protocol::kHls &&
                           config_.presentation->type ==
                               manifest::PresentationType::kDynamic) {}

  absl::Status Start(std::shared_ptr<SampleSink> sink) {
    sink_ = std::move(sink);
    deliver_rendition_provenance_ = sink_->WantsRenditionProvenance();
    if (config_.presentation->protocol == manifest::Protocol::kDash &&
        config_.presentation->type == manifest::PresentationType::kDynamic) {
      const std::function<absl::Time()> wall_clock =
          config_.wall_clock == nullptr
              ? std::function<absl::Time()>([] { return absl::Now(); })
              : config_.wall_clock;
      const std::weak_ptr<Impl> weak = weak_from_this();
      manifest::ResolveDashUtcOffset(
          *config_.presentation, config_.transport, config_.runner, wall_clock,
          config_.dash_default_utc_timing_url, SelectedClockSource(),
          config_.manifest_url,
          [weak](absl::StatusOr<absl::Duration> offset) {
            const std::shared_ptr<Impl> owner = weak.lock();
            if (owner == nullptr || owner->closed_) {
              return;
            }
            owner->StartDashLive(offset.ok() ? *offset : absl::ZeroDuration());
          },
          config_.fetch.connect_timeout);
      return absl::OkStatus();
    }
    return StartPlayback();
  }

  void StartDashLive(absl::Duration utc_offset) {
    utc_offset_ = utc_offset;
    const absl::Time now = WallClockNow();
    absl::Status status = ExtendDashPresentation(now, utc_offset);
    if (status.ok()) {
      status = ConfigureDashStartPosition(now);
    }
    if (status.ok()) {
      status = StartFetcher();
    }
    if (!status.ok()) {
      Fail(status);
      return;
    }
    PublishDashPresentation();
    StartDashRefresher();
    ScheduleLiveTimelineTick();
  }

  void PublishDashPresentation() const {
    if (!closed_ && config_.on_dash_presentation &&
        config_.presentation->protocol == manifest::Protocol::kDash) {
      config_.on_dash_presentation(config_.presentation, config_.manifest_url);
    }
  }

  absl::Status ConfigureDashStartPosition(absl::Time now) {
    const std::optional<LiveTimeline> timeline = CurrentLiveTimeline();
    if (config_.dash_start_delay_ms < 0 && timeline.has_value()) {
      config_.initial_position = LivePosition(*timeline);
      return absl::OkStatus();
    }
    const auto start = manifest::DashLiveStartPosition(
        *config_.presentation, now, utc_offset_, config_.dash_start_delay_ms);
    if (!start.ok()) {
      return start.status();
    }
    config_.initial_position = *start;
    return absl::OkStatus();
  }

  absl::Status StartPlayback() {
    if (config_.presentation->protocol == manifest::Protocol::kHls) {
      ChooseStartupRendition();
    }
    absl::Status started = absl::OkStatus();
    if (!hls_live_timeline_) {
      started = StartFetcher();
    } else if (HlsTargets().empty()) {
      ConfigureHlsStartPosition();
      started = StartFetcher();
    } else {
      started = StartHlsRefresher();
    }
    if (!started.ok()) {
      Fail(started);
    }
    return started;
  }

  absl::Status StartHlsRefresher() {
    const std::weak_ptr<Impl> weak = weak_from_this();
    auto refresher = manifest::HlsMediaPlaylistRefresher::Create(
        {.presentation = config_.presentation,
         .targets = HlsTargets(),
         .transport = config_.transport,
         .runner = config_.runner,
         .strict = config_.settings.has_value() &&
                   config_.settings->Get(settings::kHlsParserStrict),
         .stale_playlist_failover =
             !config_.settings.has_value() ||
             config_.settings->Get(settings::kHlsLiveStalePlaylistFailover),
         .blocking_reload =
             !config_.settings.has_value() ||
             (config_.settings->Get(settings::kHlsLlBlockingReload) &&
              config_.settings->Get(settings::kHlsLlEnabled)),
         .delta_updates = !config_.settings.has_value() ||
                          config_.settings->Get(settings::kHlsLlDeltaUpdates),
         .use_rendition_reports =
             !config_.settings.has_value() ||
             config_.settings->Get(settings::kHlsLlUseRenditionReports),
         .blocking_reload_timeout_factor =
             config_.settings.has_value()
                 ? config_.settings->Get(
                       settings::kHlsLlBlockingReloadTimeoutFactor)
                 : 4.0,
         .include_credentials = config_.fetch.include_credentials,
         .connect_timeout = config_.fetch.connect_timeout,
         .cmcd = config_.fetch.cmcd.has_value()
                     ? std::make_optional(manifest::HlsRefreshCmcd{
                           .query = config_.fetch.cmcd->query,
                           .session_id = config_.fetch.cmcd->session_id,
                           .content_id = config_.fetch.cmcd->content_id})
                     : std::nullopt,
         .clock = config_.clock,
         .on_update =
             [weak](const manifest::HlsMediaPlaylistRefreshUpdate& update) {
               const std::shared_ptr<Impl> owner = weak.lock();
               if (owner == nullptr || owner->closed_) {
                 return;
               }
               owner->ApplyHlsRefresh(update);
             }});
    if (!refresher.ok()) {
      return refresher.status();
    }
    hls_refresher_ = std::move(*refresher);
    hls_refresher_->Start();
    return absl::OkStatus();
  }

  std::vector<manifest::HlsMediaPlaylistTarget> HlsTargets() const {
    std::vector<manifest::HlsMediaPlaylistTarget> targets;
    const auto add = [this, &targets](
                         const std::shared_ptr<const manifest::Track>& track,
                         bool video) {
      if (track == nullptr || track->IsMuxedAudio()) {
        return;
      }
      std::string uri;
      if (track->segments.Location().has_value()) {
        uri = track->segments.Location()->uri;
      } else if (track->segments.is_resolved() &&
                 config_.presentation->hls.has_value() &&
                 config_.presentation->hls->media_playlist_uri.has_value()) {
        uri = *config_.presentation->hls->media_playlist_uri;
      }
      if (uri.empty()) {
        return;
      }
      targets.push_back(
          {.track = track->id, .uri = std::move(uri), .video = video});
    };
    add(video_track_, true);
    add(audio_track_, false);
    return targets;
  }

  std::optional<LiveTimeline> CurrentLiveTimeline() const {
    if (config_.presentation->protocol == manifest::Protocol::kDash) {
      return DashLiveTimeline(*config_.presentation, WallClockNow(),
                              utc_offset_, config_.settings);
    }
    return HlsLiveTimeline(*config_.presentation, config_.settings);
  }

  [[nodiscard]] bool HlsLowLatency() const {
    if (config_.presentation->protocol != manifest::Protocol::kHls) {
      return false;
    }
    if (low_latency_presentation_ != config_.presentation) {
      const bool enabled = !config_.settings.has_value() ||
                           config_.settings->Get(settings::kHlsLlEnabled);
      low_latency_presentation_ = config_.presentation;
      low_latency_ =
          manifest::DecideHlsLowLatency(*config_.presentation, enabled)
              .low_latency;
    }
    return low_latency_;
  }

  [[nodiscard]] penumbra::MediaTime LiveWindowEnd() const {
    const std::optional<manifest::LiveInfo>& live = config_.presentation->live;
    return live.has_value() ? HlsLiveWindowEnd(*live, HlsLowLatency())
                            : penumbra::MediaTime::Unknown();
  }

  void LogHlsLowLatencyDecision() {
    if (config_.presentation->protocol != manifest::Protocol::kHls) {
      return;
    }
    const bool enabled = !config_.settings.has_value() ||
                         config_.settings->Get(settings::kHlsLlEnabled);
    const manifest::HlsLowLatencyDecision decision =
        manifest::DecideHlsLowLatency(*config_.presentation, enabled);
    if (decision.reason == logged_low_latency_reason_) {
      return;
    }
    logged_low_latency_reason_ = decision.reason;
    if (!decision.reason.empty()) {
      LUX_LOG(kManifest, kInfo)
          << "playing the low-latency HLS playlist at regular latency: "
          << decision.reason;
    }
  }

  void PublishLiveTimeline() {
    if (!opened_ || sink_ == nullptr) {
      return;
    }
    LogHlsLowLatencyDecision();
    const std::optional<LiveTimeline> timeline = CurrentLiveTimeline();
    if (timeline == published_live_) {
      return;
    }
    published_live_ = timeline;
    sink_->OnLiveTimelineChanged(timeline);
  }

  void PublishFinishedLiveRange() {
    if (!opened_ || sink_ == nullptr ||
        !config_.presentation->duration.is_finite()) {
      return;
    }
    const penumbra::MediaTime end = penumbra::MediaTime::FromMicroseconds(
        config_.presentation->duration.InMicroseconds());
    penumbra::MediaTime start = penumbra::MediaTime::Zero();
    if (!config_.presentation->periods.empty() &&
        config_.presentation->periods.front() != nullptr) {
      const manifest::Period& first = *config_.presentation->periods.front();
      start = std::max(start, first.start);
      for (const auto& set : first.switching_sets) {
        if (set == nullptr) {
          continue;
        }
        for (const auto& track : set->tracks) {
          if (track == nullptr || !track->segments.is_resolved() ||
              track->segments.Index() == nullptr ||
              track->segments.Index()->empty()) {
            continue;
          }
          start = std::max(start, track->segments.Index()->Start());
        }
      }
    }
    sink_->OnSeekableRangeChanged(
        SeekableRange{.start = std::min(start, end), .end = end});
  }

  void ExtendOpenDashSeries() {
    if (!opened_ || fetcher_ == nullptr || pending_seek_.has_value() ||
        performing_seek_depth_ != 0 || updating_presentation_ ||
        pending_presentation_.has_value()) {
      return;
    }
    auto extended = manifest::ExtendDashLiveIndexes(
        config_.presentation, WallClockNow(), utc_offset_);
    if (!extended.ok()) {
      Fail(extended.status());
      return;
    }
    if (*extended == config_.presentation) {
      return;
    }
    if (const absl::Status status =
            SubmitPresentationUpdate({.presentation = *std::move(extended),
                                      .manifest_url = config_.manifest_url});
        !status.ok()) {
      Fail(status);
    }
  }

  void ScheduleEarlyAvailabilityTick() {
    if (early_tick_armed_ || closed_ ||
        config_.presentation->protocol != manifest::Protocol::kDash ||
        config_.presentation->type != manifest::PresentationType::kDynamic) {
      return;
    }
    const std::optional<absl::Duration> next =
        manifest::NextDashEarlyAvailability(*config_.presentation,
                                            WallClockNow(), utc_offset_);
    if (!next.has_value()) {
      return;
    }
    early_tick_armed_ = config_.runner->PostDelayedTask(
        [weak = weak_from_this()] {
          if (const std::shared_ptr<Impl> owner = weak.lock();
              owner != nullptr) {
            owner->early_tick_armed_ = false;
            if (!owner->closed_) {
              owner->ExtendOpenDashSeries();
              if (!owner->closed_) {
                owner->PublishLiveTimeline();
                owner->ScheduleEarlyAvailabilityTick();
              }
            }
          }
        },
        *next + kEarlyAvailabilityMargin);
  }

  void ScheduleLiveTimelineTick() {
    ScheduleEarlyAvailabilityTick();
    if (live_tick_armed_ || closed_ ||
        config_.presentation->protocol != manifest::Protocol::kDash ||
        config_.presentation->type != manifest::PresentationType::kDynamic) {
      return;
    }
    absl::Duration delay = kDefaultLiveTimelineTick;
    if (const std::optional<LiveTimeline> timeline = CurrentLiveTimeline();
        timeline.has_value() &&
        timeline->edge_step > penumbra::TimeDelta::Zero()) {
      delay =
          std::max(kMinimumLiveTimelineTick,
                   absl::Microseconds(timeline->edge_step.InMicroseconds()));
    }
    live_tick_armed_ = config_.runner->PostDelayedTask(
        [weak = weak_from_this()] {
          if (const std::shared_ptr<Impl> owner = weak.lock();
              owner != nullptr) {
            owner->live_tick_armed_ = false;
            if (!owner->closed_) {
              owner->ExtendOpenDashSeries();
              if (!owner->closed_) {
                owner->PublishLiveTimeline();
                owner->ScheduleLiveTimelineTick();
              }
            }
          }
        },
        delay);
  }

  manifest::DashUtcSource SelectedClockSource() const {
    if (!config_.settings.has_value()) {
      return manifest::DashUtcSource::kAuto;
    }
    switch (config_.settings->Get(settings::kLiveClockSyncSource)) {
      case settings::LiveClockSyncSource::kAuto:
        return manifest::DashUtcSource::kAuto;
      case settings::LiveClockSyncSource::kManifest:
        return manifest::DashUtcSource::kManifest;
      case settings::LiveClockSyncSource::kHttpDate:
        return manifest::DashUtcSource::kHttpDate;
      case settings::LiveClockSyncSource::kDevice:
        return manifest::DashUtcSource::kDevice;
    }
    return manifest::DashUtcSource::kAuto;
  }

  void RefreshHlsSelection() {
    if (hls_refresher_ != nullptr && config_.presentation != nullptr) {
      hls_refresher_->UpdateSelection(config_.presentation, HlsTargets());
    }
  }

  void ConfigureHlsStartPosition() {
    if (config_.presentation->protocol != manifest::Protocol::kHls ||
        config_.presentation->type != manifest::PresentationType::kDynamic ||
        !config_.presentation->live.has_value()) {
      return;
    }
    if (config_.initial_position == penumbra::MediaTime::Zero()) {
      const std::int64_t start_offset_ms =
          config_.settings.has_value()
              ? config_.settings->Get(settings::kHlsLiveStartOffsetMs)
              : -1;
      const bool start_named =
          start_offset_ms >= 0 ||
          (config_.presentation->hls.has_value() &&
           config_.presentation->hls->start_offset.has_value());
      const std::optional<LiveTimeline> timeline = CurrentLiveTimeline();
      if (!start_named && timeline.has_value()) {
        config_.initial_position = LivePosition(*timeline);
      } else if (const auto start = manifest::HlsLiveStartPosition(
                     *config_.presentation, start_offset_ms);
                 start.ok()) {
        config_.initial_position = *start;
      }
    }
    if (config_.presentation->live->window_start.is_finite() &&
        config_.presentation->live->window_end.is_finite() &&
        config_.presentation->live->window_end >=
            config_.presentation->live->window_start) {
      config_.initial_position =
          std::clamp(config_.initial_position,
                     config_.presentation->live->window_start, LiveWindowEnd());
    }
  }

  void ApplyHlsRefresh(const manifest::HlsMediaPlaylistRefreshUpdate& update) {
    if (closed_) {
      return;
    }
    if (!update.status.ok()) {
      HandleHlsRefreshFailure(update);
      return;
    }
    if (update.presentation == nullptr) {
      return;
    }
    hls_playlist_recovery_.erase(update.playlist_uri);
    for (const auto& target : update.targets) {
      HlsFailedPathways(target.video).clear();
    }
    const absl::Status status = ApplyHlsPresentation(update.presentation);
    if (!status.ok()) {
      Fail(status);
      return;
    }
    const auto& playlist = *update.presentation;
    const bool on_demand = playlist.type == manifest::PresentationType::kStatic;
    if (config_.on_hls_initial_playlist && !closed_ &&
        AreHlsTargetsResolved() && (on_demand || playlist.live.has_value())) {
      auto initial_playlist =
          std::exchange(config_.on_hls_initial_playlist, nullptr);
      initial_playlist(
          !on_demand,
          [weak = weak_from_this()](
              const std::string& uri) -> std::optional<std::string> {
            const auto owner = weak.lock();
            if (owner == nullptr || owner->hls_refresher_ == nullptr) {
              return std::nullopt;
            }
            return owner->hls_refresher_->TakeRenditionReportRequest(uri);
          });
    }
    static_cast<void>(ApplyHlsFailover(update.stale_targets));
    RefreshHlsSelection();
  }

  void HandleHlsRefreshFailure(
      const manifest::HlsMediaPlaylistRefreshUpdate& update) {
    if (IsInvalidManifestStatus(update.status)) {
      FailHlsRefresh(update.status);
      return;
    }
    if (hls_failed_) {
      return;
    }
    for (const auto& target : update.targets) {
      HlsFailedPathways(target.video).insert(update.playlist_uri);
    }
    if (ApplyHlsFailover(update.targets)) {
      const auto selected = HlsTargets();
      const bool still_selected =
          std::ranges::any_of(update.targets, [&selected](const auto& target) {
            return std::ranges::find(selected, target) != selected.end();
          });
      if (!still_selected) {
        const bool revisited =
            std::ranges::any_of(selected, [this, &update](const auto& target) {
              const bool affected = std::ranges::any_of(
                  update.targets, [&target](const auto& failed) {
                    return failed.video == target.video;
                  });
              return affected &&
                     HlsFailedPathways(target.video).contains(target.uri);
            });
        if (revisited) {
          const base::UrlRedactor redactor;
          FailHlsRefresh(fetch::MakeManifestLoadError(
              redactor, update.playlist_uri, update.status, update.http_status,
              0));
          return;
        }
        hls_playlist_recovery_.erase(update.playlist_uri);
        RefreshHlsSelection();
        return;
      }
    }
    auto& recovery = hls_playlist_recovery_[update.playlist_uri];
    if (recovery == nullptr) {
      auto jitter = config_.jitter;
      if (jitter == nullptr) {
        jitter = std::make_shared<fetch::SeededJitter>(std::random_device{}());
      }
      recovery = std::make_unique<fetch::ManifestLoadRecovery>(
          config_.recovery.backoff, std::move(jitter),
          std::make_shared<base::UrlRedactor>());
    }
    const fetch::ManifestRetryDecision decision = recovery->OnFailure(
        update.playlist_uri, update.status, update.http_status,
        fetch::ParseRetryAfter(update.response_headers));
    if (!decision.retry) {
      FailHlsRefresh(decision.error);
      return;
    }
    if (hls_refresher_ != nullptr) {
      hls_refresher_->DeferRetry(update.playlist_uri, decision.delay);
    }
  }

  void FailHlsRefresh(const absl::Status& status) {
    hls_failed_ = true;
    Fail(status);
    if (hls_refresher_ != nullptr) {
      hls_refresher_->Stop();
      hls_refresher_.reset();
    }
  }

  std::set<std::string>& HlsFailedPathways(bool video) {
    return video ? hls_failed_video_pathways_ : hls_failed_audio_pathways_;
  }

  bool ApplyHlsFailover(
      const std::vector<manifest::HlsMediaPlaylistTarget>& targets) {
    if (recovery_ == nullptr) {
      return false;
    }
    bool switched = false;
    for (const manifest::HlsMediaPlaylistTarget& target : targets) {
      switched |= recovery_->OnPlaylistFailover(
          target.video ? fetch::StreamKind::kVideo : fetch::StreamKind::kAudio);
    }
    return switched;
  }

  absl::Status ApplyHlsPresentation(
      std::shared_ptr<const manifest::Presentation> presentation) {
    if (fetcher_ != nullptr) {
      return UpdatePresentation(std::move(presentation));
    }
    config_.presentation = manifest::JoinHlsMediaPeriods(presentation);
    if (video_track_ != nullptr) {
      video_track_ = FindManifestTrack(*config_.presentation, video_track_->id);
      automatic_video_track_ = video_track_;
    }
    if (audio_track_ != nullptr) {
      audio_track_ = FindManifestTrack(*config_.presentation, audio_track_->id);
    }
    if (!AreHlsTargetsResolved()) {
      return absl::OkStatus();
    }
    ConfigureHlsStartPosition();
    return StartFetcher();
  }

  bool AreHlsTargetsResolved() const {
    return std::ranges::all_of(
        HlsTargets(), [this](const manifest::HlsMediaPlaylistTarget& target) {
          const std::shared_ptr<const manifest::Track> track =
              target.video ? video_track_ : audio_track_;
          return track != nullptr && track->segments.is_resolved();
        });
  }

  absl::Time WallClockNow() const {
    return config_.wall_clock == nullptr ? absl::Now() : config_.wall_clock();
  }

  absl::Status ExtendDashPresentation(absl::Time now,
                                      absl::Duration utc_offset) {
    auto extended =
        manifest::ExtendDashLiveIndexes(config_.presentation, now, utc_offset);
    if (!extended.ok()) {
      return extended.status();
    }
    if (*extended == config_.presentation) {
      return absl::OkStatus();
    }
    auto video = FindUpdatedTrack(**extended, video_track_);
    if (!video.ok()) {
      return video.status();
    }
    auto audio = FindUpdatedTrack(**extended, audio_track_);
    if (!audio.ok()) {
      return audio.status();
    }
    auto automatic = FindUpdatedTrack(**extended, automatic_video_track_);
    if (!automatic.ok()) {
      return automatic.status();
    }
    dash_refresh_base_ = config_.presentation;
    config_.presentation = *std::move(extended);
    video_track_ = *std::move(video);
    audio_track_ = *std::move(audio);
    automatic_video_track_ = *std::move(automatic);
    return absl::OkStatus();
  }

  const manifest::Period* InitialDashPeriod(
      penumbra::MediaTime& fetch_position) {
    if (!dash_at_end_) {
      return config_.presentation->FindPeriod(config_.initial_position);
    }
    for (const auto& period :
         config_.presentation->periods | std::views::reverse) {
      if (TrackForPeriod(*period, video_track_, penumbra::StreamType::kVideo) !=
              nullptr ||
          TrackForPeriod(*period, audio_track_, penumbra::StreamType::kAudio) !=
              nullptr) {
        fetch_position = period->start;
        active_position_ = fetch_position;
        return period.get();
      }
    }
    return config_.presentation->FindPeriod(config_.initial_position);
  }

  absl::Status SelectInitialDashPeriod(penumbra::MediaTime& fetch_position) {
    const manifest::Period* period = InitialDashPeriod(fetch_position);
    if (period == nullptr) {
      video_track_.reset();
      audio_track_.reset();
      automatic_video_track_.reset();
      return absl::InvalidArgumentError("initial DASH position has no period");
    }
    video_track_ =
        TrackForPeriod(*period, video_track_, penumbra::StreamType::kVideo);
    RememberAudioPreference(audio_track_);
    audio_track_ =
        TrackForPeriod(*period, audio_track_, penumbra::StreamType::kAudio);
    if (!audio_set_id_.has_value()) {
      RememberAudioPreference(audio_track_);
    }
    automatic_video_track_ = video_track_;
    ChooseStartupRendition();
    recovery_provider_->SetActivePeriods(period);
    if (video_track_ == nullptr && audio_track_ == nullptr) {
      return absl::InvalidArgumentError(
          "initial DASH period has no audio or video");
    }
    return absl::OkStatus();
  }

  absl::Status StartFetcher() {
    penumbra::MediaTime fetch_position = config_.initial_position;
    dash_at_end_ = IsDashEnd(fetch_position);
    active_position_ = config_.initial_position;
    resync_target_ = config_.initial_position;
    recovery_provider_ = std::make_shared<PresentationRecovery>(
        config_.presentation, config_.manifest_url);
    if (config_.presentation->protocol == manifest::Protocol::kDash) {
      auto status = SelectInitialDashPeriod(fetch_position);
      if (!status.ok()) {
        return status;
      }
    }
    fixed_policy_->Reset(fetch_position);
    if (config_.fetch.cmcd.has_value()) {
      config_.fetch.cmcd->playback_state =
          [weak = weak_from_this()](fetch::StreamKind kind) {
            const std::shared_ptr<Impl> owner = weak.lock();
            return owner == nullptr ? fetch::CmcdPlaybackState{}
                                    : owner->CmcdState(kind);
          };
    }
    if (dash_at_end_) {
      video_queue_.ended = video_track_ != nullptr;
      audio_queue_.ended = audio_track_ != nullptr;
    }
    fetch::RecoveryDependencies recovery_dependencies;
    recovery_dependencies.downstream = shared_from_this();
    recovery_dependencies.runner = config_.runner;
    recovery_dependencies.clock =
        config_.clock == nullptr ? &base::GetDefaultTickClock() : config_.clock;
    recovery_dependencies.redactor = std::make_shared<base::UrlRedactor>();
    recovery_dependencies.jitter =
        config_.jitter == nullptr
            ? std::static_pointer_cast<fetch::JitterSource>(
                  std::make_shared<fetch::SeededJitter>(std::random_device{}()))
            : config_.jitter;
    recovery_dependencies.redundancy = recovery_provider_;
    recovery_dependencies.renditions = recovery_provider_;
    auto recovery = fetch::RecoveryLadder::Create(
        std::move(recovery_dependencies), config_.recovery);
    if (!recovery.ok()) {
      return recovery.status();
    }
    recovery_ = std::move(*recovery);
    fetch::FetcherDependencies dependencies;
    dependencies.transport = config_.transport;
    dependencies.crypto = config_.crypto;
    dependencies.runner = config_.runner;
    dependencies.sink = recovery_;
    dependencies.policy = policy_;
    dependencies.timing = shared_from_this();
    dependencies.resolver = config_.index_resolver;
    dependencies.clock =
        config_.clock == nullptr ? &base::GetDefaultTickClock() : config_.clock;
    if (dependencies.resolver == nullptr) {
      if (config_.presentation->protocol == manifest::Protocol::kDash) {
        dependencies.resolver = CreateDashIndexResolver();
      } else if (config_.presentation->type !=
                 manifest::PresentationType::kDynamic) {
        dependencies.resolver = CreateHlsIndexResolver();
      }
    }
    auto created =
        fetch::SegmentFetcher::Create(std::move(dependencies), config_.fetch);
    if (!created.ok()) {
      return created.status();
    }
    fetcher_ = std::move(*created);
    fetch_generation_floor_.fill(fetcher_->Seek(fetch_position));
    recovery_target_ = std::make_unique<AdaptiveRecoveryTarget>(
        fetcher_.get(),
        [this](fetch::StreamKind kind, const fetch::StreamSelection& selection,
               fetch::SwitchMode mode) {
          return InstallSelection(kind, selection, mode);
        });
    recovery_->SetTarget(recovery_target_.get());
    if (auto status = StartSteering(); !status.ok()) {
      return status;
    }
    return SelectInitialStreams();
  }

  absl::Status InstallSelection(fetch::StreamKind kind,
                                const fetch::StreamSelection& selection,
                                fetch::SwitchMode mode) {
    const bool video = kind == fetch::StreamKind::kVideo;
    if (const absl::Status plays = CheckOutputMode(kind, selection.track);
        !plays.ok()) {
      return plays;
    }
    auto audio = audio_track_;
    if (video && audio != nullptr && audio->IsMuxedAudio()) {
      audio = AudioForVideo(*config_.presentation, *selection.track, audio);
      if (audio == nullptr) {
        return absl::InvalidArgumentError("video has no matching muxed audio");
      }
    }
    const auto epoch = seek_epoch_;
    const auto fetcher = fetcher_;
    const auto hold = fetcher->HoldScheduling();
    const auto status = fetcher->SelectTrack(kind, selection, mode);
    if (status.ok() && !closed_ && epoch == seek_epoch_) {
      const bool group_changed =
          video && video_track_ != nullptr &&
          HlsAudioGroup(*video_track_) != HlsAudioGroup(*selection.track);
      if (video) {
        video_track_ = selection.track;
        audio_track_ = std::move(audio);
      } else {
        audio_track_ = selection.track;
      }
      RefreshHlsSelection();
      if (group_changed) {
        retain_muxed_audio_ = HasSelectableMuxedAudio();
        PublishTrackList();
      }
      if (!closed_ && epoch == seek_epoch_) {
        fetcher->Retry(kind);
      }
    }
    return status;
  }

  absl::Status StartSteering() {
    if (!config_.recovery.content_steering_enabled ||
        !config_.presentation->hls.has_value() ||
        !config_.presentation->hls->content_steering.has_value()) {
      return absl::OkStatus();
    }
    const manifest::HlsContentSteering& steering =
        *config_.presentation->hls->content_steering;
    fetch::SteeringClientDependencies dependencies;
    dependencies.transport = config_.transport;
    dependencies.runner = config_.runner;
    dependencies.parser = std::make_shared<fetch::JsonSteeringParser>();
    dependencies.listener = recovery_;
    fetch::SteeringClientConfig config;
    config.uri = steering.server_uri;
    config.pathway_id = steering.pathway_id.value_or("");
    config.connect_timeout = config_.fetch.connect_timeout;
    auto client = fetch::SteeringClient::Create(std::move(dependencies),
                                                std::move(config));
    if (!client.ok()) {
      return client.status();
    }
    steering_client_ = std::move(*client);
    steering_client_->Start();
    return absl::OkStatus();
  }

  absl::Status SelectInitialStreams() {
    if (video_track_ != nullptr) {
      absl::Status status = Select(fetch::StreamKind::kVideo, video_track_);
      if (!status.ok()) {
        return status;
      }
      if (closed_) {
        return absl::CancelledError("adaptive source closed during start");
      }
    }
    if (audio_track_ != nullptr && !audio_track_->IsMuxedAudio()) {
      absl::Status status = Select(fetch::StreamKind::kAudio, audio_track_);
      if (!status.ok()) {
        return status;
      }
      if (closed_) {
        return absl::CancelledError("adaptive source closed during start");
      }
    }
    if (video_track_ == nullptr && audio_track_ == nullptr) {
      const absl::Status status =
          absl::InvalidArgumentError("presentation has no audio or video");
      return status;
    }
    return absl::OkStatus();
  }

  absl::Status UpdatePresentation(
      std::shared_ptr<const manifest::Presentation> presentation) {
    return SubmitPresentationUpdate({.presentation = std::move(presentation),
                                     .manifest_url = config_.manifest_url});
  }

  absl::Status SubmitPresentationUpdate(PresentationUpdate update) {
    update.presentation = manifest::JoinHlsMediaPeriods(update.presentation);
    const auto& presentation = update.presentation;
    if (closed_ || fetcher_ == nullptr || presentation == nullptr) {
      return absl::FailedPreconditionError(
          "adaptive source is not open for presentation updates");
    }
    if (presentation->protocol != config_.presentation->protocol) {
      return absl::InvalidArgumentError(
          "presentation update changed the protocol");
    }
    if (pending_seek_.has_value() || performing_seek_depth_ != 0 ||
        updating_presentation_ || pending_presentation_.has_value()) {
      return QueuePresentationUpdate(std::move(update));
    }
    updating_presentation_ = true;
    const auto keep_alive = shared_from_this();
    absl::Status status = ApplyPresentationUpdate(update);
    updating_presentation_ = false;
    if (status.code() == absl::StatusCode::kAborted) {
      if (pending_presentation_.has_value()) {
        return absl::OkStatus();
      }
      return QueuePresentationUpdate(std::move(update));
    }
    return status;
  }

  absl::Status QueuePresentationUpdate(PresentationUpdate update) {
    pending_presentation_ = std::move(update);
    if (presentation_update_posted_) {
      return absl::OkStatus();
    }
    const std::weak_ptr<Impl> weak = weak_from_this();
    presentation_update_posted_ = config_.runner->PostTask([weak] {
      const auto self = weak.lock();
      if (self == nullptr || self->closed_) {
        return;
      }
      self->presentation_update_posted_ = false;
      auto update = std::exchange(self->pending_presentation_, std::nullopt);
      if (!update.has_value()) {
        return;
      }
      const absl::Status status =
          self->SubmitPresentationUpdate(std::move(*update));
      if (!status.ok()) {
        self->Fail(status);
      }
    });
    if (!presentation_update_posted_) {
      pending_presentation_.reset();
      return absl::UnavailableError("could not defer presentation update");
    }
    return absl::OkStatus();
  }

  absl::Status ApplyPresentationUpdate(const PresentationUpdate& update) {
    const auto& presentation = update.presentation;
    const auto keep_alive = shared_from_this();
    const auto fetcher = fetcher_;
    const uint64_t epoch = seek_epoch_;
    std::array<bool, fetch::kStreamKindCount> orphaned = {false, false};
    const auto updated_video = FindUpdatedStreamTrack(
        *presentation, fetch::StreamKind::kVideo, orphaned);
    if (!updated_video.ok()) {
      return updated_video.status();
    }
    const auto updated_audio = FindUpdatedStreamTrack(
        *presentation, fetch::StreamKind::kAudio, orphaned);
    if (!updated_audio.ok()) {
      return updated_audio.status();
    }
    std::shared_ptr<const manifest::Track> updated_automatic_video =
        *updated_video;
    if (manual_video_selection_ && automatic_video_track_ != nullptr) {
      const auto updated =
          FindUpdatedTrack(*presentation, automatic_video_track_);
      if (!updated.ok() &&
          updated.status().code() != absl::StatusCode::kNotFound) {
        return updated.status();
      }
      if (updated.ok() &&
          SameSwitchingSet(*presentation, *updated_video, *updated)) {
        updated_automatic_video = *updated;
      }
    }
    ++applying_update_;
    absl::Status status =
        orphaned.at(0) ? absl::OkStatus()
                       : UpdateSelectedTrack(update, fetch::StreamKind::kVideo,
                                             *updated_video, epoch);
    if (status.ok() && !orphaned.at(1)) {
      status = UpdateSelectedTrack(update, fetch::StreamKind::kAudio,
                                   *updated_audio, epoch);
    }
    --applying_update_;
    if (!status.ok()) {
      return status;
    }
    video_track_ = *updated_video;
    audio_track_ = *updated_audio;
    automatic_video_track_ = std::move(updated_automatic_video);
    CommitPresentationUpdate(update);
    return absl::OkStatus();
  }

  std::optional<manifest::PeriodId> OwningPeriodId(
      const std::shared_ptr<const manifest::Track>& track) const {
    for (const auto& period : config_.presentation->periods) {
      for (const auto& set : period->switching_sets) {
        if (std::ranges::find(set->tracks, track) != set->tracks.end()) {
          return period->id;
        }
      }
    }
    return std::nullopt;
  }

  absl::StatusOr<std::shared_ptr<const manifest::Track>> FindUpdatedStreamTrack(
      const manifest::Presentation& presentation, fetch::StreamKind kind,
      std::array<bool, fetch::kStreamKindCount>& orphaned) {
    const auto slot = static_cast<size_t>(kind);
    const std::shared_ptr<const manifest::Track>& current =
        kind == fetch::StreamKind::kVideo ? video_track_ : audio_track_;
    auto updated = FindUpdatedTrack(presentation, current);
    if (updated.ok() || !awaiting_period_.at(slot) ||
        updated.status().code() != absl::StatusCode::kNotFound) {
      return updated;
    }
    const PeriodBounds bounds =
        TrackPeriodBounds(*config_.presentation, current, std::nullopt);
    if (!bounds.end.has_value()) {
      return updated;
    }
    orphan_period_end_.at(slot) = bounds.end;
    orphaned.at(slot) = true;
    return current;
  }

  absl::StatusOr<std::shared_ptr<const manifest::Track>> FindUpdatedTrack(
      const manifest::Presentation& presentation,
      const std::shared_ptr<const manifest::Track>& track) const {
    if (track == nullptr) {
      return std::shared_ptr<const manifest::Track>{};
    }
    std::optional<manifest::PeriodId> period_id;
    if (config_.presentation->protocol == manifest::Protocol::kDash) {
      period_id = OwningPeriodId(track);
      if (!period_id.has_value()) {
        return absl::NotFoundError("selected DASH track has no owning period");
      }
    }
    auto updated = FindManifestTrack(presentation, track->id, period_id);
    if (updated == nullptr) {
      return absl::NotFoundError(
          "refreshed presentation no longer contains a selected track");
    }
    return updated;
  }

  absl::Status UpdateSelectedTrack(
      const PresentationUpdate& update, fetch::StreamKind kind,
      const std::shared_ptr<const manifest::Track>& updated, uint64_t epoch) {
    if (updated == nullptr || updated->IsMuxedAudio()) {
      return absl::OkStatus();
    }
    const auto& current =
        kind == fetch::StreamKind::kVideo ? video_track_ : audio_track_;
    if (!CachedIndexMatches(kind, current, *updated, update.manifest_url)) {
      resolved_indexes_.at(static_cast<size_t>(kind)).reset();
    }
    const PeriodBounds bounds = BoundsOf(*update.presentation, updated);
    awaiting_period_.at(static_cast<size_t>(kind)) = false;
    absl::Status status = fetcher_->UpdateTrack(
        kind, updated,
        update.presentation->type == manifest::PresentationType::kDynamic,
        StreamBaseUrl(kind, *updated, update.manifest_url), bounds.end,
        bounds.closed);
    if (closed_) {
      return absl::CancelledError("adaptive source closed during update");
    }
    if (seek_epoch_ != epoch) {
      return absl::AbortedError("presentation update superseded by seek");
    }
    if (status.ok() && recovery_ != nullptr) {
      recovery_->OnTrackUpdated(
          kind, updated,
          update.presentation->type == manifest::PresentationType::kDynamic,
          bounds.end, bounds.closed);
    }
    return status;
  }

  void CommitPresentationUpdate(const PresentationUpdate& update) {
    const bool ended_live =
        config_.presentation->type == manifest::PresentationType::kDynamic &&
        update.presentation->type == manifest::PresentationType::kStatic;
    config_.presentation = update.presentation;
    config_.manifest_url = update.manifest_url;
    if (recovery_provider_ != nullptr) {
      recovery_provider_->SetPresentation(config_.presentation,
                                          config_.manifest_url);
      if (config_.presentation->protocol == manifest::Protocol::kDash) {
        RefreshRecoveryPeriods();
        if (recovery_ != nullptr) {
          recovery_->OnSourcesChanged();
        }
      }
    }
    if (video_track_ != nullptr) {
      PublishSuccessor(fetch::StreamKind::kVideo, video_track_);
    }
    if (audio_track_ != nullptr) {
      PublishSuccessor(fetch::StreamKind::kAudio, audio_track_);
    }
    if (ended_live && sink_ != nullptr &&
        config_.presentation->duration.is_finite()) {
      sink_->OnDurationChanged(penumbra::MediaTime::FromMicroseconds(
          config_.presentation->duration.InMicroseconds()));
    }
    if (ended_live) {
      PublishFinishedLiveRange();
    }
    PublishLiveTimeline();
    RefreshHlsSelection();
    ResumeAwaitingPeriods();
    PublishDashPresentation();
  }

  [[nodiscard]] bool LowLatencyEnabled() const {
    return !config_.settings.has_value() ||
           config_.settings->Get(settings::kDashLlEnabled);
  }

  void StartDashRefresher() {
    if (closed_ ||
        config_.presentation->type != manifest::PresentationType::kDynamic ||
        config_.presentation->protocol != manifest::Protocol::kDash) {
      return;
    }
    const std::weak_ptr<Impl> weak = weak_from_this();
    auto refresher = manifest::DashMpdRefresher::Create(
        {.presentation = dash_refresh_base_ != nullptr ? dash_refresh_base_
                                                       : config_.presentation,
         .manifest_url = config_.manifest_url,
         .transport = config_.transport,
         .runner = config_.runner,
         .max_mpd_bytes = config_.max_mpd_bytes,
         .low_latency = LowLatencyEnabled(),
         .connect_timeout = config_.fetch.connect_timeout,
         .cmcd = config_.fetch.cmcd.has_value()
                     ? std::make_optional(manifest::DashRefreshCmcd{
                           .query = config_.fetch.cmcd->query,
                           .session_id = config_.fetch.cmcd->session_id,
                           .content_id = config_.fetch.cmcd->content_id})
                     : std::nullopt,
         .on_update =
             [weak](absl::StatusOr<manifest::DashMpdRefreshUpdate> update) {
               const std::shared_ptr<Impl> owner = weak.lock();
               if (owner == nullptr || owner->closed_) {
                 return;
               }
               if (!update.ok()) {
                 if (manifest::IsDashRefreshCmcdError(update.status())) {
                   owner->Fail(update.status());
                 }
                 return;
               }
               owner->ApplyDashRefresh(std::move(*update));
             }});
    if (!refresher.ok()) {
      Fail(refresher.status());
      return;
    }
    dash_refresher_ = std::move(*refresher);
    dash_refresher_->Start();
  }

  void ApplyDashRefresh(manifest::DashMpdRefreshUpdate update) {
    const bool is_dynamic =
        update.presentation->type == manifest::PresentationType::kDynamic;
    const std::shared_ptr<const manifest::Presentation> presentation =
        update.presentation;
    const std::string manifest_url = update.manifest_url;
    auto apply = [weak = weak_from_this(), update = std::move(update),
                  is_dynamic](absl::StatusOr<absl::Duration> offset) mutable {
      const std::shared_ptr<Impl> owner = weak.lock();
      if (owner == nullptr || owner->closed_) {
        return;
      }
      if (is_dynamic) {
        owner->utc_offset_ = offset.ok() ? *offset : absl::ZeroDuration();
        auto extended = manifest::ExtendDashLiveIndexes(
            update.presentation, owner->WallClockNow(), owner->utc_offset_);
        if (!extended.ok()) {
          owner->Fail(extended.status());
          return;
        }
        update.presentation = *std::move(extended);
      }
      const absl::Status status = owner->SubmitPresentationUpdate(
          {.presentation = std::move(update.presentation),
           .manifest_url = std::move(update.manifest_url)});
      if (!status.ok()) {
        owner->Fail(status);
        return;
      }
    };
    if (!is_dynamic) {
      apply(absl::ZeroDuration());
      return;
    }
    const std::function<absl::Time()> wall_clock =
        config_.wall_clock == nullptr
            ? std::function<absl::Time()>([] { return absl::Now(); })
            : config_.wall_clock;
    manifest::ResolveDashUtcOffset(
        *presentation, config_.transport, config_.runner, wall_clock,
        config_.dash_default_utc_timing_url, SelectedClockSource(),
        manifest_url, std::move(apply), config_.fetch.connect_timeout);
  }

  void Request(penumbra::SeekTicket ticket, uint32_t track_id,
               size_t max_samples) {
    if (closed_ || sink_ == nullptr || fetcher_ == nullptr || ticket == 0) {
      return;
    }
    if (!ticket_.has_value()) {
      ticket_ = ticket;
    }
    if (ticket != ticket_) {
      return;
    }
    if (pending_seek_.has_value()) {
      pending_grants_.at(track_id == kAudioPipelineTrack ? 1 : 0) = max_samples;
      return;
    }
    const auto keep_alive = shared_from_this();
    const auto fetcher = fetcher_;
    Queue& queue = QueueFor(track_id);
    queue.ticket = ticket;
    queue.grant = max_samples;
    Deliver(track_id, queue);
    if (closed_ || ticket != ticket_) {
      return;
    }
    ObservePlayhead();
    fetcher_->OnBufferChanged();
    SchedulePlayheadPoll();
  }

  [[nodiscard]] bool AwaitingMedia(fetch::StreamKind kind) const {
    const Queue& queue =
        kind == fetch::StreamKind::kAudio ? audio_queue_ : video_queue_;
    return queue.grant > 0 && queue.samples.empty() && !queue.ended &&
           fetcher_->State(kind) != fetch::LoaderState::kError;
  }

  void SchedulePlayheadPoll() {
    if (playhead_poll_armed_ || closed_ || fetcher_ == nullptr ||
        pending_seek_.has_value() ||
        !(AwaitingMedia(fetch::StreamKind::kVideo) ||
          AwaitingMedia(fetch::StreamKind::kAudio))) {
      return;
    }
    playhead_poll_armed_ = config_.runner->PostDelayedTask(
        [weak = weak_from_this()] {
          if (const std::shared_ptr<Impl> owner = weak.lock();
              owner != nullptr) {
            owner->PollPlayhead();
          }
        },
        kPlayheadPollInterval);
  }

  void PollPlayhead() {
    playhead_poll_armed_ = false;
    if (closed_ || fetcher_ == nullptr || pending_seek_.has_value()) {
      return;
    }
    ObservePlayhead();
    fetcher_->OnBufferChanged();
    SchedulePlayheadPoll();
  }

  std::optional<penumbra::MediaTime> ObservePlayhead() {
    if (sink_ != nullptr && ticket_.has_value()) {
      const auto reported = sink_->PlaybackPosition(*ticket_);
      if (reported.has_value() && reported->is_finite()) {
        reported_position_ = *reported;
        fixed_policy_->SetPosition(*reported);
        PruneMuxedAudio(*reported);
      }
    }
    return reported_position_;
  }

  static std::optional<std::int64_t> CmsdCapBps(
      const fetch::ResponseHints& hints) {
    std::optional<std::int64_t> kbps = hints.cmsd_max_bitrate_kbps;
    if (hints.cmsd_estimated_throughput_kbps.has_value() &&
        (!kbps.has_value() || *hints.cmsd_estimated_throughput_kbps < *kbps)) {
      kbps = hints.cmsd_estimated_throughput_kbps;
    }
    if (!kbps.has_value() || *kbps <= 0 || *kbps > source::kCmcdMaxInteger) {
      return std::nullopt;
    }
    return *kbps * 1000;
  }

  void ApplyCmsdCap(abr::AbrSnapshot& snapshot) const {
    if (!cmsd_cap_bps_.has_value()) {
      return;
    }
    std::int64_t lowest = 0;
    for (const abr::Rendition& candidate : snapshot.candidates) {
      if (candidate.bitrate_bps > 0 &&
          (lowest == 0 || candidate.bitrate_bps < lowest)) {
        lowest = candidate.bitrate_bps;
      }
    }
    snapshot.filter_policy.cmsd_max_bitrate_bps =
        std::max(*cmsd_cap_bps_, lowest);
  }

  static std::optional<std::int64_t> CmcdKbps(std::int64_t bits_per_second) {
    constexpr std::int64_t kRoundingHalf = 500;
    if (bits_per_second < 0 ||
        bits_per_second >
            std::numeric_limits<std::int64_t>::max() - kRoundingHalf) {
      return std::nullopt;
    }
    return (bits_per_second + kRoundingHalf) / 1000;
  }

  std::optional<std::int64_t> CmcdTopBitrateKbps(fetch::StreamKind kind) const {
    const auto& track =
        kind == fetch::StreamKind::kVideo ? video_track_ : audio_track_;
    if (track == nullptr) {
      return std::nullopt;
    }
    const manifest::SwitchingSet* set = ActiveSwitchingSet(*track);
    std::optional<std::int64_t> top = track->bandwidth_bps;
    if (set != nullptr) {
      for (const auto& candidate : set->tracks) {
        if (candidate != nullptr && candidate->bandwidth_bps.has_value() &&
            (!top.has_value() || *candidate->bandwidth_bps > *top)) {
          top = candidate->bandwidth_bps;
        }
      }
    }
    return top.has_value() ? CmcdKbps(*top) : std::nullopt;
  }

  static std::int64_t ContiguousBufferMs(const Queue& queue,
                                         penumbra::MediaTime position) {
    if (!position.is_finite()) {
      return 0;
    }
    const auto range = std::ranges::upper_bound(queue.buffered, position, {},
                                                &BufferedRange::end);
    if (range == queue.buffered.end() ||
        range->start - kBufferedGapTolerance > position) {
      return 0;
    }
    return (range->end - position).InMicroseconds() / 1000;
  }

  void AddCmcdRate(fetch::CmcdPlaybackState& state,
                   penumbra::SeekTicket ticket) const {
    constexpr double kMilliPerUnit = 1000.0;
    constexpr double kMaxRate = 1000000.0;
    const std::optional<double> rate = sink_->PlaybackRate(ticket);
    if (!rate.has_value() || !std::isfinite(*rate) || *rate < 0.0 ||
        *rate > kMaxRate) {
      return;
    }
    const auto milli =
        static_cast<std::int64_t>(std::llround(*rate * kMilliPerUnit));
    if (milli != static_cast<std::int64_t>(kMilliPerUnit)) {
      state.playback_rate_milli = milli;
    }
    if (milli > 0 && state.buffer_length_ms.has_value()) {
      state.deadline_ms = *state.buffer_length_ms *
                          static_cast<std::int64_t>(kMilliPerUnit) / milli;
    }
  }

  fetch::CmcdPlaybackState CmcdState(fetch::StreamKind kind) {
    fetch::CmcdPlaybackState state;
    const penumbra::MediaTime position =
        ObservePlayhead().value_or(active_position_);
    state.buffer_length_ms = ContiguousBufferMs(QueueFor(kind), position);
    if (sink_ != nullptr && ticket_.has_value()) {
      AddCmcdRate(state, *ticket_);
      state.buffer_starvation = sink_->TakeBufferStarvation(*ticket_);
    }
    if (!cmcd_startup_complete_) {
      const Queue& primary = video_track_ != nullptr
                                 ? QueueFor(fetch::StreamKind::kVideo)
                                 : audio_queue_;
      cmcd_startup_complete_ = ContiguousBufferMs(primary, position) >=
                               config_.buffer.start_threshold_ms;
    }
    state.startup = !cmcd_startup_complete_;
    if (const auto estimate = bandwidth_estimator_->GetEstimate();
        estimate.has_samples) {
      state.measured_throughput_kbps = CmcdKbps(estimate.bandwidth_bps);
    }
    state.top_bitrate_kbps = CmcdTopBitrateKbps(kind);
    return state;
  }

  [[nodiscard]] std::int64_t VideoBufferMilliseconds(
      const std::optional<penumbra::MediaTime>& position) const {
    if (!position.has_value()) {
      return kUnknownBufferMs;
    }
    return ContiguousBufferMs(video_queue_, *position);
  }

  [[nodiscard]] std::int64_t NextVideoSegmentDurationMs() const {
    const std::optional<penumbra::TimeDelta> duration =
        fetcher_->NextSegmentDuration(fetch::StreamKind::kVideo);
    if (!duration.has_value() || !duration->is_finite() ||
        *duration <= penumbra::TimeDelta::Zero()) {
      return kFallbackSegmentDurationMs;
    }
    return std::max<std::int64_t>(1, duration->InMicroseconds() / 1000);
  }

  void ApplyFilterPolicy(abr::AbrSnapshot& snapshot,
                         const AdaptationLimits& limits,
                         const std::vector<abr::RenditionShape>& shapes) const {
    if (config_.settings.has_value()) {
      snapshot.filter_policy =
          abr::ReadFilterPolicy(*config_.settings, true, 0);
    }
    snapshot.filter_policy.output_mode = output_mode_;
    abr::ApplyOutputCaps(limits.output, limits.cap_to_display, shapes,
                         snapshot.filter_policy);
    std::int32_t& max_height = snapshot.filter_policy.max_height;
    if (limits.memory_max_height > 0 &&
        (max_height == 0 || limits.memory_max_height < max_height)) {
      max_height = limits.memory_max_height;
    }
  }

  void ReportRenditionCap(
      const abr::FilterPolicy& policy,
      const std::vector<abr::RenditionShape>& shapes) const {
    const std::optional<abr::HeightCap> lowest =
        abr::LowestHeightCap(policy, shapes);
    std::optional<RenditionCap> cap;
    if (lowest.has_value()) {
      cap = RenditionCap{.height = lowest->height,
                         .reason = CapReason(lowest->reason)};
    }
    if (ticket_.has_value()) {
      sink_->OnRenditionCap(*ticket_, cap);
    }
  }

  static player::RenditionCapReason CapReason(abr::FilterReason reason) {
    switch (reason) {
      case abr::FilterReason::kDecodeDropCap:
        return player::RenditionCapReason::kDecode;
      case abr::FilterReason::kMaximumHeight:
        return player::RenditionCapReason::kSetting;
      default:
        return player::RenditionCapReason::kDisplay;
    }
  }

  struct CachedRenditionCapability {
    std::shared_ptr<const manifest::Track> track;
    std::optional<abr::RenditionCapability> capability;
  };

  std::vector<abr::RenditionCapability> RenditionCapabilitiesFor(
      const std::vector<std::shared_ptr<const manifest::Track>>& candidates) {
    if (config_.capabilities == nullptr) {
      return {};
    }
    if (capability_presentation_ != config_.presentation) {
      capability_presentation_ = config_.presentation;
      std::erase_if(rendition_capabilities_, [&](const auto& entry) {
        return !entry.second.capability.has_value() ||
               std::ranges::none_of(candidates, [&](const auto& candidate) {
                 return candidate->id.Value() == entry.first;
               });
      });
    }
    std::vector<abr::RenditionCapability> result;
    result.reserve(candidates.size());
    for (const auto& candidate : candidates) {
      const std::optional<abr::RenditionCapability>& answer =
          RenditionCapabilityOf(candidate);
      if (!answer.has_value()) {
        return {};
      }
      result.push_back(*answer);
    }
    return result;
  }

  const std::optional<abr::RenditionCapability>& RenditionCapabilityOf(
      const std::shared_ptr<const manifest::Track>& candidate) {
    auto cached = rendition_capabilities_.find(candidate->id.Value());
    if (cached == rendition_capabilities_.end() ||
        (cached->second.track != candidate &&
         !abr::SameRenditionCapabilityInputs(*cached->second.track,
                                             *candidate))) {
      const std::array tracks{candidate.get()};
      auto answers =
          abr::QueryRenditionCapabilities(tracks, *config_.capabilities);
      std::optional<abr::RenditionCapability> answer;
      if (answers.ok()) {
        answer = std::move(answers->front());
      } else if (!capability_failure_logged_) {
        capability_failure_logged_ = true;
        LUX_LOG(kAbr, kWarning) << "rendition capability query failed: "
                                << answers.status().message();
      }
      cached = rendition_capabilities_
                   .insert_or_assign(
                       candidate->id.Value(),
                       CachedRenditionCapability{
                           .track = candidate, .capability = std::move(answer)})
                   .first;
    }
    cached->second.track = candidate;
    return cached->second.capability;
  }

  struct AbrCandidates {
    std::vector<std::shared_ptr<const manifest::Track>> tracks;
    std::vector<abr::RenditionShape> shapes;
    std::vector<abr::Rendition> renditions;
    std::uint64_t current_id = 0;
  };

  AbrCandidates CollectAbrCandidates(
      const manifest::SwitchingSet& set, const manifest::Track* current,
      const std::shared_ptr<const manifest::Track>& audio) const {
    AbrCandidates found;
    const bool keep_muxed_audio_group =
        current == nullptr && audio == nullptr &&
        config_.presentation->protocol == manifest::Protocol::kHls;
    for (const auto& candidate : set.tracks) {
      if (candidate == nullptr ||
          candidate->type() != penumbra::StreamType::kVideo ||
          (audio != nullptr && AudioForVideo(*config_.presentation, *candidate,
                                             audio) == nullptr) ||
          (keep_muxed_audio_group &&
           HlsAudioGroup(*candidate) != HlsAudioGroup(*video_track_))) {
        continue;
      }
      const auto id = static_cast<std::uint64_t>(found.tracks.size()) + 1;
      const auto* format =
          std::get_if<manifest::VideoTrackFormat>(&candidate->format);
      const std::int32_t height = format == nullptr ? 0 : format->height;
      found.shapes.push_back(
          {.width = format == nullptr ? 0 : format->width, .height = height});
      found.renditions.push_back(
          {.id = id,
           .bitrate_bps = candidate->bandwidth_bps.value_or(0),
           .height = height,
           .frame_rate_numerator = 30,
           .frame_rate_denominator = 1,
           .score = 0.0,
           .filter_id = candidate->id.Value()});
      found.tracks.push_back(candidate);
      if (current != nullptr && candidate->id == current->id) {
        found.current_id = id;
      }
    }
    return found;
  }

  std::int64_t NowMilliseconds() const {
    return absl::ToInt64Milliseconds((config_.clock == nullptr
                                          ? base::GetDefaultTickClock()
                                          : *config_.clock)
                                         .NowTicks()
                                         .SinceOrigin());
  }

  std::vector<abr::RenditionCapability> AudioCapabilitiesFor(
      const std::shared_ptr<const manifest::Track>& audio) const {
    if (config_.capabilities == nullptr || audio == nullptr ||
        audio->type() != penumbra::StreamType::kAudio) {
      return {};
    }
    auto answers = abr::QueryAudioCapabilities(*audio, *config_.capabilities);
    if (!answers.ok()) {
      return {};
    }
    return *std::move(answers);
  }

  bool PlaysInOutputMode(fetch::StreamKind kind,
                         const std::shared_ptr<const manifest::Track>& track) {
    if (!output_mode_.has_value() || track == nullptr) {
      return true;
    }
    if (kind == fetch::StreamKind::kAudio) {
      return std::ranges::all_of(
          AudioCapabilitiesFor(track), [this](const auto& capability) {
            return !capability.supported ||
                   abr::PlaysInOutputMode(capability, output_mode_);
          });
    }
    if (track->type() != penumbra::StreamType::kVideo) {
      return true;
    }
    const std::optional<abr::RenditionCapability>& answer =
        RenditionCapabilityOf(track);
    return !answer.has_value() || abr::PlaysInOutputMode(*answer, output_mode_);
  }

  absl::Status CheckOutputMode(
      fetch::StreamKind kind,
      const std::shared_ptr<const manifest::Track>& track) {
    if (PlaysInOutputMode(kind, track)) {
      return absl::OkStatus();
    }
    return absl::FailedPreconditionError(
        "rendition does not play on the output of this load");
  }

  std::vector<std::shared_ptr<const manifest::Track>> StartupVideoCandidates() {
    const manifest::SwitchingSet* set = OwningSet(video_track_);
    std::vector<std::shared_ptr<const manifest::Track>> tracks;
    if (set != nullptr) {
      tracks = CollectAbrCandidates(*set, nullptr, audio_track_).tracks;
    }
    if (tracks.empty()) {
      tracks.push_back(video_track_);
    }
    return tracks;
  }

  void CommitOutputMode() {
    if (output_mode_committed_ || config_.capabilities == nullptr ||
        (video_track_ == nullptr && audio_track_ == nullptr)) {
      return;
    }
    output_mode_committed_ = true;
    std::vector<abr::RenditionCapability> renditions;
    if (video_track_ != nullptr) {
      renditions = RenditionCapabilitiesFor(StartupVideoCandidates());
      if (renditions.empty()) {
        return;
      }
    }
    output_mode_ =
        abr::ChooseOutputMode(AudioCapabilitiesFor(audio_track_), renditions);
  }

  void KeepStartupInOutputMode() {
    if (!output_mode_.has_value() || video_track_ == nullptr ||
        PlaysInOutputMode(fetch::StreamKind::kVideo, video_track_)) {
      return;
    }
    const std::vector<std::shared_ptr<const manifest::Track>> candidates =
        StartupVideoCandidates();
    const std::vector<abr::RenditionCapability> answers =
        RenditionCapabilitiesFor(candidates);
    std::shared_ptr<const manifest::Track> lowest;
    for (std::size_t index = 0; index < answers.size(); ++index) {
      if (!answers[index].supported ||
          !abr::PlaysInOutputMode(answers[index], output_mode_)) {
        continue;
      }
      if (lowest == nullptr || candidates[index]->bandwidth_bps.value_or(0) <
                                   lowest->bandwidth_bps.value_or(0)) {
        lowest = candidates[index];
      }
    }
    if (lowest == nullptr) {
      return;
    }
    video_track_ = std::move(lowest);
    audio_track_ =
        AudioForVideo(*config_.presentation, *video_track_, audio_track_);
    automatic_video_track_ = video_track_;
  }

  void ChooseStartupRendition() {
    CommitOutputMode();
    DecideStartupRendition();
    KeepStartupInOutputMode();
  }

  void DecideStartupRendition() {
    if (video_track_ == nullptr ||
        (config_.settings.has_value() &&
         !config_.settings->Get(settings::kAbrEnabled))) {
      return;
    }
    const manifest::SwitchingSet* set = OwningSet(video_track_);
    if (set == nullptr || set->tracks.size() < 2) {
      return;
    }
    AbrCandidates found = CollectAbrCandidates(*set, nullptr, audio_track_);
    if (found.tracks.size() < 2) {
      return;
    }
    fixed_policy_->BeginVideoDiscovery();
    abr::AbrSnapshot snapshot;
    snapshot.bandwidth_estimate_bps =
        bandwidth_estimator_->GetEstimate().bandwidth_bps;
    snapshot.buffer_ms = -1;
    snapshot.now_ms = NowMilliseconds();
    snapshot.segment_duration_ms = 4000;
    snapshot.force_frame_rate_change = true;
    snapshot.current_rendition_id = 0;
    snapshot.candidates = std::move(found.renditions);
    snapshot.rendition_capabilities = RenditionCapabilitiesFor(found.tracks);
    const AdaptationLimits limits =
        sink_ == nullptr
            ? AdaptationLimits{}
            : sink_->StartupAdaptationLimits().value_or(AdaptationLimits{});
    ApplyFilterPolicy(snapshot, limits, found.shapes);
    const abr::AbrDecision decision = abr_policy_->Decide(snapshot);
    if (decision.rendition_id == 0 ||
        decision.rendition_id > found.tracks.size()) {
      return;
    }
    video_track_ = found.tracks[decision.rendition_id - 1];
    audio_track_ =
        AudioForVideo(*config_.presentation, *video_track_, audio_track_);
    automatic_video_track_ = video_track_;
  }

  enum class ChoiceKind : uint8_t { kChosen, kKeepCurrent, kUndecided };

  struct AutomaticChoice {
    ChoiceKind kind = ChoiceKind::kKeepCurrent;
    std::shared_ptr<const manifest::Track> track;
    std::int64_t now_ms = 0;
    bool abandon_in_flight = false;
  };

  AutomaticChoice ChooseAutomaticRendition(
      const std::optional<AdaptationLimits>& opening_limits = std::nullopt) {
    if (closed_ || (!ticket_.has_value() && !opening_limits.has_value()) ||
        fetcher_ == nullptr || sink_ == nullptr || video_track_ == nullptr) {
      return {};
    }
    if (pending_seek_.has_value() || dash_at_end_) {
      return {.kind = ChoiceKind::kUndecided, .track = nullptr, .now_ms = 0};
    }
    const manifest::SwitchingSet* active_set =
        ActiveSwitchingSet(*video_track_);
    if (active_set == nullptr || active_set->tracks.size() < 2) {
      return {};
    }
    const AdaptationLimits limits =
        opening_limits.has_value()
            ? *opening_limits
            : sink_->AdaptationLimitsFor(*ticket_).value_or(AdaptationLimits{});
    if (!limits.automatic) {
      return {};
    }
    abr::AbrSnapshot snapshot;
    snapshot.bandwidth_estimate_bps =
        bandwidth_estimator_->GetEstimate().bandwidth_bps;
    const std::optional<penumbra::MediaTime> position = ObservePlayhead();
    snapshot.buffer_ms = VideoBufferMilliseconds(position);
    snapshot.now_ms = NowMilliseconds();
    snapshot.last_switch_ms = last_video_switch_ms_;
    snapshot.segment_duration_ms = NextVideoSegmentDurationMs();
    snapshot.force_frame_rate_change = true;
    if (published_live_.has_value() &&
        published_live_->target_latency.is_finite()) {
      snapshot.live_target_latency_ms =
          published_live_->target_latency.InMicroseconds() / 1000;
    }
    AbrCandidates found =
        CollectAbrCandidates(*active_set, video_track_.get(), audio_track_);
    const std::uint64_t current_id = found.current_id;
    const std::vector<std::shared_ptr<const manifest::Track>>& candidates =
        found.tracks;
    const std::vector<abr::RenditionShape>& shapes = found.shapes;
    snapshot.candidates = std::move(found.renditions);
    if (snapshot.candidates.empty() ||
        (snapshot.candidates.size() == 1 && current_id != 0)) {
      return {};
    }
    snapshot.current_rendition_id = current_id;
    snapshot.rendition_capabilities = RenditionCapabilitiesFor(candidates);
    ApplyFilterPolicy(snapshot, limits, shapes);
    ReportRenditionCap(snapshot.filter_policy, shapes);
    ApplyCmsdCap(snapshot);
    const abr::AbrDecision decision = abr_policy_->Decide(snapshot);
    const std::size_t selected_index =
        decision.rendition_id == 0
            ? candidates.size()
            : static_cast<std::size_t>(decision.rendition_id - 1);
    if (selected_index >= candidates.size()) {
      return {};
    }
    return {.kind = ChoiceKind::kChosen,
            .track = candidates[selected_index],
            .now_ms = snapshot.now_ms,
            .abandon_in_flight = decision.abandon_in_flight_segment};
  }

  void ApplyAutomaticRendition(
      const std::optional<AdaptationLimits>& opening_limits = std::nullopt) {
    const AutomaticChoice choice = ChooseAutomaticRendition(opening_limits);
    if (choice.kind != ChoiceKind::kChosen ||
        choice.track->id == video_track_->id) {
      return;
    }
    const uint64_t epoch = seek_epoch_;
    const absl::Status status =
        Select(fetch::StreamKind::kVideo, choice.track, std::nullopt,
               choice.abandon_in_flight ? fetch::SwitchMode::kCancelInFlight
                                        : fetch::SwitchMode::kAfterInFlight);
    if (status.ok() && !closed_ && seek_epoch_ == epoch) {
      automatic_video_track_ = video_track_;
      last_video_switch_ms_ = choice.now_ms;
      RefreshHlsSelection();
    }
  }

  const manifest::SwitchingSet* ActiveSwitchingSet(
      const manifest::Track& track) const {
    if (const manifest::Period* period = ActiveDashPeriod();
        period != nullptr) {
      return period->FindSwitchingSetOf(track.id);
    }
    for (const auto& period : config_.presentation->periods) {
      if (const auto* set = period->FindSwitchingSetOf(track.id);
          set != nullptr) {
        return set;
      }
    }
    return nullptr;
  }

  static std::shared_ptr<const manifest::Track> FindPeriodRendition(
      const manifest::Period& period, const manifest::Track& current,
      const manifest::TrackId& id) {
    const manifest::SwitchingSet* video_set = nullptr;
    if (current.type() == penumbra::StreamType::kVideo) {
      const auto* set = period.FindSwitchingSetOf(current.id);
      if (set != nullptr && set->type == current.type()) {
        video_set = set;
      }
    }
    for (const auto& set : period.switching_sets) {
      if (set->type != current.type() ||
          (video_set != nullptr && set.get() != video_set)) {
        continue;
      }
      const auto found = std::ranges::find(
          set->tracks, id, [](const auto& track) { return track->id; });
      if (found != set->tracks.end()) {
        return *found;
      }
    }
    return nullptr;
  }

  struct ListedSelection {
    manifest::PeriodId period;
    manifest::TrackId track;
    bool chosen = false;
  };

  static size_t StreamSlot(penumbra::StreamType type) {
    return static_cast<size_t>(type == penumbra::StreamType::kVideo
                                   ? fetch::StreamKind::kVideo
                                   : fetch::StreamKind::kAudio);
  }

  static std::shared_ptr<const manifest::Track> PeriodTrack(
      const manifest::Period& period, penumbra::StreamType type,
      const manifest::TrackId& id) {
    for (const auto& set : period.switching_sets) {
      if (set->type != type) {
        continue;
      }
      const auto found = std::ranges::find(
          set->tracks, id, [](const auto& track) { return track->id; });
      if (found != set->tracks.end()) {
        return *found;
      }
    }
    return nullptr;
  }

  void RememberListedPeriod() {
    if (const manifest::Period* period = ActiveDashPeriod();
        period != nullptr) {
      listed_period_ = period->id;
    }
  }

  const manifest::Period* ListedPeriodAwayFrom(
      const std::shared_ptr<const manifest::Track>& current) const {
    const manifest::Period* owner = OwningPeriod(current);
    if (owner == nullptr || !listed_period_.has_value()) {
      return nullptr;
    }
    const manifest::Period* listed =
        config_.presentation->FindPeriodById(*listed_period_);
    return listed == owner ? nullptr : listed;
  }

  std::shared_ptr<const manifest::Track> RememberedTrack(
      fetch::StreamKind kind, const manifest::Period& listed,
      penumbra::StreamType type) const {
    const auto& remembered = listed_selection_.at(static_cast<size_t>(kind));
    return remembered.has_value() && remembered->period == listed.id
               ? PeriodTrack(listed, type, remembered->track)
               : nullptr;
  }

  std::shared_ptr<const manifest::Track> FindListedRendition(
      fetch::StreamKind kind, const manifest::Period& listed,
      const std::shared_ptr<const manifest::Track>& current,
      const manifest::TrackId& id) const {
    auto listed_current = RememberedTrack(kind, listed, current->type());
    if (listed_current == nullptr) {
      listed_current = TrackForPeriod(listed, current, current->type());
    }
    return listed_current == nullptr
               ? nullptr
               : FindPeriodRendition(listed, *listed_current, id);
  }

  std::string ListedTrackId(
      fetch::StreamKind kind,
      const std::shared_ptr<const manifest::Track>& current) const {
    if (current == nullptr) {
      return {};
    }
    if (const manifest::Period* listed = ListedPeriodAwayFrom(current);
        listed != nullptr) {
      if (const auto track = RememberedTrack(kind, *listed, current->type());
          track != nullptr) {
        return track->id.Value();
      }
    }
    return current->id.Value();
  }

  void RememberDeparture(fetch::StreamKind kind) {
    const std::shared_ptr<const manifest::Track>& current =
        kind == fetch::StreamKind::kVideo ? video_track_ : audio_track_;
    const manifest::Period* owner = OwningPeriod(current);
    if (owner == nullptr ||
        (listed_period_.has_value() ? *listed_period_ != owner->id
                                    : owner != ActiveDashPeriod())) {
      return;
    }
    auto& remembered = listed_selection_.at(static_cast<size_t>(kind));
    if (remembered.has_value() && remembered->period == owner->id &&
        remembered->track == current->id) {
      return;
    }
    remembered = ListedSelection{
        .period = owner->id, .track = current->id, .chosen = false};
  }

  absl::Status SelectListedRendition(
      fetch::StreamKind kind, const manifest::Period& listed,
      const std::shared_ptr<const manifest::Track>& selected) {
    std::shared_ptr<const manifest::Track>& current =
        kind == fetch::StreamKind::kVideo ? video_track_ : audio_track_;
    const manifest::Period& playing = *OwningPeriod(current);
    if (const absl::Status plays = CheckOutputMode(kind, selected);
        !plays.ok()) {
      return plays;
    }
    auto& remembered = listed_selection_.at(static_cast<size_t>(kind));
    const auto previous_selection = remembered;
    const auto previous_language = audio_language_;
    const auto previous_roles = audio_roles_;
    const auto previous_set = audio_set_id_;
    remembered = ListedSelection{
        .period = listed.id, .track = selected->id, .chosen = true};
    if (kind == fetch::StreamKind::kAudio) {
      RememberAudioPreference(selected);
    }
    auto counterpart = TrackForPeriod(playing, selected, selected->type());
    if (counterpart == nullptr || !CheckOutputMode(kind, counterpart).ok()) {
      counterpart = current;
    }
    if (kind == fetch::StreamKind::kVideo && !manual_video_selection_) {
      automatic_video_track_ = current;
    }
    const uint64_t epoch = seek_epoch_;
    if (counterpart == current) {
      PublishSuccessor(kind, counterpart);
    } else if (const absl::Status status = Select(kind, counterpart);
               !status.ok()) {
      remembered = previous_selection;
      audio_language_ = previous_language;
      audio_roles_ = previous_roles;
      audio_set_id_ = previous_set;
      return status;
    }
    if (closed_ || seek_epoch_ != epoch) {
      return absl::OkStatus();
    }
    if (kind == fetch::StreamKind::kAudio) {
      current = std::move(counterpart);
    } else {
      manual_video_selection_ = true;
    }
    return absl::OkStatus();
  }

  const manifest::Period* RenditionPeriod(
      const std::shared_ptr<const manifest::Track>& current) const {
    if (config_.presentation->protocol != manifest::Protocol::kDash) {
      return nullptr;
    }
    const manifest::Period* owner = OwningPeriod(current);
    return owner != nullptr ? owner : ActiveDashPeriod();
  }

  std::shared_ptr<const manifest::Track> FindManualRendition(
      fetch::StreamKind kind,
      const std::shared_ptr<const manifest::Track>& current,
      const manifest::TrackId& id) const {
    if (const auto* period = RenditionPeriod(current); period != nullptr) {
      return FindPeriodRendition(*period, *current, id);
    }
    return kind == fetch::StreamKind::kAudio
               ? FindTrackOfType(*config_.presentation,
                                 penumbra::StreamType::kAudio, id)
               : FindSwitchingSetRendition(*config_.presentation, *current, id);
  }

  absl::Status SelectRendition(fetch::StreamKind kind,
                               const manifest::TrackId& id) {
    if (closed_ || fetcher_ == nullptr) {
      return absl::FailedPreconditionError("adaptive source is closed");
    }
    if (pending_seek_.has_value()) {
      return absl::FailedPreconditionError("adaptive seek is pending");
    }
    const auto keep_alive = shared_from_this();
    std::shared_ptr<const manifest::Track>& current =
        kind == fetch::StreamKind::kVideo ? video_track_ : audio_track_;
    if (current == nullptr) {
      return absl::InvalidArgumentError("rendition type is not selected");
    }
    if (const manifest::Period* listed = ListedPeriodAwayFrom(current);
        listed != nullptr) {
      if (const auto found = FindListedRendition(kind, *listed, current, id);
          found != nullptr) {
        return SelectListedRendition(kind, *listed, found);
      }
    }
    auto selected = FindManualRendition(kind, current, id);
    if (selected == nullptr) {
      return absl::InvalidArgumentError(
          "rendition is not in the active switching set");
    }
    if (kind == fetch::StreamKind::kAudio &&
        !IsHlsAudioSelectionAllowed(*config_.presentation, video_track_.get(),
                                    selected)) {
      return absl::InvalidArgumentError(
          "audio rendition is not allowed by the selected video");
    }
    if (kind == fetch::StreamKind::kVideo && audio_track_ != nullptr &&
        AudioForVideo(*config_.presentation, *selected, audio_track_) ==
            nullptr) {
      return absl::InvalidArgumentError(
          "video rendition does not allow the selected audio");
    }
    if (const absl::Status plays = CheckOutputMode(kind, selected);
        !plays.ok()) {
      return plays;
    }
    if (kind == fetch::StreamKind::kVideo && !manual_video_selection_) {
      automatic_video_track_ = current;
    }
    const uint64_t epoch = seek_epoch_;
    if (current == selected && selected->IsMuxedAudio()) {
      return absl::OkStatus();
    }
    absl::Status status = selected->IsMuxedAudio() || current->IsMuxedAudio()
                              ? SwitchMuxedAudio(selected)
                              : Select(kind, selected);
    if (!status.ok() || closed_ || seek_epoch_ != epoch) {
      return status;
    }
    listed_selection_.at(static_cast<size_t>(kind)).reset();
    if (kind == fetch::StreamKind::kAudio) {
      current = std::move(selected);
      RememberAudioPreference(current);
    } else {
      manual_video_selection_ = true;
    }
    RefreshHlsSelection();
    return absl::OkStatus();
  }

  absl::Status SwitchMuxedAudio(
      const std::shared_ptr<const manifest::Track>& selected) {
    const auto kind = fetch::StreamKind::kAudio;
    const auto fetcher = fetcher_;
    const auto hold = fetcher->HoldScheduling();
    const auto epoch = seek_epoch_;
    const auto frontier = audio_queue_.buffered.empty()
                              ? reported_position_.value_or(active_position_)
                              : audio_queue_.buffered.back().end;
    if (selected->IsMuxedAudio()) {
      recovery_->ClearTrack(kind);
      audio_track_ = selected;
      muxed_audio_ = true;
      audio_queue_.segment_media.reset();
      audio_join_ = frontier;
      AppendRetainedMuxedAudio(frontier);
      audio_queue_.ended = video_queue_.ended;
      if (!audio_queue_.eos_sent && audio_queue_.ticket != 0) {
        static_cast<void>(
            config_.runner->PostTask([weak = weak_from_this(), epoch] {
              const auto owner = weak.lock();
              if (owner != nullptr && !owner->closed_ &&
                  owner->seek_epoch_ == epoch && owner->WantsMuxedAudio()) {
                owner->Deliver(kAudioPipelineTrack, owner->audio_queue_);
              }
            }));
      }
    } else {
      const auto status = Select(kind, selected);
      if (!status.ok() || closed_ || epoch != seek_epoch_) {
        return status;
      }
      muxed_audio_ = false;
      reset_audio_demuxer_ = true;
      audio_queue_.has_segment = false;
      audio_queue_.ended = false;
      audio_join_ = frontier;
      const auto floor = fetcher_->RestartStream(
          kind,
          {.earliest = frontier,
           .latest = frontier,
           .alignment = fetch::RestartAlignment::kSegmentContainingEarliest});
      if (floor.has_value()) {
        fetch_generation_floor_.at(static_cast<size_t>(kind)) = *floor;
      }
    }
    return absl::OkStatus();
  }

  absl::Status ClearVideoTrackSelection() {
    const auto keep_alive = shared_from_this();
    if (pending_seek_.has_value()) {
      return absl::FailedPreconditionError("adaptive seek is pending");
    }
    if (!manual_video_selection_ || automatic_video_track_ == nullptr) {
      return absl::FailedPreconditionError(
          "video rendition is not manually selected");
    }
    const uint64_t epoch = seek_epoch_;
    const auto target =
        audio_track_ != nullptr &&
                AudioForVideo(*config_.presentation, *automatic_video_track_,
                              audio_track_) == nullptr
            ? video_track_
            : automatic_video_track_;
    const absl::Status status = Select(fetch::StreamKind::kVideo, target);
    if (closed_ || seek_epoch_ != epoch) {
      return status;
    }
    if (status.ok()) {
      automatic_video_track_ = video_track_;
      manual_video_selection_ = false;
      listed_selection_.at(static_cast<size_t>(fetch::StreamKind::kVideo))
          .reset();
      last_video_switch_ms_ = -1;
      RefreshHlsSelection();
    }
    return status;
  }

  std::string SelectedAudioTrackId() const {
    return ListedTrackId(fetch::StreamKind::kAudio, audio_track_);
  }

  std::string SelectedVideoTrackId() const {
    return ListedTrackId(fetch::StreamKind::kVideo, video_track_);
  }

  std::optional<absl::Time> DateAt(penumbra::MediaTime position) const {
    return manifest::ProgramDateTimeAt(*config_.presentation, position);
  }

  std::optional<absl::Time> TimelineStartDate() const {
    return manifest::TimelineStartDate(*config_.presentation);
  }

  bool IsHlsLive() const {
    return hls_live_timeline_ &&
           config_.presentation->type == manifest::PresentationType::kDynamic &&
           AreHlsTargetsResolved();
  }

  HlsTextPlacement PlaceHlsTextSegment(const manifest::Segment& segment) const {
    if (!hls_live_timeline_) {
      return {.start = segment.start,
              .container_offset = penumbra::TimeDelta::Zero()};
    }
    const std::shared_ptr<const manifest::Track>& track =
        video_track_ != nullptr ? video_track_ : audio_track_;
    if (track == nullptr) {
      return {};
    }
    return {.start = AlignedSegmentStart(*track, segment),
            .container_offset =
                ContainerOffset(*track, segment.discontinuity_sequence)};
  }

  std::optional<penumbra::TimeDelta> ContainerOffset(
      const manifest::Track& track, std::int64_t discontinuity_sequence) const {
    std::optional<penumbra::TimeDelta> shift;
    if (shared_rebase_.anchor == discontinuity_sequence) {
      shift = shared_rebase_.anchor_shift;
    } else if (const auto known =
                   shared_rebase_.shifts.find(discontinuity_sequence);
               known != shared_rebase_.shifts.end()) {
      shift = known->second;
    }
    if (!shift.has_value()) {
      return std::nullopt;
    }
    return (track.timeline.ToPresentation(penumbra::MediaTime::Zero()) -
            penumbra::MediaTime::Zero()) +
           *shift;
  }

  static std::optional<penumbra::MediaTime> AlignedSegmentStart(
      const manifest::Track& track, const manifest::Segment& segment) {
    const manifest::SegmentIndex* index = track.segments.Index();
    if (index == nullptr || index->empty()) {
      return std::nullopt;
    }
    const manifest::Segment first = index->At(0);
    if (segment.program_date_time.has_value() &&
        first.program_date_time.has_value()) {
      return first.start +
             penumbra::TimeDelta::FromMicroseconds(absl::ToInt64Microseconds(
                 *segment.program_date_time - *first.program_date_time));
    }
    const std::int64_t position =
        segment.sequence_number - first.sequence_number;
    const auto size = static_cast<std::int64_t>(index->size());
    if (position >= 0 && position < size) {
      return index->At(static_cast<std::size_t>(position)).start;
    }
    const std::int64_t duration = segment.duration.InMicroseconds();
    if (position < 0) {
      return first.start +
             penumbra::TimeDelta::FromMicroseconds(duration * position);
    }
    return index->End() +
           penumbra::TimeDelta::FromMicroseconds(duration * (position - size));
  }

  bool OnPlaylistFailover(fetch::StreamKind kind) {
    if (pending_seek_.has_value()) {
      return false;
    }
    const auto keep_alive = shared_from_this();
    const auto recovery = recovery_;
    const auto recovery_target = recovery_target_;
    const auto fetcher = fetcher_;
    return recovery != nullptr && recovery->OnPlaylistFailover(kind);
  }

  SeekPoint Resolve(penumbra::MediaTime position, SeekMode mode,
                    FastSeekSnap snap) const {
    if (IsDashEnd(position)) {
      return {.presentation_time = position, .decode_time = position};
    }
    if (config_.presentation->protocol == manifest::Protocol::kDash &&
        config_.presentation->type == manifest::PresentationType::kDynamic) {
      const std::function<absl::Time()> wall_clock =
          config_.wall_clock == nullptr
              ? std::function<absl::Time()>([] { return absl::Now(); })
              : config_.wall_clock;
      const auto window = manifest::DashAvailableWindow(
          *config_.presentation, wall_clock(), utc_offset_);
      if (window.ok()) {
        position = std::clamp(position, window->start, window->available_end);
      }
    } else if (config_.presentation->protocol == manifest::Protocol::kHls &&
               config_.presentation->type ==
                   manifest::PresentationType::kDynamic &&
               config_.presentation->live.has_value()) {
      position = std::clamp(position, config_.presentation->live->window_start,
                            LiveWindowEnd());
    }
    penumbra::MediaTime decode = position;
    if (mode == SeekMode::kFast) {
      std::shared_ptr<const manifest::Track> video = video_track_;
      std::shared_ptr<const manifest::Track> audio = audio_track_;
      if (config_.presentation->protocol == manifest::Protocol::kDash) {
        if (const manifest::Period* period =
                config_.presentation->FindPeriod(position);
            period != nullptr) {
          video = TrackForPeriod(*period, video, penumbra::StreamType::kVideo);
          audio = TrackForPeriod(*period, audio, penumbra::StreamType::kAudio);
        } else {
          video.reset();
          audio.reset();
        }
      }
      const bool independent = SegmentsAreIndependent(video);
      const FastSeekSnap effective =
          independent ? snap : FastSeekSnap::kPrevious;
      decode =
          SegmentStart(fetch::StreamKind::kVideo, video, position, effective,
                       SegmentStart(fetch::StreamKind::kAudio, audio, position,
                                    effective, position));
      if (independent) {
        return {.presentation_time = decode, .decode_time = decode};
      }
    }
    const penumbra::MediaTime presentation = std::max(position, decode);
    return {.presentation_time = presentation, .decode_time = decode};
  }

  bool SegmentsAreIndependent(
      const std::shared_ptr<const manifest::Track>& video) const {
    if (video == nullptr) {
      return true;
    }
    if (const auto* dash =
            std::get_if<manifest::DashTrackExtension>(&video->extension)) {
      return dash->start_with_sap.has_value() &&
             (*dash->start_with_sap == 1 || *dash->start_with_sap == 2);
    }
    return config_.presentation->hls.has_value() &&
           config_.presentation->hls->independent_segments;
  }

  [[nodiscard]] uint64_t GenerationFloor(fetch::StreamKind kind) const {
    return fetch_generation_floor_.at(static_cast<size_t>(kind));
  }

  [[nodiscard]] bool RestartWindowIsAvailable(
      const std::shared_ptr<const manifest::Track>& track,
      const TrackRestart& window) const {
    const manifest::Presentation& presentation = *config_.presentation;
    const bool dash = presentation.protocol == manifest::Protocol::kDash;
    penumbra::MediaTime latest = window.latest;
    if (dash) {
      const manifest::Period* owner = OwningPeriod(track);
      if (owner == nullptr || window.earliest < owner->start) {
        return false;
      }
      if (const std::optional<penumbra::MediaTime> end =
              FinitePeriodEnd(*owner);
          end.has_value()) {
        if (window.earliest > *end) {
          return false;
        }
        latest = std::min(latest, *end);
      }
    }
    if (presentation.type != manifest::PresentationType::kDynamic) {
      return true;
    }
    if (dash) {
      const auto available = manifest::DashAvailableWindow(
          presentation, WallClockNow(), utc_offset_);
      return available.ok() && window.earliest >= available->start &&
             latest <= available->available_end;
    }
    return presentation.live.has_value() &&
           window.earliest >= presentation.live->window_start &&
           window.latest <= presentation.live->window_end;
  }

  struct RestartTarget {
    std::shared_ptr<const manifest::Track> track;
    TrackRestart window;
    const manifest::Period* earlier_period = nullptr;
  };

  RestartTarget LocateRestart(
      fetch::StreamKind kind,
      const std::shared_ptr<const manifest::Track>& track,
      const TrackRestart& window) const {
    RestartTarget target{.track = track, .window = window};
    const std::optional<size_t> owner = OwnerIndex(track);
    if (config_.presentation->protocol != manifest::Protocol::kDash ||
        !owner.has_value() || *owner == 0) {
      return target;
    }
    const auto& periods = config_.presentation->periods;
    const penumbra::MediaTime owner_start = periods[*owner]->start;
    if (window.earliest >= owner_start) {
      return target;
    }
    const penumbra::StreamType type = kind == fetch::StreamKind::kVideo
                                          ? penumbra::StreamType::kVideo
                                          : penumbra::StreamType::kAudio;
    penumbra::MediaTime period_start = owner_start;
    for (size_t index = 0; index < *owner; ++index) {
      const manifest::Period& period = *periods[index];
      if (window.earliest >=
          FinitePeriodEnd(period).value_or(periods[index + 1]->start)) {
        continue;
      }
      if (auto counterpart = TrackForPeriod(period, track, type);
          counterpart != nullptr) {
        target.track = std::move(counterpart);
        target.earlier_period = &period;
        period_start = period.start;
        break;
      }
    }
    target.window.earliest = std::max(window.earliest, period_start);
    target.window.latest = std::max(window.latest, target.window.earliest);
    return target;
  }

  bool ReturnToDashPeriod(fetch::StreamKind kind, const RestartTarget& target) {
    if (!CheckOutputMode(kind, target.track).ok()) {
      return false;
    }
    const manifest::Period& period = *target.earlier_period;
    const uint64_t epoch = seek_epoch_;
    RememberDeparture(kind);
    if (kind == fetch::StreamKind::kVideo) {
      automatic_video_track_ =
          manual_video_selection_
              ? TrackForPeriod(period, automatic_video_track_,
                               penumbra::StreamType::kVideo)
              : target.track;
      video_track_ = target.track;
    } else {
      audio_track_ = target.track;
    }
    if (kind == fetch::StreamKind::kVideo || video_track_ == nullptr) {
      active_position_ = std::min(active_position_, target.window.earliest);
    }
    RefreshRecoveryPeriods();
    const absl::Status status = Select(kind, target.track, period.start);
    if (closed_ || seek_epoch_ != epoch) {
      return false;
    }
    if (!status.ok()) {
      Fail(status);
      return false;
    }
    return true;
  }

  size_t QueuedVideoContinuation() const {
    const auto& samples = video_queue_.samples;
    const auto next =
        std::ranges::find(samples, true, &penumbra::EncodedSample::key_frame);
    return static_cast<size_t>(next - samples.begin());
  }

  bool RestartTrack(penumbra::SeekTicket ticket, uint32_t track_id,
                    const TrackRestart& window) {
    if (closed_ || sink_ == nullptr || fetcher_ == nullptr || !opened_ ||
        pending_seek_.has_value() || demux_step_depth_ != 0 ||
        applying_update_ != 0 || performing_seek_depth_ != 0 ||
        (muxed_audio_ &&
         (track_id != kAudioPipelineTrack || audio_track_ == nullptr)) ||
        (video_kind_audio_only_ &&
         (!retain_muxed_audio_ || track_id != kAudioPipelineTrack)) ||
        !ticket_.has_value() || ticket != *ticket_ ||
        !window.earliest.is_finite() || !window.latest.is_finite() ||
        window.latest < window.earliest) {
      return false;
    }
    if (track_id != kVideoPipelineTrack && track_id != kAudioPipelineTrack) {
      return false;
    }
    const auto keep_alive = shared_from_this();
    const fetch::StreamKind kind = track_id == kVideoPipelineTrack
                                       ? fetch::StreamKind::kVideo
                                       : fetch::StreamKind::kAudio;
    std::shared_ptr<const manifest::Track> track =
        kind == fetch::StreamKind::kVideo ? video_track_ : audio_track_;
    std::int64_t switched_ms = last_video_switch_ms_;
    if (kind == fetch::StreamKind::kVideo && !manual_video_selection_) {
      const AutomaticChoice choice = ChooseAutomaticRendition();
      if (choice.kind == ChoiceKind::kChosen) {
        track = choice.track;
        switched_ms = choice.now_ms;
      }
    }
    if (track == nullptr) {
      return false;
    }
    const RestartTarget target = LocateRestart(kind, track, window);
    if (!RestartWindowIsAvailable(target.track, target.window)) {
      return false;
    }
    const auto fetcher = fetcher_;
    const fetch::SegmentFetcher::Hold hold = fetcher->HoldScheduling();
    if (!InstallRestartRendition(kind, target, switched_ms)) {
      return false;
    }
    const std::shared_ptr<const manifest::Track> installed =
        kind == fetch::StreamKind::kVideo ? video_track_ : target.track;
    if (!RestartSelectedStream(kind, *installed, target.window)) {
      return false;
    }
    if (target.earlier_period != nullptr) {
      PublishTrackList();
    }
    return true;
  }

  bool InstallRestartRendition(fetch::StreamKind kind,
                               const RestartTarget& target,
                               std::int64_t switched_ms) {
    if (target.earlier_period != nullptr) {
      if (!ReturnToDashPeriod(kind, target)) {
        return false;
      }
      if (kind == fetch::StreamKind::kVideo) {
        last_video_switch_ms_ = switched_ms;
      }
      return true;
    }
    if (kind != fetch::StreamKind::kVideo || target.track == video_track_) {
      return true;
    }
    const uint64_t epoch = seek_epoch_;
    const absl::Status status = Select(kind, target.track);
    if (closed_ || seek_epoch_ != epoch || !status.ok()) {
      return false;
    }
    automatic_video_track_ = video_track_;
    last_video_switch_ms_ = switched_ms;
    RefreshHlsSelection();
    return !closed_ && seek_epoch_ == epoch;
  }

  bool RestartSelectedStream(fetch::StreamKind kind,
                             const manifest::Track& track,
                             const TrackRestart& window) {
    const auto slot = static_cast<size_t>(kind);
    if (!track.IsMuxedAudio()) {
      const auto floor = fetcher_->RestartStream(
          kind,
          {.earliest = window.earliest,
           .latest = window.latest,
           .alignment =
               kind == fetch::StreamKind::kVideo
                   ? fetch::RestartAlignment::kFirstSegmentAtOrAfterEarliest
                   : fetch::RestartAlignment::kSegmentContainingEarliest});
      if (!floor.has_value()) {
        return false;
      }
      fetch_generation_floor_.at(slot) = *floor;
    } else if (!HasMuxedAudioInWindow(window)) {
      return false;
    }
    Queue& queue = QueueFor(kind);
    auto retained = std::move(queue.delivered);
    auto cut = std::ranges::lower_bound(retained, window.earliest, {},
                                        &BufferedRange::start);
    retained.erase(cut, retained.end());
    if (!retained.empty()) {
      retained.back().end = std::min(retained.back().end, window.earliest);
    }
    ResetQueue(queue);
    queue.buffered = retained;
    queue.delivered = std::move(retained);
    awaiting_period_.at(slot) = false;
    continuous_handover_.at(slot) = false;
    orphan_period_end_.at(slot).reset();
    if (track.IsMuxedAudio()) {
      audio_join_ = window.earliest;
      AppendRetainedMuxedAudio(window.earliest);
      audio_queue_.ended = video_queue_.ended;
    } else {
      if (kind == fetch::StreamKind::kAudio) {
        audio_join_.reset();
      }
      if (demuxers_.at(slot) != nullptr) {
        demuxers_.at(slot)->Reset(0);
      }
    }
    return true;
  }

  VideoReplacement VideoReplacementBelow(int32_t height) {
    if (closed_ || video_track_ == nullptr || !ticket_.has_value() ||
        sink_ == nullptr || muxed_audio_ || video_kind_audio_only_ ||
        manual_video_selection_ || height <= 0) {
      return VideoReplacement::kUnavailable;
    }
    const AutomaticChoice choice = ChooseAutomaticRendition();
    if (choice.kind == ChoiceKind::kUndecided) {
      return VideoReplacement::kUndecided;
    }
    const std::shared_ptr<const manifest::Track>& target =
        choice.kind == ChoiceKind::kChosen ? choice.track : video_track_;
    const auto* format =
        std::get_if<manifest::VideoTrackFormat>(&target->format);
    return format != nullptr && format->height > 0 && format->height < height
               ? VideoReplacement::kAvailable
               : VideoReplacement::kUnavailable;
  }

  void DoSeek(penumbra::SeekTicket ticket,
              penumbra::MediaTime decode_position) {
    if (closed_ || fetcher_ == nullptr) {
      return;
    }
    const uint64_t epoch = ++seek_epoch_;
    ticket_ = ticket;
    pending_grants_.fill(std::nullopt);
    if (demux_step_depth_ != 0) {
      pending_seek_ = PendingSeek{
          .ticket = ticket, .position = decode_position, .epoch = epoch};
      if (!pending_seek_posted_) {
        const std::weak_ptr<Impl> weak = weak_from_this();
        pending_seek_posted_ = config_.runner->PostTask([weak] {
          if (const auto self = weak.lock()) {
            self->RunPendingSeek();
          }
        });
        if (!pending_seek_posted_) {
          pending_seek_.reset();
          Fail(absl::UnavailableError("could not defer adaptive seek"));
        }
      }
      return;
    }
    pending_seek_.reset();
    PerformSeek(ticket, decode_position, epoch, {});
  }

  void RunPendingSeek() {
    pending_seek_posted_ = false;
    if (closed_ || !pending_seek_.has_value()) {
      return;
    }
    const PendingSeek seek = *pending_seek_;
    pending_seek_.reset();
    const auto grants =
        std::exchange(pending_grants_, std::array<std::optional<size_t>, 2>{});
    PerformSeek(seek.ticket, seek.position, seek.epoch, grants);
    if (closed_ || seek_epoch_ != seek.epoch) {
      return;
    }
    if (grants[0].has_value()) {
      Deliver(kVideoPipelineTrack, video_queue_);
    }
    if (!closed_ && seek_epoch_ == seek.epoch && grants[1].has_value()) {
      Deliver(kAudioPipelineTrack, audio_queue_);
    }
  }

  void PerformSeek(penumbra::SeekTicket ticket,
                   penumbra::MediaTime decode_position, uint64_t epoch,
                   const std::array<std::optional<size_t>, 2>& grants) {
    ++performing_seek_depth_;
    PerformSeekImpl(ticket, decode_position, epoch, grants);
    --performing_seek_depth_;
    if (performing_seek_depth_ == 0 && seek_epoch_ == epoch) {
      ResumeAwaitingPeriods();
    }
  }

  void PerformSeekImpl(penumbra::SeekTicket ticket,
                       penumbra::MediaTime decode_position, uint64_t epoch,
                       const std::array<std::optional<size_t>, 2>& grants) {
    if (closed_ || fetcher_ == nullptr || seek_epoch_ != epoch) {
      return;
    }
    const auto fetcher = fetcher_;
    dash_at_end_ = IsDashEnd(decode_position);
    const SeekSelection selection = SelectionForSeek(decode_position);
    ResetSeekState(ticket, decode_position, grants, !selection.changed);
    PrepareSeekSelection(selection);
    fetch_generation_floor_.fill(fetcher->Seek(decode_position));
    if (closed_ || seek_epoch_ != epoch) {
      return;
    }
    if (!opened_ && !selection.changed && HasKeptStreamInfo()) {
      MaybeOpen();
      if (closed_ || seek_epoch_ != epoch) {
        return;
      }
    }
    if (selection.changed && !InstallSeekSelection(selection, epoch)) {
      return;
    }
    if (config_.presentation->protocol != manifest::Protocol::kDash ||
        dash_at_end_) {
      return;
    }
    if (selection.period == nullptr ||
        (video_track_ == nullptr && audio_track_ == nullptr)) {
      Fail(absl::InvalidArgumentError(
          selection.period == nullptr
              ? "DASH seek position has no period"
              : "DASH seek period has no audio or video"));
    }
  }

  SeekSelection SelectionForSeek(penumbra::MediaTime position) const {
    SeekSelection selection{.period = nullptr,
                            .video = video_track_,
                            .audio = audio_track_,
                            .automatic_video = automatic_video_track_,
                            .changed = false};
    if (config_.presentation->protocol != manifest::Protocol::kDash) {
      return selection;
    }
    selection.period = config_.presentation->FindPeriod(position);
    if (selection.period == nullptr) {
      return SeekSelection{.period = nullptr,
                           .video = nullptr,
                           .audio = nullptr,
                           .automatic_video = nullptr,
                           .changed = true};
    }
    selection.video = TrackForPeriod(*selection.period, video_track_,
                                     penumbra::StreamType::kVideo);
    selection.audio = TrackForPeriod(*selection.period, audio_track_,
                                     penumbra::StreamType::kAudio);
    selection.automatic_video =
        manual_video_selection_
            ? TrackForPeriod(*selection.period, automatic_video_track_,
                             penumbra::StreamType::kVideo)
            : selection.video;
    selection.changed =
        selection.video != video_track_ || selection.audio != audio_track_;
    return selection;
  }

  static void RestoreSeekGrant(Queue& queue, penumbra::SeekTicket ticket,
                               std::optional<size_t> grant) {
    if (grant.has_value()) {
      queue.ticket = ticket;
      queue.grant = *grant;
    }
  }

  [[nodiscard]] bool HasKeptStreamInfo() const {
    return stream_info_.at(static_cast<size_t>(penumbra::StreamType::kVideo))
               .has_value() ||
           stream_info_.at(static_cast<size_t>(penumbra::StreamType::kAudio))
               .has_value();
  }

  [[nodiscard]] bool IsExhaustedAt(const manifest::Track* track,
                                   penumbra::MediaTime position) const {
    if (track == nullptr ||
        config_.presentation->type != manifest::PresentationType::kStatic) {
      return false;
    }
    const manifest::SegmentIndex* const index = track->segments.Index();
    return index != nullptr && (index->empty() || position >= index->End());
  }

  void ResetSeekState(penumbra::SeekTicket ticket,
                      penumbra::MediaTime decode_position,
                      const std::array<std::optional<size_t>, 2>& grants,
                      bool keep_stream_info) {
    ticket_ = ticket;
    awaiting_period_.fill(false);
    continuous_handover_.fill(false);
    orphan_period_end_.fill(std::nullopt);
    cmcd_startup_complete_ = false;
    ResetQueue(video_queue_);
    ResetQueue(audio_queue_);
    retained_muxed_audio_.clear();
    retained_muxed_bytes_ = 0;
    audio_join_.reset();
    RestoreSeekGrant(video_queue_, ticket, grants[0]);
    RestoreSeekGrant(audio_queue_, ticket, grants[1]);
    static_cast<void>(fixed_policy_->FinishVideoDiscovery());
    fixed_policy_->Reset(decode_position);
    active_position_ = decode_position;
    resync_target_ = decode_position;
    reported_position_.reset();
    opened_ = dash_at_end_ && (published_video_ || published_audio_);
    for (const fetch::StreamKind kind :
         {fetch::StreamKind::kVideo, fetch::StreamKind::kAudio}) {
      const fetch::StreamKind source =
          kind == fetch::StreamKind::kAudio &&
                  (muxed_audio_ ||
                   (video_kind_audio_only_ && !retain_muxed_audio_))
              ? fetch::StreamKind::kVideo
              : kind;
      const manifest::Track* const track = source == fetch::StreamKind::kVideo
                                               ? video_track_.get()
                                               : audio_track_.get();
      if (!keep_stream_info ||
          (!keeps_streams_.at(static_cast<size_t>(source)) &&
           !IsExhaustedAt(track, decode_position))) {
        stream_info_
            .at(static_cast<size_t>(kind == fetch::StreamKind::kVideo
                                        ? penumbra::StreamType::kVideo
                                        : penumbra::StreamType::kAudio))
            .reset();
      }
    }
    stream_info_.at(static_cast<size_t>(penumbra::StreamType::kText)).reset();
    for (auto& demuxer : demuxers_) {
      if (demuxer != nullptr) {
        demuxer->Reset(0);
      }
    }
    if (recovery_ != nullptr) {
      recovery_->OnSeek();
    }
  }

  void PrepareSeekSelection(const SeekSelection& selection) {
    if (config_.presentation->protocol == manifest::Protocol::kDash &&
        recovery_provider_ != nullptr) {
      recovery_provider_->SetActivePeriods(selection.period);
    }
    if (selection.changed && recovery_ != nullptr) {
      if (video_track_ != nullptr) {
        recovery_->ClearTrack(fetch::StreamKind::kVideo);
      }
      if (audio_track_ != nullptr) {
        recovery_->ClearTrack(fetch::StreamKind::kAudio);
      }
    }
    if (selection.changed) {
      video_track_ = selection.video;
      audio_track_ = selection.audio;
      automatic_video_track_ = selection.automatic_video;
      if (video_track_ == nullptr) {
        manual_video_selection_ = false;
        automatic_video_track_.reset();
      }
    }
    timelines_.at(static_cast<size_t>(fetch::StreamKind::kVideo)) =
        video_track_ == nullptr
            ? std::nullopt
            : std::optional<manifest::TimelineMapping>(video_track_->timeline);
    timelines_.at(static_cast<size_t>(fetch::StreamKind::kAudio)) =
        audio_track_ == nullptr
            ? std::nullopt
            : std::optional<manifest::TimelineMapping>(audio_track_->timeline);
    if (config_.presentation->protocol == manifest::Protocol::kDash) {
      video_queue_.ended = video_track_ == nullptr && published_video_;
      audio_queue_.ended = audio_track_ == nullptr && published_audio_;
    }
  }

  bool InstallSeekSelection(const SeekSelection& selection, uint64_t epoch) {
    const std::array kinds = {fetch::StreamKind::kVideo,
                              fetch::StreamKind::kAudio};
    return std::ranges::all_of(kinds, [&](fetch::StreamKind kind) {
      const auto& track =
          kind == fetch::StreamKind::kVideo ? selection.video : selection.audio;
      if (track == nullptr) {
        return true;
      }
      const absl::Status status = Select(kind, track);
      if (!status.ok()) {
        Fail(status);
        return false;
      }
      if (closed_ || seek_epoch_ != epoch) {
        return false;
      }
      return true;
    });
  }

  void Close() {
    ++seek_epoch_;
    closed_ = true;
    if (hls_refresher_ != nullptr) {
      hls_refresher_->Stop();
      hls_refresher_.reset();
    }
    pending_seek_.reset();
    pending_presentation_.reset();
    pending_grants_.fill(std::nullopt);
    if (dash_refresher_ != nullptr) {
      dash_refresher_->Stop();
      dash_refresher_.reset();
    }
    sink_.reset();
    if (steering_client_ != nullptr) {
      steering_client_->Stop();
      steering_client_.reset();
    }
    recovery_.reset();
    recovery_target_.reset();
    recovery_provider_.reset();
    fetcher_.reset();
    ResetQueue(video_queue_);
    ResetQueue(audio_queue_);
  }

  void OnTransferSample(const fetch::TransferSample& sample) override {
    if (config_.transfer_timing != nullptr) {
      config_.transfer_timing->OnTransferSample(sample);
    }
    bandwidth_estimator_->AddSample(sample.bytes, sample.time_to_first_byte,
                                    sample.transfer_time);
    RequestAutomaticRendition();
  }

  void OnResponseHints(const fetch::ResponseHints& hints) override {
    if (config_.transfer_timing != nullptr) {
      config_.transfer_timing->OnResponseHints(hints);
    }
    if (hints.kind != fetch::StreamKind::kVideo ||
        hints.request_class != penumbra::RequestClass::kMedia ||
        !config_.cmsd_enabled) {
      return;
    }
    cmsd_cap_bps_ = CmsdCapBps(hints);
    RequestAutomaticRendition();
  }

  void RequestAutomaticRendition() {
    if (manual_video_selection_) {
      return;
    }
    const std::weak_ptr<Impl> weak = weak_from_this();
    static_cast<void>(config_.runner->PostTask([weak] {
      if (const std::shared_ptr<Impl> self = weak.lock()) {
        if (!self->manual_video_selection_) {
          self->ApplyAutomaticRendition();
        }
      }
    }));
  }

  void OnInitSegment(fetch::InitSegmentData init) override {
    if (closed_ || pending_seek_.has_value() ||
        init.generation < GenerationFloor(init.kind)) {
      return;
    }
    const auto keep_alive = shared_from_this();
    segment_renditions_.at(static_cast<size_t>(init.kind)).reset();
    DropDemuxerOfAnotherContainer(init.kind, init.bytes);
    demux::Demuxer* demuxer = GetDemuxer(init.kind, init.bytes, "mp4");
    if (demuxer == nullptr) {
      Fail(absl::UnimplementedError("adaptive init format is unsupported"));
      return;
    }
    demuxer->Reset(0);
    const absl::Status status = demuxer->Append(0, init.bytes);
    if (!status.ok()) {
      Fail(status);
      return;
    }
    Pump(*demuxer, false);
  }

  struct OpenSegment {
    uint64_t generation;
    manifest::TrackId track;
    int64_t sequence_number;
    uint64_t next_offset;
    uint64_t carried_bytes;
    std::optional<fetch::SampleAesKey> sample_aes;
  };

  void OnMediaSegment(fetch::MediaSegmentData media) override {
    if (closed_ || pending_seek_.has_value() ||
        media.generation < GenerationFloor(media.kind)) {
      return;
    }
    const auto keep_alive = shared_from_this();
    open_segments_.at(static_cast<size_t>(media.kind)).reset();
    demux::Demuxer* demuxer =
        BeginMediaSegment(media.kind, media.track, media.segment, media.bytes,
                          media.bytes.size());
    if (demuxer == nullptr) {
      return;
    }
    const absl::Status keyed =
        ApplySampleAes(media.kind, *demuxer, media.sample_aes);
    if (!keyed.ok()) {
      Fail(keyed);
      return;
    }
    const absl::Status status = demuxer->Append(0, media.bytes);
    if (!status.ok()) {
      Fail(status);
      return;
    }
    demuxer->EndOfInput();
    Pump(*demuxer, true);
    if (!closed_) {
      FlushResync(QueueFor(media.kind));
    }
    if (!closed_) {
      SchedulePlayheadPoll();
    }
  }

  absl::Status ApplySampleAes(fetch::StreamKind kind, demux::Demuxer& demuxer,
                              const std::optional<fetch::SampleAesKey>& key) {
    const auto index = static_cast<size_t>(kind);
    demux::TsDemuxer* ts = ts_demuxers_.at(index);
    demux::PackedAudioDemuxer* packed = packed_demuxers_.at(index);
    if (ts != &demuxer) {
      ts = nullptr;
    }
    if (packed != &demuxer) {
      packed = nullptr;
    }
    const bool mp4 = mp4_demuxers_.at(index) == &demuxer;
    if (ts != nullptr) {
      ts->SetPesDecryptor({});
    }
    if (packed != nullptr) {
      packed->SetFrameDecryptor({});
    }
    sample_ciphers_.at(index).reset();
    if (!key.has_value()) {
      return absl::OkStatus();
    }
    std::optional<drm::HlsSampleAesCodec> packed_codec;
    if (packed != nullptr) {
      packed_codec = PackedSampleAesCodec(packed->kind());
    }
    const bool counter = key->method == manifest::KeyMethod::kSampleAesCtr;
    if (!mp4 && counter) {
      return absl::UnimplementedError(
          "SAMPLE-AES-CTR is only supported in fragmented MP4 segments");
    }
    if (!mp4 && ts == nullptr && !packed_codec.has_value()) {
      return absl::UnimplementedError(
          "SAMPLE-AES is only supported in MPEG-TS, packed audio and "
          "fragmented MP4 segments");
    }
    std::shared_ptr<penumbra::Aes128Cipher> cipher =
        config_.crypto == nullptr
            ? nullptr
            : config_.crypto->CreateAes128Cipher(key->key.span());
    if (cipher == nullptr) {
      return absl::FailedPreconditionError(
          "the port has no AES-128 cipher for SAMPLE-AES");
    }
    if (mp4) {
      sample_ciphers_.at(index) = std::move(cipher);
      return absl::OkStatus();
    }
    if (ts != nullptr) {
      ts->SetPesDecryptor(
          [cipher = std::move(cipher), iv = key->iv](
              demux::SampleAesStream stream, std::span<const uint8_t> payload) {
            return drm::DecryptHlsSampleAes(SampleAesCodec(stream), *cipher, iv,
                                            payload);
          });
      return absl::OkStatus();
    }
    if (packed != nullptr && packed_codec.has_value()) {
      packed->SetFrameDecryptor(
          [cipher = std::move(cipher), iv = key->iv,
           codec = *packed_codec](std::span<const uint8_t> frame) {
            return drm::DecryptHlsSampleAes(codec, *cipher, iv, frame);
          });
    }
    return absl::OkStatus();
  }

  static bool SameSampleAesKey(const std::optional<fetch::SampleAesKey>& a,
                               const std::optional<fetch::SampleAesKey>& b) {
    if (!a.has_value() || !b.has_value()) {
      return a.has_value() == b.has_value();
    }
    return a->method == b->method && a->iv == b->iv &&
           std::ranges::equal(a->key.span(), b->key.span());
  }

  static absl::Status DecryptFragmentSample(penumbra::Aes128Cipher& cipher,
                                            penumbra::EncodedSample& sample) {
    if (!sample.encryption.has_value()) {
      return absl::OkStatus();
    }
    std::vector<uint8_t> clear(sample.data.span().begin(),
                               sample.data.span().end());
    absl::Status status = drm::DecryptSample(*sample.encryption, cipher, clear);
    if (!status.ok()) {
      return status;
    }
    sample.data = penumbra::SharedBytes::Adopt(std::move(clear));
    sample.encryption.reset();
    return absl::OkStatus();
  }

  static std::optional<drm::HlsSampleAesCodec> PackedSampleAesCodec(
      demux::PackedAudioKind kind) {
    switch (kind) {
      case demux::PackedAudioKind::kAdts:
        return drm::HlsSampleAesCodec::kAac;
      case demux::PackedAudioKind::kAc3:
        return drm::HlsSampleAesCodec::kAc3;
      case demux::PackedAudioKind::kEac3:
        return drm::HlsSampleAesCodec::kEac3;
      case demux::PackedAudioKind::kMp3:
        return std::nullopt;
    }
    return std::nullopt;
  }

  static drm::HlsSampleAesCodec SampleAesCodec(demux::SampleAesStream stream) {
    switch (stream) {
      case demux::SampleAesStream::kH264:
        return drm::HlsSampleAesCodec::kH264;
      case demux::SampleAesStream::kAac:
        return drm::HlsSampleAesCodec::kAac;
      case demux::SampleAesStream::kAc3:
        return drm::HlsSampleAesCodec::kAc3;
      case demux::SampleAesStream::kEac3:
        return drm::HlsSampleAesCodec::kEac3;
    }
    return drm::HlsSampleAesCodec::kH264;
  }

  [[nodiscard]] bool SupportsStreamingMedia(
      fetch::StreamKind kind, const manifest::TrackId& id) const override {
    static_cast<void>(kind);
    if (config_.presentation->protocol != manifest::Protocol::kDash ||
        (config_.settings.has_value() &&
         !config_.settings->Get(settings::kDashLlChunkedAppend))) {
      return false;
    }
    const std::shared_ptr<const manifest::Track> track = FindTrack(id);
    const auto* extension =
        track == nullptr
            ? nullptr
            : std::get_if<manifest::DashTrackExtension>(&track->extension);
    return extension != nullptr &&
           (extension->availability_time_offset_infinite ||
            (extension->availability_time_offset.has_value() &&
             extension->availability_time_offset->InMicroseconds() > 0));
  }

  [[nodiscard]] bool SupportsPartialSegments(
      fetch::StreamKind kind, const manifest::TrackId& id) const override {
    static_cast<void>(kind);
    static_cast<void>(id);
    return HlsLowLatency();
  }

  void OnMediaChunk(const fetch::MediaSegmentChunkData& chunk) override {
    if (closed_ || pending_seek_.has_value() ||
        chunk.generation < GenerationFloor(chunk.kind) || chunk.bytes.empty()) {
      return;
    }
    const auto keep_alive = shared_from_this();
    const auto slot = static_cast<size_t>(chunk.kind);
    Queue& queue = QueueFor(chunk.kind);
    if (chunk.offset == 0) {
      const std::optional<OpenSegment>& previous = open_segments_.at(slot);
      if (previous.has_value() && previous->generation == chunk.generation) {
        queue.segment_end = queue.streamed_end.is_finite()
                                ? queue.streamed_end
                                : chunk.segment.start;
      }
      open_segments_.at(slot) =
          OpenSegment{.generation = chunk.generation,
                      .track = chunk.track,
                      .sequence_number = chunk.segment.sequence_number,
                      .next_offset = 0,
                      .carried_bytes = 0,
                      .sample_aes = chunk.sample_aes};
      queue.streamed_end = penumbra::MediaTime::Unknown();
      demux::Demuxer* begun = BeginMediaSegment(
          chunk.kind, chunk.track, chunk.segment, chunk.bytes, std::nullopt);
      if (begun == nullptr) {
        open_segments_.at(slot).reset();
        return;
      }
      const absl::Status applied =
          ApplySampleAes(chunk.kind, *begun, chunk.sample_aes);
      if (!applied.ok()) {
        Fail(applied);
        return;
      }
    }
    std::optional<OpenSegment>& open = open_segments_.at(slot);
    if (!open.has_value() || open->generation != chunk.generation ||
        open->sequence_number != chunk.segment.sequence_number ||
        open->track != chunk.track || open->next_offset != chunk.offset) {
      return;
    }
    demux::Demuxer* demuxer = demuxers_.at(slot).get();
    if (demuxer == nullptr) {
      return;
    }
    if (!SameSampleAesKey(open->sample_aes, chunk.sample_aes)) {
      const absl::Status applied =
          ApplySampleAes(chunk.kind, *demuxer, chunk.sample_aes);
      if (!applied.ok()) {
        Fail(applied);
        return;
      }
      open->sample_aes = chunk.sample_aes;
    }
    open->next_offset += chunk.bytes.size();
    open->carried_bytes += chunk.bytes.size();
    const absl::Status status = demuxer->Append(chunk.offset, chunk.bytes);
    if (!status.ok()) {
      Fail(status);
      return;
    }
    PumpStreamed(*demuxer, queue, *open, false);
    if (!closed_) {
      Deliver(PipelineTrack(chunk.kind), queue);
    }
  }

  void PumpStreamed(demux::Demuxer& demuxer, Queue& queue, OpenSegment& open,
                    bool ending) {
    const uint64_t first_sample = queue.queued_samples;
    queue.streamed_duration = penumbra::TimeDelta::Zero();
    queue.hold_delivery = true;
    Pump(demuxer, ending);
    if (ending && !closed_) {
      FlushResync(queue);
    }
    queue.hold_delivery = false;
    if (closed_ || queue.queued_samples == first_sample ||
        !queue.delivery_media.has_value()) {
      return;
    }
    DeliveredMedia media = *queue.delivery_media;
    media.bytes = std::exchange(open.carried_bytes, 0);
    media.duration = queue.streamed_duration;
    queue.deliveries.emplace_back(first_sample, std::move(media));
  }

  void OnMediaSegmentEnd(const fetch::MediaSegmentEndData& data) override {
    const auto slot = static_cast<size_t>(data.kind);
    std::optional<OpenSegment>& open = open_segments_.at(slot);
    if (closed_ || pending_seek_.has_value() ||
        data.generation < GenerationFloor(data.kind) || !open.has_value() ||
        open->generation != data.generation ||
        open->sequence_number != data.segment.sequence_number ||
        open->track != data.track) {
      return;
    }
    const auto keep_alive = shared_from_this();
    OpenSegment finished = *std::move(open);
    open.reset();
    demux::Demuxer* demuxer = demuxers_.at(slot).get();
    if (demuxer == nullptr) {
      return;
    }
    demuxer->EndOfInput();
    Queue& queue = QueueFor(data.kind);
    PumpStreamed(*demuxer, queue, finished, true);
    if (closed_) {
      return;
    }
    if (queue.streamed_end.is_finite() &&
        (!queue.segment_end.is_finite() ||
         queue.streamed_end > queue.segment_end) &&
        (!queue.clip_end.is_finite() || queue.streamed_end <= queue.clip_end)) {
      queue.segment_end = queue.streamed_end;
    }
    Deliver(PipelineTrack(data.kind), queue);
    if (!closed_) {
      SchedulePlayheadPoll();
    }
  }

  demux::Demuxer* BeginMediaSegment(fetch::StreamKind kind,
                                    const manifest::TrackId& track_id,
                                    const manifest::Segment& segment,
                                    const penumbra::SharedBytes& probe,
                                    std::optional<uint64_t> size) {
    Queue& queue = QueueFor(kind);
    queue.overlap_cutoff = penumbra::MediaTime::Unknown();
    if (queue.has_segment &&
        queue.discontinuity_sequence == segment.discontinuity_sequence &&
        segment.start < queue.segment_end) {
      queue.overlap_cutoff = queue.segment_end;
    }
    const std::shared_ptr<const manifest::Track>& selected_track =
        kind == fetch::StreamKind::kVideo ? video_track_ : audio_track_;
    const std::shared_ptr<const manifest::Track> media_track =
        selected_track != nullptr && selected_track->id == track_id
            ? selected_track
            : FindTrack(track_id);
    queue.segment_end = segment.End();
    queue.clip_end = penumbra::MediaTime::Unknown();
    if (media_track == selected_track && media_track != nullptr) {
      const PeriodBounds bounds =
          TrackPeriodBounds(*config_.presentation, media_track, std::nullopt);
      if (bounds.has_successor && bounds.end.has_value()) {
        queue.clip_end = *bounds.end;
        queue.segment_end = std::min(queue.segment_end, queue.clip_end);
      }
    }
    queue.awaiting_key =
        !queue.has_segment || !queue.segment_track.has_value() ||
        *queue.segment_track != track_id ||
        queue.discontinuity_sequence != segment.discontinuity_sequence;
    queue.discontinuity_sequence = segment.discontinuity_sequence;
    queue.segment_track = track_id;
    if (deliver_rendition_provenance_ || config_.evidence != nullptr) {
      segment_renditions_.at(static_cast<size_t>(kind)) =
          FindPublishedRendition(media_track, segment.discontinuity_sequence);
    }
    queue.has_segment = true;
    queue.segment_media.reset();
    queue.delivery_media.reset();
    BeginResync(kind, queue, media_track.get(), segment);
    if (media_track != nullptr) {
      timelines_.at(static_cast<size_t>(kind)) = media_track->timeline;
      const penumbra::TimeDelta duration =
          queue.segment_end.is_finite() && queue.segment_end > segment.start
              ? queue.segment_end - segment.start
              : segment.duration;
      std::optional<DeliveredMedia>& delivery =
          size.has_value() ? queue.segment_media : queue.delivery_media;
      delivery =
          DeliveredMedia{.type = PipelineTrack(kind) == kVideoPipelineTrack
                                     ? penumbra::StreamType::kVideo
                                     : penumbra::StreamType::kAudio,
                         .rendition_id = media_track->id.Value(),
                         .bitrate_bps = media_track->bandwidth_bps.value_or(
                             media_track->average_bandwidth_bps.value_or(0)),
                         .bytes = size.value_or(0),
                         .start = segment.start,
                         .duration = duration};
    }
    BeginDiscontinuityRebase(kind, media_track.get(), segment);
    const std::string_view extension = Extension(segment.uri);
    demux::Demuxer* demuxer = GetDemuxer(kind, probe, extension);
    if (demuxer == nullptr) {
      Fail(absl::UnimplementedError("adaptive media format is unsupported"));
      return nullptr;
    }
    demuxer->Reset(0);
    demuxer->SetSourceInfo(size, false);
    return demuxer;
  }

  void OnEndOfStream(fetch::StreamKind kind, uint64_t generation) override {
    if (closed_ || pending_seek_.has_value() ||
        generation < GenerationFloor(kind) || sink_ == nullptr) {
      return;
    }
    const auto keep_alive = shared_from_this();
    if ((applying_update_ != 0 || performing_seek_depth_ != 0) &&
        config_.presentation->protocol == manifest::Protocol::kDash) {
      awaiting_period_.at(static_cast<size_t>(kind)) = true;
      return;
    }
    if (AdvanceDashPeriod(kind)) {
      return;
    }
    EndStream(kind);
  }

  void EndStream(fetch::StreamKind kind) {
    Queue& queue = QueueFor(kind);
    queue.ended = true;
    Deliver(PipelineTrack(kind), queue);
    if (muxed_audio_ && kind == fetch::StreamKind::kVideo && !closed_) {
      audio_queue_.ended = true;
      Deliver(kAudioPipelineTrack, audio_queue_);
    }
    PublishTrackList();
  }

  bool AdvanceDashPeriod(fetch::StreamKind kind) {
    const auto slot = static_cast<size_t>(kind);
    awaiting_period_.at(slot) = false;
    if (config_.presentation->protocol != manifest::Protocol::kDash ||
        fetcher_ == nullptr) {
      return false;
    }
    const std::shared_ptr<const manifest::Track> current =
        kind == fetch::StreamKind::kVideo ? video_track_ : audio_track_;
    if (current == nullptr) {
      return false;
    }
    const auto& periods = config_.presentation->periods;
    const std::optional<size_t> first = FirstSuccessorIndex(current, slot);
    if (!first.has_value()) {
      return false;
    }
    if (const std::optional<Successor> next =
            FindSuccessor(kind, current, *first);
        next.has_value()) {
      orphan_period_end_.at(slot).reset();
      const std::optional<size_t> outgoing = OwnerIndex(current);
      continuous_handover_.at(slot) =
          outgoing.has_value() &&
          periods[next->index]->IsContinuousWith(periods[*outgoing]->id);
      EnterDashPeriod(kind, *periods[next->index], next->track);
      return true;
    }
    const bool dynamic =
        config_.presentation->type == manifest::PresentationType::kDynamic;
    awaiting_period_.at(slot) = dynamic;
    return dynamic;
  }

  struct Successor {
    size_t index = 0;
    std::shared_ptr<const manifest::Track> track;
  };

  std::optional<Successor> FindSuccessor(
      fetch::StreamKind kind,
      const std::shared_ptr<const manifest::Track>& current,
      size_t first) const {
    const auto& periods = config_.presentation->periods;
    const penumbra::StreamType type = kind == fetch::StreamKind::kVideo
                                          ? penumbra::StreamType::kVideo
                                          : penumbra::StreamType::kAudio;
    for (size_t index = first; index < periods.size(); ++index) {
      std::shared_ptr<const manifest::Track> next =
          TrackForPeriod(*periods[index], current, type);
      if (next != nullptr) {
        return Successor{.index = index, .track = std::move(next)};
      }
    }
    return std::nullopt;
  }

  void PublishSuccessor(fetch::StreamKind kind,
                        const std::shared_ptr<const manifest::Track>& current) {
    if (config_.presentation->protocol != manifest::Protocol::kDash ||
        fetcher_ == nullptr) {
      return;
    }
    std::optional<fetch::StreamSuccessor> successor;
    if (current != nullptr) {
      const std::optional<size_t> owner = OwnerIndex(current);
      if (owner.has_value()) {
        if (const std::optional<Successor> next =
                FindSuccessor(kind, current, *owner + 1);
            next.has_value()) {
          successor = fetch::StreamSuccessor{
              .track = next->track,
              .base_url =
                  StreamBaseUrl(kind, *next->track, config_.manifest_url),
              .start = config_.presentation->periods.at(next->index)->start};
        }
      }
    }
    fetcher_->SetSuccessor(kind, std::move(successor));
  }

  std::optional<size_t> FirstSuccessorIndex(
      const std::shared_ptr<const manifest::Track>& current,
      size_t slot) const {
    const auto& periods = config_.presentation->periods;
    if (const std::optional<size_t> owner = OwnerIndex(current);
        owner.has_value()) {
      return *owner + 1;
    }
    const std::optional<penumbra::MediaTime>& orphan_end =
        orphan_period_end_.at(slot);
    if (!orphan_end.has_value()) {
      return std::nullopt;
    }
    size_t first = 0;
    while (first < periods.size() && periods[first]->start < *orphan_end) {
      ++first;
    }
    return first;
  }

  void EnterDashPeriod(fetch::StreamKind kind, const manifest::Period& period,
                       const std::shared_ptr<const manifest::Track>& track) {
    const uint64_t epoch = seek_epoch_;
    RememberDeparture(kind);
    if (kind == fetch::StreamKind::kVideo) {
      automatic_video_track_ =
          manual_video_selection_
              ? TrackForPeriod(period, automatic_video_track_,
                               penumbra::StreamType::kVideo)
              : track;
      video_track_ = track;
    } else {
      audio_track_ = track;
    }
    if (kind == fetch::StreamKind::kVideo || video_track_ == nullptr) {
      active_position_ = std::max(active_position_, period.start);
    }
    ObservePlayhead();
    fixed_policy_->CrossPeriodBoundary(kind, QueueFor(kind).segment_end,
                                       period.start);
    RefreshRecoveryPeriods();
    const absl::Status status = Select(kind, track, period.start);
    if (closed_ || seek_epoch_ != epoch) {
      return;
    }
    if (!status.ok()) {
      Fail(status);
      return;
    }
    PublishTrackList();
  }

  void PublishTrackList() {
    if (closed_ || sink_ == nullptr || !tracks_announced_ ||
        (config_.presentation->protocol == manifest::Protocol::kDash &&
         HandoverPending())) {
      return;
    }
    SourceDescription description;
    RememberListedPeriod();
    AppendPublishedTracks(description);
    std::vector<std::string> signature = TrackListSignature(description);
    if (signature == announced_tracks_) {
      return;
    }
    announced_tracks_ = std::move(signature);
    sink_->OnTracksChanged(description.audio_tracks, description.video_tracks);
  }

  bool HandoverPending() {
    const manifest::Period* active = ActiveDashPeriod();
    const auto& periods = config_.presentation->periods;
    const std::array kinds = {fetch::StreamKind::kVideo,
                              fetch::StreamKind::kAudio};
    return std::ranges::any_of(kinds, [&](fetch::StreamKind kind) {
      const std::shared_ptr<const manifest::Track>& track =
          kind == fetch::StreamKind::kVideo ? video_track_ : audio_track_;
      if (track == nullptr || QueueFor(kind).ended) {
        return false;
      }
      const std::optional<size_t> owner = OwnerIndex(track);
      return !owner.has_value() || periods[*owner].get() != active;
    });
  }

  static std::vector<std::string> TrackListSignature(
      const SourceDescription& description) {
    std::vector<std::string> signature;
    signature.reserve(description.audio_tracks.size() +
                      description.video_tracks.size());
    for (const umbra::player::AudioTrack& track : description.audio_tracks) {
      signature.push_back(
          absl::StrCat("a:", track.id, track.enabled ? ":on" : ":off"));
    }
    for (const umbra::player::VideoTrack& track : description.video_tracks) {
      signature.push_back(
          absl::StrCat("v:", track.id, track.selected ? ":on" : ":off"));
    }
    return signature;
  }

  void ResumeAwaitingPeriods() {
    for (const fetch::StreamKind kind :
         {fetch::StreamKind::kVideo, fetch::StreamKind::kAudio}) {
      if (closed_ || !awaiting_period_.at(static_cast<size_t>(kind)) ||
          sink_ == nullptr) {
        continue;
      }
      const uint64_t epoch = seek_epoch_;
      if (!AdvanceDashPeriod(kind) && !closed_ && seek_epoch_ == epoch &&
          !awaiting_period_.at(static_cast<size_t>(kind))) {
        EndStream(kind);
      }
    }
  }

  void OnStreamError(fetch::StreamKind kind, uint64_t generation,
                     absl::Status status) override {
    if (!pending_seek_.has_value() && generation >= GenerationFloor(kind)) {
      Fail(status);
    }
  }

  void OnIndexResolved(
      fetch::StreamKind kind, const manifest::TrackId& track,
      const manifest::SegmentIndexProvider& provider) override {
    if (closed_ ||
        config_.presentation->protocol != manifest::Protocol::kDash ||
        !provider.is_resolved() || !provider.Location().has_value()) {
      return;
    }
    const auto& selected =
        kind == fetch::StreamKind::kVideo ? video_track_ : audio_track_;
    if (selected == nullptr || selected->id != track ||
        selected->segments.Location() != provider.Location()) {
      return;
    }
    const auto period = OwningPeriodId(selected);
    if (period.has_value()) {
      resolved_indexes_.at(static_cast<size_t>(kind)) = ResolvedIndex{
          .period = *period,
          .track = track,
          .provider = provider,
          .base_url = TrackBaseUrl(*selected, config_.manifest_url)};
    }
  }

  void OnDemuxStreams(fetch::StreamKind kind,
                      std::vector<penumbra::StreamInfo> streams) {
    if (closed_ || pending_seek_.has_value()) {
      return;
    }
    if (config_.text_observer != nullptr) {
      config_.text_observer->OnTextStreams(streams);
    }
    if (closed_ || pending_seek_.has_value()) {
      return;
    }
    if (kind == fetch::StreamKind::kVideo) {
      muxed_demux_id_.reset();
      retain_muxed_audio_ = HasSelectableMuxedAudio();
      video_kind_audio_only_ =
          (WantsMuxedAudio() || retain_muxed_audio_ ||
           audio_track_ == nullptr) &&
          !HasStreamOfType(streams, penumbra::StreamType::kVideo) &&
          HasStreamOfType(streams, penumbra::StreamType::kAudio);
    }
    for (auto& stream : streams) {
      RegisterDemuxStream(kind, std::move(stream));
    }
    replaced_container_.at(static_cast<size_t>(kind)) = false;
    MaybeOpen();
  }

  void RegisterDemuxStream(fetch::StreamKind kind,
                           penumbra::StreamInfo stream) {
    const uint32_t demux_track_id = stream.track_id;
    demux_stream_info_.at(static_cast<size_t>(kind))[demux_track_id] = stream;
    const penumbra::StreamType expected =
        PipelineTrack(kind) == kVideoPipelineTrack
            ? penumbra::StreamType::kVideo
            : penumbra::StreamType::kAudio;
    const penumbra::StreamType type = stream.type();
    demux_tracks_.at(static_cast<size_t>(kind))[demux_track_id] = type;
    if (kind == fetch::StreamKind::kVideo &&
        type == penumbra::StreamType::kAudio) {
      if (muxed_demux_id_.has_value() ||
          (type != expected && !WantsMuxedAudio() && !retain_muxed_audio_)) {
        return;
      }
      muxed_demux_id_ = demux_track_id;
      muxed_audio_ = type != expected && WantsMuxedAudio();
    } else if (type != expected) {
      return;
    }
    stream.track_id = PipelineTrack(type);
    if (replaced_container_.at(static_cast<size_t>(kind))) {
      demux_announced_.at(static_cast<size_t>(kind))[demux_track_id] =
          std::make_shared<const penumbra::StreamInfo>(stream);
    }
    if (type == penumbra::StreamType::kAudio &&
        (retain_muxed_audio_ ||
         (kind == fetch::StreamKind::kVideo && audio_track_ != nullptr &&
          audio_track_->IsMuxedAudio()))) {
      demux_announced_.at(static_cast<size_t>(kind))[demux_track_id] =
          std::make_shared<const penumbra::StreamInfo>(stream);
      if (retain_muxed_audio_ && kind == fetch::StreamKind::kVideo &&
          !muxed_audio_) {
        return;
      }
    }
    stream_info_.at(static_cast<size_t>(type)) = std::move(stream);
  }

  void OnDemuxSample(fetch::StreamKind kind, penumbra::EncodedSample sample) {
    if (closed_) {
      return;
    }
    const uint32_t demux_track_id = sample.track_id;
    if (sample.config_change != nullptr) {
      demux_announced_.at(static_cast<size_t>(kind))[demux_track_id] =
          sample.config_change;
    }
    if (pending_seek_.has_value() || dash_at_end_) {
      return;
    }
    const std::shared_ptr<const penumbra::StreamInfo> announced =
        Announced(kind, demux_track_id);
    const auto& track_map = demux_tracks_.at(static_cast<size_t>(kind));
    const auto found = track_map.find(sample.track_id);
    penumbra::StreamType type = penumbra::StreamType::kText;
    if (announced != nullptr) {
      type = announced->type();
    } else if (found != track_map.end()) {
      type = found->second;
    }
    const bool embedded_audio = kind == fetch::StreamKind::kVideo &&
                                type == penumbra::StreamType::kAudio;
    if ((embedded_audio && demux_track_id != muxed_demux_id_) ||
        (kind == fetch::StreamKind::kAudio &&
         (WantsMuxedAudio() || type == penumbra::StreamType::kVideo))) {
      return;
    }
    if (type == penumbra::StreamType::kText) {
      const std::optional<manifest::TimelineMapping> timeline =
          RebasedTimeline(kind, sample.pts, sample.dts, false);
      if (timeline.has_value()) {
        MapTimestamp(sample.pts, *timeline);
        MapTimestamp(sample.dts, *timeline);
      }
      const auto stream =
          demux_stream_info_.at(static_cast<size_t>(kind)).find(demux_track_id);
      if (stream != demux_stream_info_.at(static_cast<size_t>(kind)).end() &&
          config_.text_observer != nullptr) {
        config_.text_observer->OnTextSample(stream->second, std::move(sample));
      }
      return;
    }
    const std::shared_ptr<penumbra::Aes128Cipher>& cipher =
        sample_ciphers_.at(static_cast<size_t>(kind));
    if (cipher != nullptr && sample.encryption.has_value()) {
      const absl::Status decrypted = DecryptFragmentSample(*cipher, sample);
      if (!decrypted.ok()) {
        Fail(decrypted);
        return;
      }
    }
    const bool muxed =
        embedded_audio && PipelineTrack(kind) == kVideoPipelineTrack;
    QueueDemuxSample(kind, type, muxed, announced, std::move(sample));
  }

  void QueueDemuxSample(
      fetch::StreamKind kind, penumbra::StreamType type, bool muxed,
      const std::shared_ptr<const penumbra::StreamInfo>& announced,
      penumbra::EncodedSample sample) {
    const uint32_t demux_track_id = sample.track_id;
    const uint32_t id = PipelineTrack(type);
    if (id == 0) {
      return;
    }
    sample.track_id = id;
    Queue& queue = QueueFor(id);
    const std::optional<manifest::TimelineMapping> timeline = RebasedTimeline(
        kind, ContainerTimestamp(kind, demux_track_id, sample.pts),
        ContainerTimestamp(kind, demux_track_id, sample.dts), true);
    ReleaseTimedMetadata(kind);
    bool trimmed = false;
    if (timeline.has_value()) {
      MapTimestamp(sample.pts, *timeline);
      MapTimestamp(sample.dts, *timeline);
      trimmed = !TrimOverlap(type, muxed ? video_queue_ : queue, sample);
    }
    if (type == penumbra::StreamType::kVideo &&
        !AcceptVideoSample(queue, sample, trimmed)) {
      return;
    }
    if (type == penumbra::StreamType::kVideo && !trimmed &&
        queue.resync.has_value() &&
        HoldForResync(queue, kind, demux_track_id, announced, sample)) {
      return;
    }
    if (muxed && retain_muxed_audio_) {
      PrepareMuxedAudio(sample, announced, trimmed);
      if (!muxed_audio_) {
        return;
      }
    } else {
      sample.config_change =
          ConfigurationInEffect(kind, type, demux_track_id, id, announced);
    }
    continuous_handover_.at(static_cast<size_t>(kind)) = false;
    if (trimmed ||
        (type == penumbra::StreamType::kAudio && audio_join_.has_value() &&
         !AudioStartsAtOrAfter(sample, *audio_join_))) {
      return;
    }
    if (type == penumbra::StreamType::kAudio) {
      audio_join_.reset();
    }
    Enqueue(queue, std::move(sample), kind);
    Deliver(id, queue);
  }

  void BeginResync(fetch::StreamKind kind, Queue& queue,
                   const manifest::Track* track,
                   const manifest::Segment& segment) {
    queue.resync.reset();
    if (kind != fetch::StreamKind::kVideo) {
      return;
    }
    const std::optional<penumbra::MediaTime> joined =
        std::exchange(resync_target_, std::nullopt);
    if (!joined.has_value()) {
      return;
    }
    const penumbra::MediaTime target = *joined;
    const auto* extension =
        track == nullptr
            ? nullptr
            : std::get_if<manifest::DashTrackExtension>(&track->extension);
    if (extension == nullptr || extension->resyncs.empty() ||
        target < segment.start || target >= segment.End() ||
        (config_.settings.has_value() &&
         !config_.settings->Get(settings::kDashLlResyncEnabled))) {
      return;
    }
    const std::optional<penumbra::MediaTime> point =
        manifest::DashResyncPoint(*extension, segment.start, target);
    if (point.has_value()) {
      queue.resync = ResyncHold{.point = *point,
                                .position = target,
                                .kind = kind,
                                .demux_track_id = 0,
                                .announced = nullptr,
                                .samples = {}};
    }
  }

  bool HoldForResync(
      Queue& queue, fetch::StreamKind kind, uint32_t demux_track_id,
      const std::shared_ptr<const penumbra::StreamInfo>& announced,
      penumbra::EncodedSample& sample) {
    if (!queue.resync.has_value()) {
      return false;
    }
    ResyncHold& hold = *queue.resync;
    const std::optional<penumbra::MediaTime> time =
        sample.pts.is_known()
            ? penumbra::ToMediaTime(sample.pts, penumbra::Rounding::kNearest)
            : std::nullopt;
    if (!time.has_value() || !time->is_finite()) {
      FlushResync(queue);
      return false;
    }
    if (sample.key_frame && *time >= hold.point && *time <= hold.position) {
      for (const penumbra::EncodedSample& dropped : hold.samples) {
        sample.discontinuity = sample.discontinuity || dropped.discontinuity;
      }
      queue.resync.reset();
      return false;
    }
    if (*time > hold.position) {
      FlushResync(queue);
      return false;
    }
    hold.kind = kind;
    hold.demux_track_id = demux_track_id;
    hold.announced = announced;
    hold.samples.push_back(std::move(sample));
    return true;
  }

  void FlushResync(Queue& queue) {
    if (!queue.resync.has_value()) {
      return;
    }
    ResyncHold hold = *std::move(queue.resync);
    queue.resync.reset();
    const uint32_t id = PipelineTrack(penumbra::StreamType::kVideo);
    for (penumbra::EncodedSample& sample : hold.samples) {
      sample.config_change =
          ConfigurationInEffect(hold.kind, penumbra::StreamType::kVideo,
                                hold.demux_track_id, id, hold.announced);
      continuous_handover_.at(static_cast<size_t>(hold.kind)) = false;
      Enqueue(queue, std::move(sample), hold.kind);
    }
    if (!hold.samples.empty()) {
      Deliver(id, queue);
    }
  }

  void PrepareMuxedAudio(
      penumbra::EncodedSample& sample,
      const std::shared_ptr<const penumbra::StreamInfo>& announced,
      bool trimmed) {
    if (announced != muxed_announcement_) {
      muxed_announcement_ = announced;
      if (announced != nullptr) {
        auto config = std::make_shared<penumbra::StreamInfo>(*announced);
        config->track_id = kAudioPipelineTrack;
        muxed_config_ = std::move(config);
      }
    }
    sample.config_change = muxed_config_;
    if (!trimmed) {
      RetainMuxedAudio(sample);
    }
  }

  static void NoteStreamedSample(Queue& queue,
                                 const penumbra::EncodedSample& sample) {
    const std::optional<penumbra::TimeDelta> duration =
        penumbra::ToTimeDelta(sample.duration, penumbra::Rounding::kNearest);
    if (duration.has_value()) {
      queue.streamed_duration = queue.streamed_duration + *duration;
    }
    const std::optional<penumbra::MediaTime> end = SampleEnd(sample);
    if (end.has_value() &&
        (!queue.streamed_end.is_finite() || *end > queue.streamed_end)) {
      queue.streamed_end = *end;
    }
  }

  void Enqueue(Queue& queue, penumbra::EncodedSample sample,
               std::optional<fetch::StreamKind> kind) {
    UpdateBuffered(queue.buffered, sample);
    if (queue.hold_delivery) {
      NoteStreamedSample(queue, sample);
    }
    if (queue.segment_media.has_value()) {
      queue.deliveries.emplace_back(queue.queued_samples,
                                    *std::move(queue.segment_media));
      queue.segment_media.reset();
    }
    ++queue.queued_samples;
    NoteRendition(kind, sample.track_id, queue);
    queue.samples.push_back(std::move(sample));
  }

  struct RenditionRun {
    std::shared_ptr<const SampleRendition> rendition;
    size_t count;
  };

  void NoteRendition(std::optional<fetch::StreamKind> kind, uint32_t track_id,
                     Queue& queue) {
    if (!deliver_rendition_provenance_ && config_.evidence == nullptr) {
      return;
    }
    const auto published =
        kind.has_value() && PipelineTrack(*kind) == track_id
            ? segment_renditions_.at(static_cast<size_t>(*kind))
            : nullptr;
    if (!queue.runs.empty() && queue.runs.back().rendition == published) {
      ++queue.runs.back().count;
      return;
    }
    queue.runs.push_back({.rendition = published, .count = 1});
  }

  [[nodiscard]] std::shared_ptr<const SampleRendition> FindPublishedRendition(
      const std::shared_ptr<const manifest::Track>& track,
      int64_t discontinuity_sequence) const {
    if (track == nullptr) {
      return nullptr;
    }
    const manifest::Period* period = RenditionPeriod(track);
    if (period == nullptr) {
      const auto first = std::ranges::find_if(
          config_.presentation->periods, [](const auto& candidate) {
            return !candidate->switching_sets.empty();
          });
      if (first == config_.presentation->periods.end()) {
        return nullptr;
      }
      period = first->get();
    }
    const int64_t period_number =
        config_.presentation->protocol == manifest::Protocol::kDash
            ? period->start.InMicroseconds()
            : discontinuity_sequence;
    int64_t index = 0;
    for (const auto& set : period->switching_sets) {
      if (set->type != track->type()) {
        continue;
      }
      for (const auto& candidate : set->tracks) {
        if (candidate == nullptr) {
          continue;
        }
        if (candidate->id == track->id) {
          return std::make_shared<const SampleRendition>(
              SampleRendition{.id = candidate->id.Value(),
                              .index = index,
                              .bitrate = candidate->bandwidth_bps.value_or(0),
                              .period = period_number});
        }
        ++index;
      }
    }
    return nullptr;
  }

  void RecordRendition(uint32_t track_id, Queue& queue,
                       const std::shared_ptr<const SampleRendition>& rendition,
                       int64_t time_us) const {
    if (queue.evidence_ticket == queue.ticket &&
        queue.evidence_rendition != nullptr &&
        queue.evidence_rendition->SameVariant(*rendition) &&
        queue.evidence_time_us <= time_us) {
      return;
    }
    queue.evidence_ticket = queue.ticket;
    queue.evidence_rendition = rendition;
    queue.evidence_time_us = time_us;
    config_.evidence->Record(observability::RenditionEvidence(
        queue.ticket, track_id, time_us, rendition->index, rendition->bitrate));
  }

  static int64_t RenditionTime(const penumbra::EncodedSample& sample) {
    const auto time =
        penumbra::ToMediaTime(sample.pts.is_known() ? sample.pts : sample.dts,
                              penumbra::Rounding::kNearest);
    return time.has_value() && time->is_finite() ? time->InMicroseconds()
                                                 : penumbra::kEvidenceUnknown;
  }

  [[nodiscard]] std::shared_ptr<const penumbra::StreamInfo> Announced(
      fetch::StreamKind kind, uint32_t demux_track_id) const {
    const auto& announcements = demux_announced_.at(static_cast<size_t>(kind));
    const auto announcement = announcements.find(demux_track_id);
    return announcement == announcements.end() ? nullptr : announcement->second;
  }

  std::shared_ptr<const penumbra::StreamInfo> ConfigurationInEffect(
      fetch::StreamKind kind, penumbra::StreamType type,
      uint32_t demux_track_id, uint32_t id,
      const std::shared_ptr<const penumbra::StreamInfo>& announced) {
    std::shared_ptr<const penumbra::StreamInfo>& effective =
        effective_config_.at(static_cast<size_t>(type));
    std::shared_ptr<const penumbra::StreamInfo>& applied =
        applied_announcement_.at(static_cast<size_t>(type));
    if (announced != nullptr && applied != announced) {
      applied = announced;
      auto updated = std::make_shared<penumbra::StreamInfo>(*announced);
      demux_tracks_.at(static_cast<size_t>(kind))[demux_track_id] = type;
      updated->track_id = id;
      std::optional<penumbra::StreamInfo>& delivered =
          delivered_config_.at(static_cast<size_t>(type));
      const bool continuous =
          continuous_handover_.at(static_cast<size_t>(kind));
      if (!delivered.has_value() ||
          !(SameStreamConfiguration(*delivered, *updated) ||
            (continuous &&
             ContinuousStreamConfiguration(*delivered, *updated)))) {
        delivered = *updated;
        effective = std::move(updated);
      }
    }
    if (effective == nullptr) {
      const std::optional<penumbra::StreamInfo>& delivered =
          delivered_config_.at(static_cast<size_t>(type));
      if (delivered.has_value()) {
        effective = std::make_shared<const penumbra::StreamInfo>(*delivered);
      }
    }
    return effective;
  }

  static bool AcceptVideoSample(Queue& queue, penumbra::EncodedSample& sample,
                                bool trimmed) {
    if (queue.awaiting_key) {
      if (trimmed || !sample.key_frame) {
        queue.dropped_discontinuity |= sample.discontinuity;
        return false;
      }
      queue.awaiting_key = false;
    }
    if (queue.dropped_discontinuity) {
      sample.discontinuity = true;
      queue.dropped_discontinuity = false;
    }
    return true;
  }

  void OnDemuxTimedMetadata(fetch::StreamKind kind,
                            demux::TimedMetadataItem item) {
    if (closed_ || pending_seek_.has_value() ||
        config_.text_observer == nullptr) {
      return;
    }
    std::vector<demux::TimedMetadataItem>& held =
        held_metadata_.at(static_cast<size_t>(kind));
    if (!AwaitsShift(kind)) {
      DeliverTimedMetadata(kind, std::move(item));
    } else if (held.size() < kMaxHeldTimedMetadata) {
      held.push_back(std::move(item));
    }
  }

  bool AwaitsShift(fetch::StreamKind kind) const {
    const DiscontinuityRebase& rebase = rebases_.at(static_cast<size_t>(kind));
    return timelines_.at(static_cast<size_t>(kind)).has_value() &&
           (rebase.pending || rebase.measuring);
  }

  void DeliverTimedMetadata(fetch::StreamKind kind,
                            demux::TimedMetadataItem item) {
    const std::optional<manifest::TimelineMapping> timeline =
        RebasedTimeline(kind, item.time, penumbra::Timestamp{}, false);
    if (timeline.has_value()) {
      MapTimestamp(item.time, *timeline);
    }
    config_.text_observer->OnTimedMetadata(std::move(item));
  }

  void ReleaseTimedMetadata(fetch::StreamKind kind) {
    if (AwaitsShift(kind)) {
      return;
    }
    for (demux::TimedMetadataItem& item :
         std::exchange(held_metadata_.at(static_cast<size_t>(kind)), {})) {
      DeliverTimedMetadata(kind, std::move(item));
    }
  }

  void OnDemuxProducerReference(fetch::StreamKind kind,
                                const demux::ProducerReferenceTime& reference) {
    if (closed_ || !opened_ || pending_seek_.has_value() || sink_ == nullptr) {
      return;
    }
    const std::optional<std::int64_t> wall_clock =
        NtpToUnixMicroseconds(reference.ntp_timestamp);
    if (!wall_clock.has_value()) {
      return;
    }
    penumbra::Timestamp time = reference.media_time;
    const std::optional<manifest::TimelineMapping> timeline =
        RebasedTimeline(kind, time, penumbra::Timestamp{}, false);
    if (timeline.has_value()) {
      MapTimestamp(time, *timeline);
    }
    const std::optional<penumbra::MediaTime> presentation =
        penumbra::ToMediaTime(time, penumbra::Rounding::kNearest);
    if (!presentation.has_value()) {
      return;
    }
    sink_->OnProducerReference(ProducerReference{
        .presentation_time = *presentation, .wall_clock_unix_us = *wall_clock});
  }

  static bool TrimOverlap(penumbra::StreamType type, const Queue& queue,
                          penumbra::EncodedSample& sample) {
    if (!sample.pts.is_known()) {
      return true;
    }
    const std::optional<penumbra::MediaTime> sample_time =
        penumbra::ToMediaTime(sample.pts, penumbra::Rounding::kNearest);
    if (queue.clip_end.is_finite() && sample_time.has_value() &&
        *sample_time >= queue.clip_end) {
      return false;
    }
    if (!queue.overlap_cutoff.is_finite()) {
      return true;
    }
    if (!sample_time.has_value() || *sample_time >= queue.overlap_cutoff) {
      return true;
    }
    if (type != penumbra::StreamType::kAudio || !sample.duration.is_known()) {
      return false;
    }
    const std::optional<penumbra::TimeDelta> duration =
        penumbra::ToTimeDelta(sample.duration, penumbra::Rounding::kNearest);
    if (!duration.has_value() ||
        *sample_time + *duration <= queue.overlap_cutoff) {
      return false;
    }
    const penumbra::TimeDelta trim = queue.overlap_cutoff - *sample_time;
    const std::optional<penumbra::Timestamp> trim_timestamp =
        penumbra::ToTimestamp(trim, sample.pts.time_base,
                              penumbra::Rounding::kUp);
    if (trim_timestamp.has_value()) {
      sample.trim_start = *trim_timestamp;
    }
    return true;
  }

  static std::optional<penumbra::MediaTime> SampleEnd(
      const penumbra::EncodedSample& sample) {
    if (!sample.pts.is_known()) {
      return std::nullopt;
    }
    const std::optional<penumbra::MediaTime> start =
        penumbra::ToMediaTime(sample.pts, penumbra::Rounding::kNearest);
    const std::optional<penumbra::TimeDelta> duration =
        penumbra::ToTimeDelta(sample.duration, penumbra::Rounding::kNearest);
    if (!start.has_value() || !duration.has_value()) {
      return std::nullopt;
    }
    return *start + *duration;
  }

  static void AddBufferedRange(std::vector<BufferedRange>& ranges,
                               penumbra::MediaTime start,
                               penumbra::MediaTime end) {
    if (!start.is_finite() || !end.is_finite() || end < start) {
      return;
    }
    const auto first = std::ranges::lower_bound(
        ranges, start - kBufferedGapTolerance, {}, &BufferedRange::end);
    const auto last = std::ranges::upper_bound(first, ranges.end(),
                                               end + kBufferedGapTolerance, {},
                                               &BufferedRange::start);
    if (first == last) {
      ranges.insert(first, BufferedRange{.start = start, .end = end});
      return;
    }
    const BufferedRange merged{.start = std::min(start, first->start),
                               .end = std::max(end, std::prev(last)->end)};
    *first = merged;
    ranges.erase(std::next(first), last);
  }

  static void UpdateBuffered(std::vector<BufferedRange>& ranges,
                             const penumbra::EncodedSample& sample) {
    const std::optional<penumbra::MediaTime> end = SampleEnd(sample);
    const std::optional<penumbra::MediaTime> start =
        sample.pts.is_known()
            ? penumbra::ToMediaTime(sample.pts, penumbra::Rounding::kNearest)
            : std::nullopt;
    if (start.has_value() && end.has_value()) {
      AddBufferedRange(ranges, *start, *end);
    }
  }

 private:
  struct DiscontinuityRebase {
    std::int64_t sequence = 0;
    penumbra::MediaTime target = penumbra::MediaTime::Zero();
    penumbra::TimeDelta shift = penumbra::TimeDelta::Zero();
    bool pending = false;
    bool measuring = false;
  };

  struct SharedRebase {
    std::optional<std::int64_t> anchor;
    std::optional<penumbra::TimeDelta> anchor_shift;
    std::map<std::int64_t, penumbra::TimeDelta> shifts;
  };

  struct ResyncHold {
    penumbra::MediaTime point;
    penumbra::MediaTime position;
    fetch::StreamKind kind = fetch::StreamKind::kVideo;
    uint32_t demux_track_id = 0;
    std::shared_ptr<const penumbra::StreamInfo> announced;
    std::vector<penumbra::EncodedSample> samples;
  };

  struct Queue {
    std::deque<penumbra::EncodedSample> samples;
    std::optional<ResyncHold> resync;
    penumbra::SeekTicket ticket = 0;
    size_t grant = 0;
    bool delivering = false;
    std::vector<BufferedRange> buffered;
    std::vector<BufferedRange> delivered;
    penumbra::MediaTime segment_end = penumbra::MediaTime::Unknown();
    penumbra::MediaTime overlap_cutoff = penumbra::MediaTime::Unknown();
    penumbra::MediaTime clip_end = penumbra::MediaTime::Unknown();
    std::int64_t discontinuity_sequence = 0;
    std::optional<manifest::TrackId> segment_track;
    std::deque<RenditionRun> runs;
    penumbra::SeekTicket evidence_ticket = 0;
    std::shared_ptr<const SampleRendition> evidence_rendition;
    int64_t evidence_time_us = penumbra::kEvidenceUnknown;
    bool has_segment = false;
    bool awaiting_key = false;
    bool dropped_discontinuity = false;
    bool ended = false;
    bool eos_sent = false;
    std::optional<DeliveredMedia> segment_media;
    std::optional<DeliveredMedia> delivery_media;
    penumbra::MediaTime streamed_end = penumbra::MediaTime::Unknown();
    penumbra::TimeDelta streamed_duration = penumbra::TimeDelta::Zero();
    bool hold_delivery = false;
    std::deque<std::pair<uint64_t, DeliveredMedia>> deliveries;
    uint64_t queued_samples = 0;
    uint64_t sent_samples = 0;
  };

  std::optional<size_t> OwnerIndex(
      const std::shared_ptr<const manifest::Track>& track) const {
    const auto& periods = config_.presentation->periods;
    for (size_t index = 0; index < periods.size(); ++index) {
      if (std::ranges::any_of(periods[index]->switching_sets,
                              [&](const auto& set) {
                                return std::ranges::find(set->tracks, track) !=
                                       set->tracks.end();
                              })) {
        return index;
      }
    }
    return std::nullopt;
  }

  const manifest::Period* OwningPeriod(
      const std::shared_ptr<const manifest::Track>& track) const {
    if (track == nullptr) {
      return nullptr;
    }
    const std::optional<size_t> index = OwnerIndex(track);
    return index.has_value() ? config_.presentation->periods.at(*index).get()
                             : nullptr;
  }

  void RefreshRecoveryPeriods() {
    if (recovery_provider_ == nullptr ||
        config_.presentation->protocol != manifest::Protocol::kDash) {
      return;
    }
    for (const fetch::StreamKind kind :
         {fetch::StreamKind::kVideo, fetch::StreamKind::kAudio}) {
      const manifest::Period* period = OwningPeriod(
          kind == fetch::StreamKind::kVideo ? video_track_ : audio_track_);
      recovery_provider_->SetActivePeriod(
          kind, period != nullptr ? period : ActiveDashPeriod());
    }
  }

  std::optional<penumbra::MediaTime> LiveEdge(
      const manifest::Presentation& presentation) const {
    if (presentation.protocol != manifest::Protocol::kDash ||
        presentation.type != manifest::PresentationType::kDynamic ||
        !presentation.live.has_value() ||
        !presentation.live->availability_start_time.has_value()) {
      return std::nullopt;
    }
    const absl::Time now =
        config_.wall_clock == nullptr ? absl::Now() : config_.wall_clock();
    const absl::Duration elapsed =
        now + utc_offset_ - *presentation.live->availability_start_time;
    return penumbra::MediaTime::FromMicroseconds(
        absl::ToInt64Microseconds(elapsed));
  }

  PeriodBounds BoundsOf(
      const manifest::Presentation& presentation,
      const std::shared_ptr<const manifest::Track>& track) const {
    return TrackPeriodBounds(presentation, track, LiveEdge(presentation));
  }

  const manifest::Period* ActiveDashPeriod() const {
    return config_.presentation->protocol == manifest::Protocol::kDash
               ? config_.presentation->FindPeriod(active_position_)
               : nullptr;
  }

  bool IsDashEnd(penumbra::MediaTime position) const {
    return config_.presentation->protocol == manifest::Protocol::kDash &&
           config_.presentation->type == manifest::PresentationType::kStatic &&
           config_.presentation->duration.is_finite() &&
           position == penumbra::MediaTime::FromMicroseconds(
                           config_.presentation->duration.InMicroseconds());
  }

  const manifest::SwitchingSet* OwningSet(
      const std::shared_ptr<const manifest::Track>& track) const {
    if (track == nullptr) {
      return nullptr;
    }
    for (const auto& period : config_.presentation->periods) {
      for (const auto& set : period->switching_sets) {
        for (const auto& candidate : set->tracks) {
          if (candidate == track) {
            return set.get();
          }
        }
      }
    }
    return nullptr;
  }

  void RememberAudioPreference(
      const std::shared_ptr<const manifest::Track>& track) {
    const manifest::SwitchingSet* set = OwningSet(track);
    if (set != nullptr) {
      audio_language_ = set->language;
      audio_roles_ = set->roles;
      audio_set_id_ = set->id;
    }
  }

  static bool MatchesAudioMetadata(const manifest::SwitchingSet& set,
                                   const std::string& language,
                                   const std::vector<manifest::Role>& roles,
                                   bool exact_roles) {
    if (set.type != penumbra::StreamType::kAudio || set.tracks.empty() ||
        (!language.empty() &&
         !absl::EqualsIgnoreCase(set.language, language))) {
      return false;
    }
    return roles.empty() ||
           ((!exact_roles || std::ranges::all_of(set.roles,
                                                 [&roles](manifest::Role role) {
                                                   return std::ranges::find(
                                                              roles, role) !=
                                                          roles.end();
                                                 })) &&
            std::ranges::all_of(roles, [&set](manifest::Role role) {
              return HasRole(set, role);
            }));
  }

  const manifest::SwitchingSet* MatchingAudioSet(
      const manifest::Period& period, const std::string& language,
      const std::vector<manifest::Role>& roles) const {
    const manifest::SwitchingSet* selected_set = nullptr;
    for (const bool exact_roles : {true, false}) {
      for (const auto& set : period.switching_sets) {
        if (MatchesAudioMetadata(*set, language, roles, exact_roles) &&
            (selected_set == nullptr ||
             (audio_set_id_.has_value() && set->id == *audio_set_id_))) {
          selected_set = set.get();
        }
      }
      if (selected_set != nullptr) {
        return selected_set;
      }
    }
    if (language.empty()) {
      return nullptr;
    }
    for (const auto& set : period.switching_sets) {
      if (set->type == penumbra::StreamType::kAudio &&
          absl::EqualsIgnoreCase(set->language, language) &&
          !set->tracks.empty() &&
          (selected_set == nullptr ||
           (audio_set_id_.has_value() && set->id == *audio_set_id_))) {
        selected_set = set.get();
      }
    }
    return selected_set;
  }

  static const manifest::SwitchingSet* MatchingIdentitySet(
      const manifest::Period& period,
      const std::shared_ptr<const manifest::Track>& current,
      const manifest::SwitchingSet* current_set, penumbra::StreamType type) {
    if (current_set != nullptr) {
      const manifest::SwitchingSet* matching =
          period.FindSwitchingSet(current_set->id);
      if (matching != nullptr && matching->type == type &&
          !matching->tracks.empty()) {
        return matching;
      }
    }
    if (current != nullptr) {
      for (const auto& set : period.switching_sets) {
        if (set->type == type && set->FindTrack(current->id) != nullptr) {
          return set.get();
        }
      }
    }
    return nullptr;
  }

  static const manifest::SwitchingSet* FirstPlayableSet(
      const manifest::Period& period, penumbra::StreamType type) {
    for (const auto& set : period.switching_sets) {
      if (set->type == type && !set->tracks.empty()) {
        return set.get();
      }
    }
    return nullptr;
  }

  std::shared_ptr<const manifest::Track> TrackForPeriod(
      const manifest::Period& period,
      const std::shared_ptr<const manifest::Track>& current,
      penumbra::StreamType type) const {
    if (const auto& remembered = listed_selection_.at(StreamSlot(type));
        remembered.has_value() && remembered->chosen &&
        remembered->period == period.id) {
      if (auto chosen = PeriodTrack(period, type, remembered->track);
          chosen != nullptr) {
        return chosen;
      }
    }
    const manifest::SwitchingSet* current_set = OwningSet(current);
    const auto* preference_set =
        audio_set_id_.has_value() ? nullptr : current_set;
    const auto& language =
        preference_set == nullptr ? audio_language_ : preference_set->language;
    const auto& roles =
        preference_set == nullptr ? audio_roles_ : preference_set->roles;
    const bool audio_metadata_available =
        type == penumbra::StreamType::kAudio &&
        (!language.empty() || !roles.empty());
    const manifest::SwitchingSet* selected_set =
        audio_metadata_available
            ? MatchingAudioSet(period, language, roles)
            : MatchingIdentitySet(period, current, current_set, type);
    if (selected_set == nullptr) {
      selected_set = FirstPlayableSet(period, type);
    }
    if (selected_set == nullptr) {
      return nullptr;
    }
    if (current != nullptr) {
      const auto found =
          std::ranges::find(selected_set->tracks, current->id,
                            [](const auto& track) { return track->id; });
      if (found != selected_set->tracks.end()) {
        return *found;
      }
    }
    return selected_set->tracks.front();
  }

  absl::Status Select(
      fetch::StreamKind kind,
      const std::shared_ptr<const manifest::Track>& track,
      std::optional<penumbra::MediaTime> period_start = std::nullopt,
      fetch::SwitchMode mode = fetch::SwitchMode::kAfterInFlight) {
    if (const absl::Status plays = CheckOutputMode(kind, track); !plays.ok()) {
      return plays;
    }
    const auto fetcher = fetcher_;
    const auto recovery = recovery_;
    const auto recovery_target = recovery_target_;
    if (!CachedIndexMatches(kind, track, *track, config_.manifest_url)) {
      resolved_indexes_.at(static_cast<size_t>(kind)).reset();
    }
    fetch::StreamSelection selection;
    selection.track = track;
    selection.base_url = TrackBaseUrl(*track, config_.manifest_url);
    selection.dynamic =
        config_.presentation->type == manifest::PresentationType::kDynamic;
    const PeriodBounds bounds = BoundsOf(*config_.presentation, track);
    selection.period_end = bounds.end;
    selection.period_closed = bounds.closed;
    selection.period_start = period_start;
    absl::Status status =
        recovery == nullptr
            ? fetcher->SelectTrack(kind, std::move(selection), mode)
            : recovery->SelectTrack(kind, selection, mode);
    if (status.ok() && !closed_ && fetcher_ == fetcher) {
      PublishSuccessor(kind, track);
    }
    return status;
  }

  std::shared_ptr<const manifest::Track> FindTrack(
      const manifest::TrackId& id) const {
    if (const manifest::Period* period = ActiveDashPeriod();
        period != nullptr) {
      if (const manifest::Track* track = period->FindTrack(id);
          track != nullptr) {
        for (const auto& set : period->switching_sets) {
          for (const auto& candidate : set->tracks) {
            if (candidate.get() == track) {
              return candidate;
            }
          }
        }
      }
    }
    for (const auto& period : config_.presentation->periods) {
      for (const auto& set : period->switching_sets) {
        for (const auto& track : set->tracks) {
          if (track->id == id) {
            return track;
          }
        }
      }
    }
    return nullptr;
  }

  demux::Demuxer* GetDemuxer(fetch::StreamKind kind,
                             const penumbra::SharedBytes& bytes,
                             std::string_view extension) {
    const auto index = static_cast<size_t>(kind);
    if (kind == fetch::StreamKind::kAudio &&
        std::exchange(reset_audio_demuxer_, false)) {
      DropDemuxer(kind);
    }
    if (demuxers_.at(index) != nullptr) {
      return demuxers_.at(index).get();
    }
    ts_demuxers_.at(index) = nullptr;
    packed_demuxers_.at(index) = nullptr;
    mp4_demuxers_.at(index) = nullptr;
    matroska_demuxers_.at(index) = nullptr;
    sample_ciphers_.at(index).reset();
    if (IsEbml(bytes)) {
      outputs_.at(index) = std::make_unique<OutputAdapter>(this, kind);
      auto matroska =
          std::make_unique<demux::MatroskaDemuxer>(*outputs_.at(index));
      matroska_demuxers_.at(index) = matroska.get();
      demuxers_.at(index) = std::move(matroska);
      return demuxers_.at(index).get();
    }
    if (ExtensionIs(extension, "ts") || IsTransportStream(bytes)) {
      outputs_.at(index) = std::make_unique<OutputAdapter>(this, kind);
      auto ts = std::make_unique<demux::TsDemuxer>(
          *outputs_.at(index), demux::TsDemuxerOptions{.program_number = 0,
                                                       .extract_captions = true,
                                                       .probe_duration = false,
                                                       .start_at_zero = false});
      ts_demuxers_.at(index) = ts.get();
      demuxers_.at(index) = std::move(ts);
      keeps_streams_.at(index) = true;
      return demuxers_.at(index).get();
    }
    std::optional<demux::PackedAudioKind> packed_audio_kind;
    if (ExtensionIs(extension, "aac") || ExtensionIs(extension, "adts")) {
      packed_audio_kind = demux::PackedAudioKind::kAdts;
    } else if (ExtensionIs(extension, "mp3")) {
      packed_audio_kind = demux::PackedAudioKind::kMp3;
    } else if (ExtensionIs(extension, "ac3")) {
      packed_audio_kind = demux::PackedAudioKind::kAc3;
    } else if (ExtensionIs(extension, "ec3") ||
               ExtensionIs(extension, "eac3")) {
      packed_audio_kind = demux::PackedAudioKind::kEac3;
    }
    if (!packed_audio_kind.has_value()) {
      packed_audio_kind = ProbePackedAudio(bytes);
    }
    if (packed_audio_kind.has_value()) {
      outputs_.at(index) = std::make_unique<OutputAdapter>(this, kind);
      std::unique_ptr<demux::PackedAudioDemuxer> packed;
      switch (*packed_audio_kind) {
        case demux::PackedAudioKind::kAdts:
          packed = std::make_unique<demux::AdtsDemuxer>(*outputs_.at(index));
          break;
        case demux::PackedAudioKind::kMp3:
          packed = std::make_unique<demux::Mp3Demuxer>(*outputs_.at(index));
          break;
        case demux::PackedAudioKind::kAc3:
          packed = std::make_unique<demux::Ac3Demuxer>(*outputs_.at(index));
          break;
        case demux::PackedAudioKind::kEac3:
          packed = std::make_unique<demux::Eac3Demuxer>(*outputs_.at(index));
          break;
      }
      packed_demuxers_.at(index) = packed.get();
      demuxers_.at(index) = std::move(packed);
      return demuxers_.at(index).get();
    }
    if (ExtensionIs(extension, "mp4") || ExtensionIs(extension, "m4s") ||
        ExtensionIs(extension, "m4v") || ExtensionIs(extension, "m4a") ||
        ExtensionIs(extension, "cmfv") || ExtensionIs(extension, "cmfa") ||
        extension.empty()) {
      outputs_.at(index) = std::make_unique<OutputAdapter>(this, kind);
      auto mp4 = std::make_unique<demux::Mp4Demuxer>(*outputs_.at(index));
      mp4_demuxers_.at(index) = mp4.get();
      demuxers_.at(index) = std::move(mp4);
      return demuxers_.at(index).get();
    }
    return nullptr;
  }

  void DropDemuxer(fetch::StreamKind kind) {
    const auto index = static_cast<size_t>(kind);
    demuxers_.at(index).reset();
    outputs_.at(index).reset();
    keeps_streams_.at(index) = false;
    demux_announced_.at(index).clear();
    demux_tracks_.at(index).clear();
    demux_stream_info_.at(index).clear();
  }

  void DropDemuxerOfAnotherContainer(fetch::StreamKind kind,
                                     const penumbra::SharedBytes& init) {
    const auto index = static_cast<size_t>(kind);
    const demux::Demuxer* current = demuxers_.at(index).get();
    if (current == nullptr ||
        (matroska_demuxers_.at(index) == current) == IsEbml(init)) {
      return;
    }
    DropDemuxer(kind);
    replaced_container_.at(index) = true;
  }

  static bool IsEbml(const penumbra::SharedBytes& bytes) {
    const auto data = bytes.span();
    return data.size() >= size_t{4} &&
           data[0] == static_cast<uint8_t>(demux::kIdEbml >> 24U) &&
           data[1] == static_cast<uint8_t>(demux::kIdEbml >> 16U) &&
           data[2] == static_cast<uint8_t>(demux::kIdEbml >> 8U) &&
           data[3] == static_cast<uint8_t>(demux::kIdEbml);
  }

  static std::string_view Extension(const std::string& uri) {
    const size_t query = uri.find_first_of("?#");
    const size_t end = query == std::string::npos ? uri.size() : query;
    const size_t dot = uri.rfind('.', end);
    const size_t slash = uri.rfind('/', end);
    return dot == std::string::npos ||
                   (slash != std::string::npos && dot < slash)
               ? std::string_view{}
               : std::string_view(uri).substr(dot + 1, end - dot - 1);
  }

  static bool ExtensionIs(std::string_view extension,
                          std::string_view expected) {
    if (extension.size() != expected.size()) {
      return false;
    }
    return std::equal(extension.begin(), extension.end(), expected.begin(),
                      [](char left, char right) {
                        if (left >= 'A' && left <= 'Z') {
                          left = static_cast<char>(left - 'A' + 'a');
                        }
                        return left == right;
                      });
  }

  static std::optional<demux::PackedAudioKind> ProbePackedAudio(
      const penumbra::SharedBytes& bytes) {
    std::span<const uint8_t> data = bytes.span();
    while (data.size() >= 10 && data[0] == 'I' && data[1] == 'D' &&
           data[2] == '3') {
      if ((data[6] & 0x80U) != 0 || (data[7] & 0x80U) != 0 ||
          (data[8] & 0x80U) != 0 || (data[9] & 0x80U) != 0) {
        return std::nullopt;
      }
      const size_t tag_size = 10U + (static_cast<size_t>(data[6]) << 21) +
                              (static_cast<size_t>(data[7]) << 14) +
                              (static_cast<size_t>(data[8]) << 7) + data[9] +
                              (((data[5] & 0x10U) != 0) ? 10U : 0U);
      if (tag_size > data.size()) {
        return std::nullopt;
      }
      data = data.subspan(tag_size);
    }
    constexpr std::array<demux::PackedAudioKind, 4> kinds = {
        demux::PackedAudioKind::kAdts, demux::PackedAudioKind::kMp3,
        demux::PackedAudioKind::kAc3, demux::PackedAudioKind::kEac3};
    constexpr std::array<demux::ts::EsKind, 4> stream_kinds = {
        demux::ts::EsKind::kAdts, demux::ts::EsKind::kMpegAudio,
        demux::ts::EsKind::kAc3, demux::ts::EsKind::kEac3};
    for (size_t index = 0; index < kinds.size(); ++index) {
      if (demux::ts::ParseAudioFrame(stream_kinds.at(index), data)
              .has_value()) {
        return kinds.at(index);
      }
    }
    return std::nullopt;
  }

  static bool IsTransportStream(const penumbra::SharedBytes& bytes) {
    const auto data = bytes.span();
    return data.size() >= size_t{188} * 3 && data[0] == 0x47 &&
           data[188] == 0x47 && data[376] == 0x47;
  }

  static bool HasStreamOfType(const std::vector<penumbra::StreamInfo>& streams,
                              penumbra::StreamType type) {
    return std::ranges::any_of(
        streams, [type](const auto& stream) { return stream.type() == type; });
  }

  uint32_t PipelineTrack(fetch::StreamKind kind) const {
    return kind == fetch::StreamKind::kVideo &&
                   (!video_kind_audio_only_ || retain_muxed_audio_)
               ? kVideoPipelineTrack
               : kAudioPipelineTrack;
  }

  static uint32_t PipelineTrack(penumbra::StreamType type) {
    if (type == penumbra::StreamType::kVideo) {
      return kVideoPipelineTrack;
    }
    if (type == penumbra::StreamType::kAudio) {
      return kAudioPipelineTrack;
    }
    return 0;
  }

  void BeginDiscontinuityRebase(fetch::StreamKind kind,
                                const manifest::Track* track,
                                const manifest::Segment& segment) {
    if (config_.presentation->protocol != manifest::Protocol::kHls) {
      return;
    }
    DiscontinuityRebase& rebase = rebases_.at(static_cast<size_t>(kind));
    held_metadata_.at(static_cast<size_t>(kind)).clear();
    if (!shared_rebase_.anchor.has_value()) {
      std::int64_t anchor = segment.discontinuity_sequence;
      if (track != nullptr) {
        const manifest::SegmentIndex* index = track->segments.Index();
        if (index != nullptr && !index->empty()) {
          anchor = index->At(0).discontinuity_sequence;
        }
      }
      shared_rebase_.anchor = anchor;
    }
    rebase.pending = false;
    rebase.measuring = false;
    rebase.shift = penumbra::TimeDelta::Zero();
    rebase.target = segment.start;
    if (segment.discontinuity_sequence == *shared_rebase_.anchor) {
      if (shared_rebase_.anchor_shift.has_value()) {
        rebase.shift = *shared_rebase_.anchor_shift;
        return;
      }
      rebase.measuring = segment.start.is_finite();
      return;
    }
    const auto known =
        shared_rebase_.shifts.find(segment.discontinuity_sequence);
    if (known != shared_rebase_.shifts.end()) {
      rebase.shift = known->second;
      return;
    }
    rebase.pending = true;
    rebase.sequence = segment.discontinuity_sequence;
  }

  penumbra::Timestamp ContainerTimestamp(
      fetch::StreamKind kind, uint32_t demux_track_id,
      const penumbra::Timestamp& stamped) const {
    const demux::Demuxer* demuxer =
        demuxers_.at(static_cast<size_t>(kind)).get();
    return demuxer == nullptr
               ? stamped
               : demuxer->ContainerTimestamp(demux_track_id, stamped);
  }

  penumbra::TimeDelta SharedTrackDelay(fetch::StreamKind kind) const {
    const demux::Demuxer* demuxer =
        demuxers_.at(static_cast<size_t>(kind)).get();
    return demuxer == nullptr ? penumbra::TimeDelta::Zero()
                              : demuxer->SharedTrackDelay();
  }

  std::optional<manifest::TimelineMapping> RebasedTimeline(
      fetch::StreamKind kind, const penumbra::Timestamp& pts,
      const penumbra::Timestamp& dts, bool resolve) {
    std::optional<manifest::TimelineMapping> mapping =
        timelines_.at(static_cast<size_t>(kind));
    if (!mapping.has_value()) {
      return mapping;
    }
    DiscontinuityRebase& rebase = rebases_.at(static_cast<size_t>(kind));
    if (resolve && (rebase.pending || rebase.measuring)) {
      const penumbra::Timestamp& reference = dts.is_known() ? dts : pts;
      std::optional<penumbra::MediaTime> media =
          reference.is_known()
              ? penumbra::ToMediaTime(reference, penumbra::Rounding::kNearest)
              : std::nullopt;
      if (media.has_value() && rebase.target.is_finite()) {
        *media = *media + SharedTrackDelay(kind);
        if (rebase.measuring) {
          shared_rebase_.anchor_shift =
              rebase.target - mapping->ToPresentation(*media);
          rebase.shift = *shared_rebase_.anchor_shift;
          rebase.measuring = false;
        } else {
          rebase.shift = mapping->ToMedia(rebase.target) - *media;
          shared_rebase_.shifts[rebase.sequence] = rebase.shift;
          rebase.pending = false;
        }
      }
    }
    mapping->media_origin = mapping->media_origin - rebase.shift;
    return mapping;
  }

  static void MapTimestamp(penumbra::Timestamp& timestamp,
                           const manifest::TimelineMapping& mapping) {
    if (!timestamp.is_known()) {
      return;
    }
    const std::optional<penumbra::MediaTime> media =
        penumbra::ToMediaTime(timestamp, penumbra::Rounding::kNearest);
    if (!media.has_value()) {
      return;
    }
    const std::optional<penumbra::Timestamp> mapped = penumbra::ToTimestamp(
        mapping.ToPresentation(*media), timestamp.time_base,
        penumbra::Rounding::kNearest);
    if (mapped.has_value()) {
      timestamp = *mapped;
    }
  }

  std::string StreamBaseUrl(fetch::StreamKind kind,
                            const manifest::Track& track,
                            const std::string& manifest_url) const {
    const auto* dash =
        std::get_if<manifest::DashTrackExtension>(&track.extension);
    if (recovery_ != nullptr && dash != nullptr) {
      const std::string current = recovery_->CurrentPathway(kind);
      for (DashPathway& pathway : DashPathways(*dash, manifest_url)) {
        if (pathway.id == current) {
          return std::move(pathway.base_url);
        }
      }
    }
    return TrackBaseUrl(track, manifest_url);
  }

  bool CachedIndexMatches(
      fetch::StreamKind kind,
      const std::shared_ptr<const manifest::Track>& period_track,
      const manifest::Track& track, const std::string& manifest_url) const {
    const auto& resolved = resolved_indexes_.at(static_cast<size_t>(kind));
    return resolved.has_value() && resolved->track == track.id &&
           resolved->period == OwningPeriodId(period_track) &&
           resolved->provider.Location() == track.segments.Location() &&
           track.segments.Location().has_value() &&
           SameIndexUrl(resolved->base_url, TrackBaseUrl(track, manifest_url),
                        *track.segments.Location());
  }

  penumbra::MediaTime SegmentStart(
      fetch::StreamKind kind,
      const std::shared_ptr<const manifest::Track>& track,
      penumbra::MediaTime target, FastSeekSnap snap,
      penumbra::MediaTime fallback) const {
    if (track == nullptr) {
      return fallback;
    }
    const manifest::SegmentIndex* index_ptr = track->segments.Index();
    const auto& resolved = resolved_indexes_.at(static_cast<size_t>(kind));
    if (index_ptr == nullptr && resolved.has_value() &&
        CachedIndexMatches(kind, track, *track, config_.manifest_url)) {
      index_ptr = resolved->provider.Index();
    }
    if (index_ptr == nullptr) {
      return fallback;
    }
    const manifest::SegmentIndex& index = *index_ptr;
    if (index.empty()) {
      return fallback;
    }
    size_t first_after_target = 0;
    size_t last = index.size();
    while (first_after_target < last) {
      const size_t middle =
          first_after_target + ((last - first_after_target) / 2);
      if (index.StartOf(middle) <= target) {
        first_after_target = middle + 1;
      } else {
        last = middle;
      }
    }
    if (first_after_target == 0) {
      return index.StartOf(0);
    }
    const size_t previous = first_after_target - 1;
    if (snap == FastSeekSnap::kNearest && first_after_target < index.size()) {
      const penumbra::MediaTime previous_start = index.StartOf(previous);
      const penumbra::MediaTime next_start = index.StartOf(first_after_target);
      if (next_start - target < target - previous_start) {
        return next_start;
      }
    }
    return index.StartOf(previous);
  }

  void Pump(demux::Demuxer& demuxer, bool ending) {
    for (size_t step = 0; step < kMaxDemuxSteps; ++step) {
      const uint64_t epoch = seek_epoch_;
      ++demux_step_depth_;
      auto result = [&demuxer] {
        LUX_TRACE(kDemux, "demux_step");
        return demuxer.Step();
      }();
      --demux_step_depth_;
      if (closed_ || seek_epoch_ != epoch) {
        return;
      }
      if (!result.ok()) {
        Fail(result.status());
        return;
      }
      if (result->kind == demux::StepKind::kEndOfStream ||
          result->kind == demux::StepKind::kNeedMoreData) {
        return;
      }
      if (result->kind == demux::StepKind::kSeek) {
        Fail(absl::UnimplementedError("segment demuxer requested a byte seek"));
        return;
      }
    }
    Fail(absl::ResourceExhaustedError("segment demux step budget exceeded"));
    static_cast<void>(ending);
  }

  void AppendPublishedTracks(SourceDescription& description) const {
    for (const auto& period : config_.presentation->periods) {
      if (config_.presentation->protocol == manifest::Protocol::kDash &&
          period.get() != ActiveDashPeriod()) {
        continue;
      }
      for (const auto& set : period->switching_sets) {
        if (set->type == penumbra::StreamType::kAudio) {
          AppendAudioTracks(*set, description);
        } else if (set->type == penumbra::StreamType::kVideo) {
          AppendVideoTracks(*set, description);
        }
      }
      if (!period->switching_sets.empty()) {
        break;
      }
    }
  }

  [[nodiscard]] bool WantsMuxedAudio() const {
    return config_.presentation->protocol == manifest::Protocol::kHls &&
           video_track_ != nullptr &&
           (audio_track_ == nullptr || audio_track_->IsMuxedAudio());
  }

  [[nodiscard]] bool HasSelectableMuxedAudio() const {
    if (video_track_ == nullptr || !config_.presentation->hls.has_value()) {
      return false;
    }
    const auto group = HlsAudioGroup(*video_track_);
    bool external = false;
    bool muxed = false;
    for (const auto& rendition : config_.presentation->hls->renditions) {
      if (rendition.type == manifest::RenditionType::kAudio &&
          group == rendition.group_id) {
        external |= rendition.uri.has_value();
        muxed |= !rendition.uri.has_value();
      }
    }
    return external && muxed;
  }

  static bool AudioStartsAtOrAfter(const penumbra::EncodedSample& sample,
                                   penumbra::MediaTime position) {
    const auto start =
        penumbra::ToMediaTime(sample.pts, penumbra::Rounding::kNearest);
    return start.has_value() && *start >= position;
  }

  void RetainMuxedAudio(const penumbra::EncodedSample& sample) {
    const auto end = SampleEnd(sample);
    if (!end.has_value() ||
        *end <= reported_position_.value_or(active_position_)) {
      return;
    }
    while (!retained_muxed_audio_.empty() &&
           SampleEnd(retained_muxed_audio_.back()) >= end) {
      retained_muxed_bytes_ -=
          retained_muxed_audio_.back().data.size() + sizeof(sample);
      retained_muxed_audio_.pop_back();
    }
    retained_muxed_audio_.push_back(sample);
    retained_muxed_bytes_ += sample.data.size() + sizeof(sample);
    PruneMuxedAudio(reported_position_.value_or(active_position_));
  }

  void PruneMuxedAudio(penumbra::MediaTime position) {
    while (!retained_muxed_audio_.empty() &&
           (retained_muxed_bytes_ > config_.buffer.audio_max_bytes ||
            SampleEnd(retained_muxed_audio_.front()) <= position)) {
      retained_muxed_bytes_ -= retained_muxed_audio_.front().data.size() +
                               sizeof(penumbra::EncodedSample);
      retained_muxed_audio_.pop_front();
    }
  }

  bool HasMuxedAudioInWindow(const TrackRestart& window) const {
    return std::ranges::any_of(retained_muxed_audio_, [&](const auto& sample) {
      const auto start =
          penumbra::ToMediaTime(sample.pts, penumbra::Rounding::kNearest);
      return start.has_value() && *start >= window.earliest &&
             *start <= window.latest;
    });
  }

  void AppendRetainedMuxedAudio(penumbra::MediaTime from) {
    for (const auto& sample : retained_muxed_audio_) {
      if (AudioStartsAtOrAfter(sample, from)) {
        Enqueue(audio_queue_, sample, std::nullopt);
      }
    }
  }

  [[nodiscard]] bool HasAudioOutput() const {
    return audio_track_ != nullptr || video_kind_audio_only_ || muxed_audio_;
  }

  void MaybeOpen() {
    if (opened_ || sink_ == nullptr) {
      return;
    }
    const auto& video_info =
        stream_info_.at(static_cast<size_t>(penumbra::StreamType::kVideo));
    const auto& audio_info =
        stream_info_.at(static_cast<size_t>(penumbra::StreamType::kAudio));
    const bool video_expected =
        video_track_ != nullptr && !video_kind_audio_only_;
    const bool audio_expected =
        audio_track_ != nullptr || video_kind_audio_only_;
    if (video_info.has_value() && !audio_info.has_value() &&
        audio_track_ != nullptr && !audio_track_->IsMuxedAudio()) {
      fixed_policy_->WaitForAudioConfiguration();
    }
    if ((video_expected && !video_info.has_value()) ||
        (audio_expected && !audio_info.has_value())) {
      return;
    }
    SourceDescription description;
    description.output_mode = output_mode_;
    RememberListedPeriod();
    AppendPublishedTracks(description);
    if (video_info.has_value() && video_expected) {
      description.streams.push_back({.info = video_info.value(),
                                     .encryption_scheme = std::nullopt,
                                     .output_mode = output_mode_.value_or(
                                         penumbra::OutputMode::kTexture)});
    }
    if (audio_info.has_value() && HasAudioOutput()) {
      description.streams.push_back(
          {.info = audio_info.value(),
           .encryption_scheme = std::nullopt,
           .output_mode = penumbra::OutputMode::kTexture});
    }
    for (const penumbra::StreamConfig& stream : description.streams) {
      std::optional<penumbra::StreamInfo>& delivered =
          delivered_config_.at(static_cast<size_t>(stream.info.type()));
      if (!delivered.has_value()) {
        delivered = stream.info;
      }
    }
    if (!published_video_ && !published_audio_) {
      published_video_ = video_info.has_value() && video_expected;
      published_audio_ = audio_info.has_value() && HasAudioOutput();
    }
    description.duration = PresentationDuration();
    description.seekable_on_resume = !config_.presentation->live.has_value() &&
                                     description.duration.is_finite();
    description.live = CurrentLiveTimeline();
    if (description.live.has_value()) {
      description.start_position = config_.initial_position;
    }
    published_live_ = description.live;
    opened_ = true;
    const auto sink = sink_;
    const auto hold = fetcher_->HoldScheduling();
    const auto epoch = seek_epoch_;
    std::vector<std::string> signature = TrackListSignature(description);
    if (std::exchange(tracks_announced_, true) &&
        config_.presentation->protocol == manifest::Protocol::kDash &&
        signature != announced_tracks_) {
      sink->OnTracksChanged(description.audio_tracks, description.video_tracks);
    }
    announced_tracks_ = std::move(signature);
    sink->OnOpened(std::move(description));
    FinishVideoDiscovery(epoch);
  }

  void FinishVideoDiscovery(uint64_t epoch) {
    const bool choosing_video = fixed_policy_->FinishVideoDiscovery();
    if (!choosing_video || closed_ || seek_epoch_ != epoch ||
        manual_video_selection_) {
      return;
    }
    const auto limits = ticket_.has_value()
                            ? sink_->AdaptationLimitsFor(*ticket_)
                            : sink_->StartupAdaptationLimits();
    if (limits.has_value() && limits->output != penumbra::OutputConditions{}) {
      ApplyAutomaticRendition(limits);
    }
  }

  void AppendAudioTracks(const manifest::SwitchingSet& set,
                         SourceDescription& description) const {
    const umbra::player::AudioTrackKind kind = AudioKindFor(set);
    const std::string selected = SelectedAudioTrackId();
    for (const auto& track : set.tracks) {
      if (track == nullptr ||
          (track->IsMuxedAudio() &&
           !IsHlsAudioSelectionAllowed(*config_.presentation,
                                       video_track_.get(), track))) {
        continue;
      }
      description.audio_tracks.push_back(
          {.id = track->id.Value(),
           .kind = kind,
           .label = set.label,
           .language = set.language,
           .enabled = selected == track->id.Value()});
    }
  }

  void AppendVideoTracks(const manifest::SwitchingSet& set,
                         SourceDescription& description) const {
    const umbra::player::VideoTrackKind kind = VideoKindFor(set);
    const std::string selected = SelectedVideoTrackId();
    for (const auto& track : set.tracks) {
      if (track == nullptr) {
        continue;
      }
      const auto* format =
          std::get_if<manifest::VideoTrackFormat>(&track->format);
      description.video_tracks.push_back(
          {.id = track->id.Value(),
           .kind = kind,
           .label = set.label,
           .language = set.language,
           .selected = selected == track->id.Value(),
           .height = format == nullptr ? 0 : format->height,
           .bitrate_bps = track->bandwidth_bps.value_or(0),
           .codec = track->codecs.empty()
                        ? std::string{}
                        : codec::FormatCodecString(track->codecs.front())});
    }
  }

  penumbra::MediaTime PresentationDuration() const {
    if (config_.presentation->type == manifest::PresentationType::kDynamic) {
      return penumbra::MediaTime::Infinite();
    }
    if (config_.presentation->duration.is_finite()) {
      return penumbra::MediaTime::FromMicroseconds(
          config_.presentation->duration.InMicroseconds());
    }
    return penumbra::MediaTime::Unknown();
  }

  Queue& QueueFor(uint32_t track_id) {
    return track_id == kAudioPipelineTrack ? audio_queue_ : video_queue_;
  }

  Queue& QueueFor(fetch::StreamKind kind) {
    return QueueFor(PipelineTrack(kind));
  }

  void Deliver(uint32_t track_id, Queue& queue) const {
    const bool missing_published_stream =
        track_id == kAudioPipelineTrack
            ? published_audio_ && audio_track_ == nullptr &&
                  !video_kind_audio_only_
            : published_video_ && video_track_ == nullptr;
    if (sink_ == nullptr || queue.ticket == 0 || queue.delivering ||
        queue.hold_delivery ||
        (!opened_ &&
         !(missing_published_stream && queue.ended && queue.samples.empty()))) {
      return;
    }
    queue.delivering = true;
    DrainQueue(track_id, queue);
    queue.delivering = false;
  }

  void DrainQueue(uint32_t track_id, Queue& queue) const {
    const auto sink = sink_;
    const penumbra::SeekTicket ticket = queue.ticket;
    const uint64_t epoch = seek_epoch_;
    while (queue.grant != 0 && !queue.samples.empty()) {
      const size_t count = std::min(queue.grant, queue.samples.size());
      queue.grant -= count;
      while (!queue.deliveries.empty() &&
             queue.deliveries.front().first - queue.sent_samples < count) {
        const DeliveredMedia media = std::move(queue.deliveries.front().second);
        queue.deliveries.pop_front();
        sink->OnMediaDelivered(ticket, track_id, media);
        if (!queue.delivering || seek_epoch_ != epoch) {
          return;
        }
      }
      std::vector<penumbra::EncodedSample> samples;
      samples.reserve(count);
      for (size_t index = 0; index < count; ++index) {
        UpdateBuffered(queue.delivered, queue.samples.front());
        samples.push_back(std::move(queue.samples.front()));
        queue.samples.pop_front();
      }
      queue.sent_samples += count;
      const std::vector<RenditionRun> runs = TakeRenditionRuns(queue, count);
      DeliverSamples(*sink, ticket, track_id, queue, std::move(samples), runs);
      if (!queue.delivering || seek_epoch_ != epoch) {
        return;
      }
    }
    if (queue.ended && queue.samples.empty() && !queue.eos_sent) {
      queue.eos_sent = true;
      sink->OnEndOfStream(ticket, track_id);
    }
  }

  static std::vector<RenditionRun> TakeRenditionRuns(Queue& queue,
                                                     size_t remaining) {
    std::vector<RenditionRun> runs;
    while (remaining > 0 && !queue.runs.empty()) {
      RenditionRun& run = queue.runs.front();
      const size_t count = std::min(remaining, run.count);
      runs.push_back({.rendition = run.rendition, .count = count});
      remaining -= count;
      run.count -= count;
      if (run.count == 0) {
        queue.runs.pop_front();
      }
    }
    return runs;
  }

  void DeliverSamples(SampleSink& sink, penumbra::SeekTicket ticket,
                      uint32_t track_id, Queue& queue,
                      std::vector<penumbra::EncodedSample> samples,
                      const std::vector<RenditionRun>& runs) const {
    if (runs.empty()) {
      sink.OnSamples(ticket, track_id, std::move(samples));
      return;
    }
    if (deliver_rendition_provenance_) {
      std::vector<std::shared_ptr<const SampleRendition>> renditions;
      renditions.reserve(samples.size());
      for (const auto& run : runs) {
        renditions.insert(renditions.end(), run.count, run.rendition);
      }
      sink.OnSamplesWithRenditions(ticket, track_id, std::move(samples),
                                   renditions);
      return;
    }
    size_t offset = 0;
    for (const auto& run : runs) {
      if (run.rendition != nullptr) {
        RecordRendition(track_id, queue, run.rendition,
                        RenditionTime(samples.at(offset)));
      }
      offset += run.count;
    }
    sink.OnSamples(ticket, track_id, std::move(samples));
  }

  static void ResetQueue(Queue& queue) {
    queue.samples.clear();
    queue.ticket = 0;
    queue.grant = 0;
    queue.delivering = false;
    queue.ended = false;
    queue.eos_sent = false;
    queue.buffered.clear();
    queue.delivered.clear();
    queue.segment_end = penumbra::MediaTime::Unknown();
    queue.overlap_cutoff = penumbra::MediaTime::Unknown();
    queue.clip_end = penumbra::MediaTime::Unknown();
    queue.has_segment = false;
    queue.segment_track.reset();
    queue.runs.clear();
    queue.awaiting_key = false;
    queue.dropped_discontinuity = false;
    queue.resync.reset();
    queue.segment_media.reset();
    queue.delivery_media.reset();
    queue.streamed_end = penumbra::MediaTime::Unknown();
    queue.streamed_duration = penumbra::TimeDelta::Zero();
    queue.hold_delivery = false;
    queue.deliveries.clear();
    queue.queued_samples = 0;
    queue.sent_samples = 0;
  }

  void Fail(const absl::Status& status) {
    if (closed_ || sink_ == nullptr) {
      return;
    }
    const auto sink = sink_;
    if (!published_video_ && !published_audio_) {
      sink->OnOpenFailed(ErrorFor(status));
    } else {
      sink->OnSourceError(ErrorFor(status));
    }
  }

  struct ResolvedIndex {
    manifest::PeriodId period;
    manifest::TrackId track;
    manifest::SegmentIndexProvider provider;
    std::string base_url;
  };

  AdaptiveSourceConfig config_;
  std::shared_ptr<FixedLoadPolicy> fixed_policy_;
  std::shared_ptr<fetch::LoadPolicy> policy_;
  std::shared_ptr<SampleSink> sink_;
  std::shared_ptr<fetch::SegmentFetcher> fetcher_;
  std::shared_ptr<PresentationRecovery> recovery_provider_;
  std::shared_ptr<fetch::RecoveryLadder> recovery_;
  std::shared_ptr<fetch::RecoveryTarget> recovery_target_;
  std::unique_ptr<fetch::SteeringClient> steering_client_;
  std::unique_ptr<manifest::DashMpdRefresher> dash_refresher_;
  std::unique_ptr<manifest::HlsMediaPlaylistRefresher> hls_refresher_;
  std::map<std::string, std::unique_ptr<fetch::ManifestLoadRecovery>>
      hls_playlist_recovery_;
  std::set<std::string> hls_failed_video_pathways_;
  std::set<std::string> hls_failed_audio_pathways_;
  std::shared_ptr<const manifest::Presentation> dash_refresh_base_;
  absl::Duration utc_offset_ = absl::ZeroDuration();
  std::array<std::unique_ptr<demux::Demuxer>, fetch::kStreamKindCount>
      demuxers_;
  std::array<demux::TsDemuxer*, fetch::kStreamKindCount> ts_demuxers_{};
  std::array<demux::PackedAudioDemuxer*, fetch::kStreamKindCount>
      packed_demuxers_{};
  std::array<demux::Mp4Demuxer*, fetch::kStreamKindCount> mp4_demuxers_{};
  std::array<demux::MatroskaDemuxer*, fetch::kStreamKindCount>
      matroska_demuxers_{};
  std::array<bool, fetch::kStreamKindCount> replaced_container_{};
  std::array<std::shared_ptr<penumbra::Aes128Cipher>, fetch::kStreamKindCount>
      sample_ciphers_{};
  std::array<std::unique_ptr<OutputAdapter>, fetch::kStreamKindCount> outputs_;
  std::array<std::optional<OpenSegment>, fetch::kStreamKindCount>
      open_segments_;
  std::array<std::shared_ptr<const SampleRendition>, fetch::kStreamKindCount>
      segment_renditions_;
  std::array<bool, fetch::kStreamKindCount> keeps_streams_{};
  std::array<std::optional<penumbra::StreamInfo>, 3> stream_info_;
  std::array<std::optional<penumbra::StreamInfo>, 3> delivered_config_;
  std::array<std::shared_ptr<const penumbra::StreamInfo>, 3> effective_config_;
  std::array<std::shared_ptr<const penumbra::StreamInfo>, 3>
      applied_announcement_;
  std::array<std::map<uint32_t, std::shared_ptr<const penumbra::StreamInfo>>,
             fetch::kStreamKindCount>
      demux_announced_;
  std::array<std::map<uint32_t, penumbra::StreamType>, fetch::kStreamKindCount>
      demux_tracks_;
  std::array<std::map<uint32_t, penumbra::StreamInfo>, fetch::kStreamKindCount>
      demux_stream_info_;
  std::array<std::optional<manifest::TimelineMapping>, fetch::kStreamKindCount>
      timelines_;
  std::array<DiscontinuityRebase, fetch::kStreamKindCount> rebases_;
  SharedRebase shared_rebase_;
  std::array<std::vector<demux::TimedMetadataItem>, fetch::kStreamKindCount>
      held_metadata_;
  std::array<std::optional<ResolvedIndex>, fetch::kStreamKindCount>
      resolved_indexes_;
  std::shared_ptr<const manifest::Track> video_track_;
  std::shared_ptr<const manifest::Track> automatic_video_track_;
  std::shared_ptr<const manifest::Track> audio_track_;
  std::string audio_language_;
  std::vector<manifest::Role> audio_roles_;
  std::optional<manifest::SwitchingSetId> audio_set_id_;
  std::optional<manifest::PeriodId> listed_period_;
  std::array<std::optional<ListedSelection>, 2> listed_selection_;
  std::shared_ptr<abr::BandwidthEstimator> bandwidth_estimator_;
  std::shared_ptr<const abr::AbrPolicy> abr_policy_;
  std::map<std::string, CachedRenditionCapability> rendition_capabilities_;
  std::optional<penumbra::OutputMode> output_mode_;
  bool output_mode_committed_ = false;
  std::shared_ptr<const manifest::Presentation> capability_presentation_;
  bool capability_failure_logged_ = false;
  bool hls_live_timeline_ = false;
  bool manual_video_selection_ = false;
  bool hls_failed_ = false;
  std::int64_t last_video_switch_ms_ = -1;
  Queue video_queue_;
  Queue audio_queue_;
  std::optional<penumbra::SeekTicket> ticket_;
  std::array<uint64_t, fetch::kStreamKindCount> fetch_generation_floor_{};
  uint64_t seek_epoch_ = 0;
  size_t performing_seek_depth_ = 0;
  size_t demux_step_depth_ = 0;
  std::optional<PendingSeek> pending_seek_;
  std::optional<PresentationUpdate> pending_presentation_;
  bool updating_presentation_ = false;
  bool presentation_update_posted_ = false;
  std::array<std::optional<size_t>, 2> pending_grants_;
  bool pending_seek_posted_ = false;
  penumbra::MediaTime active_position_ = penumbra::MediaTime::Zero();
  std::optional<penumbra::MediaTime> resync_target_;
  std::optional<penumbra::MediaTime> reported_position_;
  std::array<bool, 2> awaiting_period_ = {false, false};
  std::array<bool, 2> continuous_handover_ = {false, false};
  std::array<std::optional<penumbra::MediaTime>, 2> orphan_period_end_;
  int applying_update_ = 0;
  bool cmcd_startup_complete_ = false;
  std::optional<std::int64_t> cmsd_cap_bps_;
  bool opened_ = false;
  bool deliver_rendition_provenance_ = false;
  std::optional<LiveTimeline> published_live_;
  std::string logged_low_latency_reason_;
  mutable std::shared_ptr<const manifest::Presentation>
      low_latency_presentation_;
  mutable bool low_latency_ = false;
  bool live_tick_armed_ = false;
  bool early_tick_armed_ = false;
  bool video_kind_audio_only_ = false;
  bool published_video_ = false;
  bool published_audio_ = false;
  bool tracks_announced_ = false;
  std::vector<std::string> announced_tracks_;
  bool muxed_audio_ = false;
  bool retain_muxed_audio_ = false;
  bool reset_audio_demuxer_ = false;
  std::optional<uint32_t> muxed_demux_id_;
  std::shared_ptr<const penumbra::StreamInfo> muxed_announcement_;
  std::shared_ptr<const penumbra::StreamInfo> muxed_config_;
  std::deque<penumbra::EncodedSample> retained_muxed_audio_;
  std::uint64_t retained_muxed_bytes_ = 0;
  std::optional<penumbra::MediaTime> audio_join_;
  bool dash_at_end_ = false;
  bool closed_ = false;
  bool playhead_poll_armed_ = false;
};

absl::StatusOr<std::unique_ptr<AdaptiveSource>> AdaptiveSource::Create(
    AdaptiveSourceConfig config) {
  if (config.presentation == nullptr || config.transport == nullptr ||
      config.runner == nullptr || config.manifest_url.empty() ||
      !BufferManager::ValidateConfig(config.buffer)) {
    return absl::InvalidArgumentError(
        "adaptive source dependencies are missing");
  }
  config.presentation = manifest::JoinHlsMediaPeriods(config.presentation);
  std::optional<CmcdOptions> cmcd = config.cmcd;
  if (!cmcd.has_value() && config.settings.has_value()) {
    cmcd = CmcdOptions{
        .enabled = config.settings->Get(settings::kNetworkCmcdEnabled),
        .query = config.settings->Get(settings::kNetworkCmcdMode) ==
                 settings::NetworkCmcdMode::kQuery,
        .content_id = config.settings->Get(settings::kNetworkCmcdContentId)};
  }
  if (cmcd.has_value()) {
    config.fetch.cmcd.reset();
    if (cmcd->enabled) {
      config.fetch.cmcd = fetch::CmcdConfig{
          .query = cmcd->query,
          .session_id = config.cmcd_session_id.empty()
                            ? source::NewCmcdSessionId()
                            : config.cmcd_session_id,
          .format = config.presentation->protocol == manifest::Protocol::kDash
                        ? fetch::CmcdFormat::kDash
                        : fetch::CmcdFormat::kHls,
          .content_id = cmcd->content_id,
          .playback_state = {}};
    }
  }
  if (config.settings.has_value()) {
    const settings::Snapshot& snapshot = *config.settings;
    config.cmsd_enabled = snapshot.Get(settings::kNetworkCmsdEnabled);
    config.fetch.link_min_sample_bytes =
        snapshot.Get(settings::kAbrBandwidthMinSampleBytes);
    config.fetch.chunk_measurement =
        ChunkMeasurementFromSetting(snapshot.Get(settings::kAbrLlEstimator));
    config.fetch.chunk_min_burst_bytes =
        snapshot.Get(settings::kAbrLlMinBurstBytes);
    config.fetch.chunk_burst_gap = snapshot.Get(settings::kAbrLlBurstGapMs);
    config.fetch.hls_preload_hints = snapshot.Get(settings::kHlsLlPreloadHints);
    config.fetch.connect_timeout =
        snapshot.Get(settings::kNetworkHttpConnectTimeoutMs);
    config.fetch.read_timeout =
        snapshot.Get(settings::kNetworkHttpReadTimeoutMs);
    config.max_mpd_bytes =
        static_cast<std::size_t>(snapshot.Get(settings::kDashMpdMaxBytes));
    config.recovery.failover_enabled =
        snapshot.Get(settings::kStreamingFailoverEnabled);
    config.recovery.content_steering_enabled =
        snapshot.Get(settings::kStreamingContentSteeringEnabled);
    config.recovery.backoff.max_attempts =
        static_cast<int>(snapshot.Get(settings::kNetworkRetryMaxAttempts));
    config.recovery.backoff.initial_backoff =
        snapshot.Get(settings::kNetworkRetryInitialBackoffMs);
    config.recovery.backoff.max_backoff =
        snapshot.Get(settings::kNetworkRetryMaxBackoffMs);
    config.recovery.rendition_exclusion =
        snapshot.Get(settings::kAbrRenditionExclusionMs);
    config.recovery.pathway_exclusion =
        snapshot.Get(settings::kNetworkPathwayExclusionMs);
  }
  auto impl = std::make_shared<Impl>(std::move(config));
  return std::unique_ptr<AdaptiveSource>(new AdaptiveSource(std::move(impl)));
}

AdaptiveSource::AdaptiveSource(std::shared_ptr<Impl> impl)
    : impl_(std::move(impl)) {}

AdaptiveSource::~AdaptiveSource() { Close(); }

void AdaptiveSource::Open(std::shared_ptr<SampleSink> sink) {
  if (impl_ == nullptr || sink == nullptr) {
    return;
  }
  const auto impl = impl_;
  const absl::Status status = impl->Start(std::move(sink));
  if (!status.ok()) {
    impl->Close();
  }
}

void AdaptiveSource::RequestSamples(penumbra::SeekTicket ticket,
                                    uint32_t track_id, size_t max_samples) {
  if (impl_ != nullptr) {
    impl_->Request(ticket, track_id, max_samples);
  }
}

bool AdaptiveSource::SelectAudioTrack(std::string_view id) {
  return impl_ != nullptr &&
         impl_
             ->SelectRendition(fetch::StreamKind::kAudio,
                               manifest::TrackId(std::string(id)))
             .ok();
}

bool AdaptiveSource::SelectVideoTrack(std::string_view id) {
  return impl_ != nullptr &&
         impl_
             ->SelectRendition(fetch::StreamKind::kVideo,
                               manifest::TrackId(std::string(id)))
             .ok();
}

bool AdaptiveSource::ClearVideoTrackSelection() {
  return impl_ != nullptr && impl_->ClearVideoTrackSelection().ok();
}

std::string AdaptiveSource::SelectedAudioTrackId() const {
  return impl_ == nullptr ? std::string{} : impl_->SelectedAudioTrackId();
}

std::string AdaptiveSource::SelectedVideoTrackId() const {
  return impl_ == nullptr ? std::string{} : impl_->SelectedVideoTrackId();
}

std::optional<absl::Time> AdaptiveSource::DateAt(
    penumbra::MediaTime position) const {
  return impl_ == nullptr ? std::nullopt : impl_->DateAt(position);
}

std::optional<absl::Time> AdaptiveSource::TimelineStartDate() const {
  return impl_ == nullptr ? std::nullopt : impl_->TimelineStartDate();
}

bool AdaptiveSource::IsHlsLive() const {
  return impl_ != nullptr && impl_->IsHlsLive();
}

HlsTextPlacement AdaptiveSource::PlaceHlsTextSegment(
    const manifest::Segment& segment) const {
  return impl_ == nullptr ? HlsTextPlacement{}
                          : impl_->PlaceHlsTextSegment(segment);
}

absl::Status AdaptiveSource::SelectRendition(fetch::StreamKind kind,
                                             const manifest::TrackId& track) {
  return impl_ == nullptr
             ? absl::FailedPreconditionError("adaptive source is closed")
             : impl_->SelectRendition(kind, track);
}

bool AdaptiveSource::OnPlaylistFailover(fetch::StreamKind kind) {
  return impl_ != nullptr && impl_->OnPlaylistFailover(kind);
}

absl::Status AdaptiveSource::UpdatePresentation(
    std::shared_ptr<const manifest::Presentation> presentation) {
  return impl_ == nullptr
             ? absl::FailedPreconditionError("adaptive source is closed")
             : impl_->UpdatePresentation(std::move(presentation));
}

SeekPoint AdaptiveSource::ResolveSeek(penumbra::MediaTime position,
                                      SeekMode mode, FastSeekSnap snap) const {
  return impl_ == nullptr
             ? SeekPoint{.presentation_time = position, .decode_time = position}
             : impl_->Resolve(position, mode, snap);
}

void AdaptiveSource::Seek(penumbra::SeekTicket ticket,
                          penumbra::MediaTime decode_position) {
  const auto impl = impl_;
  if (impl != nullptr) {
    impl->DoSeek(ticket, decode_position);
  }
}

size_t AdaptiveSource::QueuedVideoContinuation() const {
  return impl_ == nullptr ? 0 : impl_->QueuedVideoContinuation();
}

bool AdaptiveSource::RestartTrack(penumbra::SeekTicket ticket,
                                  uint32_t track_id,
                                  const TrackRestart& window) {
  return impl_ != nullptr && impl_->RestartTrack(ticket, track_id, window);
}

VideoReplacement AdaptiveSource::VideoReplacementBelow(int32_t height) {
  return impl_ == nullptr ? VideoReplacement::kUnavailable
                          : impl_->VideoReplacementBelow(height);
}

void AdaptiveSource::Close() {
  if (impl_ != nullptr) {
    impl_->Close();
    impl_.reset();
  }
}

}
