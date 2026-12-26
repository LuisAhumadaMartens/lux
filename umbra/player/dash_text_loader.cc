#include "umbra/player/dash_text_loader.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/statusor.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra/interface/stream_info.h"
#include "umbra/demux/demuxer.h"
#include "umbra/demux/mp4_demuxer.h"
#include "umbra/manifest/presentation.h"
#include "umbra/manifest/segment.h"
#include "umbra/manifest/segment_index.h"
#include "umbra/player/text_track.h"
#include "umbra/player/text_track_routing.h"

namespace umbra::player::internal {
namespace {

constexpr std::size_t kMaxWindowSegments = 4096;
constexpr std::size_t kMaxDemuxSteps = 10000;
constexpr int kMaxConcurrentRequests = 4;
constexpr int kMaxAttempts = 3;

class TextSegmentOutput final : public demux::DemuxerOutput {
 public:
  void OnStreams(std::vector<penumbra::StreamInfo> value) override {
    streams = std::move(value);
  }
  void OnMetadataStream(const demux::MetadataStreamInfo& stream) override {
    static_cast<void>(stream);
  }
  void OnSeekMap(std::shared_ptr<const demux::SeekMap> seek_map) override {
    static_cast<void>(seek_map);
  }
  void OnSample(penumbra::EncodedSample sample) override {
    samples.push_back(std::move(sample));
  }
  void OnTimedMetadata(demux::TimedMetadataItem item) override {
    static_cast<void>(item);
  }
  void OnProducerReferenceTime(
      const demux::ProducerReferenceTime& reference) override {
    static_cast<void>(reference);
  }

  std::vector<penumbra::StreamInfo> streams;
  std::vector<penumbra::EncodedSample> samples;
};

std::optional<std::string> Resolve(std::string_view manifest_url,
                                   const std::string& uri) {
  if (manifest_url.empty()) {
    return uri;
  }
  auto url = manifest::ResolveSegmentReference(manifest_url, uri);
  if (!url.ok()) {
    return std::nullopt;
  }
  return *std::move(url);
}

int Attempts(const std::map<std::int64_t, int>& failures, std::int64_t key) {
  const auto found = failures.find(key);
  return found == failures.end() ? 0 : found->second;
}

}

DashTextLoader::DashTextLoader(DashTextLoaderConfig config)
    : config_(std::move(config)) {}

void DashTextLoader::Update(const std::vector<DashTextSource>& sources,
                            std::string_view manifest_url, bool live) {
  if (stopped_) {
    return;
  }
  if (live && !live_) {
    live_ = true;
    WatchTrack();
  }
  Window window;
  for (const DashTextSource& source : sources) {
    Collect(source, manifest_url, window);
  }
  Forget(window.start);
  std::erase_if(init_sections_, [&window](const auto& entry) {
    return !window.init_urls.contains(entry.first);
  });
  if (live_) {
    std::ranges::stable_sort(window.requests, std::ranges::greater{},
                             &Request::start_us);
  }
  pending_.assign(window.requests.begin(), window.requests.end());
  Pump();
}

void DashTextLoader::Stop() {
  if (stopped_) {
    return;
  }
  stopped_ = true;
  pending_.clear();
  if (live_) {
    TextTrackModeObserver::Set(*config_.track, {});
  }
}

void DashTextLoader::Collect(const DashTextSource& source,
                             std::string_view manifest_url,
                             Window& window) const {
  if (source.track == nullptr) {
    return;
  }
  const manifest::SegmentIndex* index = source.track->segments.Index();
  if (index == nullptr || index->empty()) {
    return;
  }
  const auto* extension =
      std::get_if<manifest::DashTrackExtension>(&source.track->extension);
  const bool mp4 = extension != nullptr && (extension->text_codec == "wvtt" ||
                                            extension->text_codec == "stpp");
  if (extension != nullptr && !extension->base_urls.empty() &&
      extension->base_urls.front().find("://") != std::string::npos) {
    manifest_url = extension->base_urls.front();
  }
  std::string init_url;
  if (mp4 && !index->InitSections().empty()) {
    const auto resolved =
        Resolve(manifest_url, index->InitSections().front().uri);
    if (!resolved.has_value()) {
      return;
    }
    init_url = *resolved;
    window.init_urls.insert(init_url);
  }
  const std::size_t count = std::min(index->size(), kMaxWindowSegments);
  const std::size_t first = live_ ? index->size() - count : 0;
  const std::int64_t first_start = index->StartOf(first).InMicroseconds();
  window.start = std::min(window.start.value_or(first_start), first_start);
  for (std::size_t position = first; position < first + count; ++position) {
    const std::int64_t start = index->StartOf(position).InMicroseconds();
    if (requested_.contains(start) ||
        Attempts(failures_, start) >= kMaxAttempts) {
      continue;
    }
    const manifest::Segment segment = index->At(position);
    if (segment.uri.empty() || segment.gap) {
      continue;
    }
    const auto url = Resolve(manifest_url, segment.uri);
    if (!url.has_value()) {
      continue;
    }
    window.requests.push_back({.start_us = start,
                               .url = *url,
                               .init_url = init_url,
                               .init = nullptr,
                               .timing = {.timeline = source.track->timeline,
                                          .period_end = source.period_end}});
  }
}

void DashTextLoader::Forget(std::optional<std::int64_t> window_start) {
  if (!window_start.has_value()) {
    return;
  }
  requested_.erase(requested_.begin(), requested_.lower_bound(*window_start));
  failures_.erase(failures_.begin(), failures_.lower_bound(*window_start));
}

void DashTextLoader::WatchTrack() {
  TextTrackModeObserver::Set(
      *config_.track, [weak = weak_from_this(), runner = config_.runner] {
        runner->PostTask([weak] {
          if (const auto self = weak.lock()) {
            self->Pump();
          }
        });
      });
}

void DashTextLoader::Pump() {
  if (pumping_) {
    return;
  }
  const auto keep_alive = shared_from_this();
  pumping_ = true;
  while (!stopped_ && !Paused() && in_flight_ < kMaxConcurrentRequests &&
         StartNext()) {
  }
  pumping_ = false;
}

bool DashTextLoader::StartNext() {
  for (auto entry = pending_.begin(); entry != pending_.end(); ++entry) {
    if (!entry->init_url.empty()) {
      const auto init = init_sections_.find(entry->init_url);
      if (init == init_sections_.end()) {
        const std::string url = entry->init_url;
        RequestInit(url);
        return true;
      }
      if (init->second == nullptr) {
        continue;
      }
      entry->init = init->second;
    }
    const Request request = std::move(*entry);
    pending_.erase(entry);
    if (requested_.insert(request.start_us).second) {
      RequestSegment(request);
    }
    return true;
  }
  return false;
}

void DashTextLoader::RequestInit(const std::string& url) {
  init_sections_.emplace(url, nullptr);
  ++in_flight_;
  config_.load(url, config_.max_payload_bytes,
               [weak = weak_from_this(),
                url](const absl::StatusOr<std::string>& payload) {
                 if (const auto self = weak.lock()) {
                   self->OnInit(url, payload);
                 }
               });
}

void DashTextLoader::OnInit(const std::string& url,
                            const absl::StatusOr<std::string>& payload) {
  --in_flight_;
  if (stopped_) {
    return;
  }
  if (payload.ok()) {
    if (const auto init = init_sections_.find(url);
        init != init_sections_.end()) {
      init->second = std::make_shared<const std::string>(*payload);
    }
  } else {
    init_sections_.erase(url);
    std::erase_if(pending_, [&url](const Request& request) {
      return request.init_url == url;
    });
  }
  Pump();
}

void DashTextLoader::RequestSegment(const Request& request) {
  ++in_flight_;
  config_.load(request.url, config_.max_payload_bytes,
               [weak = weak_from_this(),
                request](const absl::StatusOr<std::string>& payload) {
                 if (const auto self = weak.lock()) {
                   self->OnSegment(request, payload);
                 }
               });
}

void DashTextLoader::OnSegment(const Request& request,
                               const absl::StatusOr<std::string>& payload) {
  --in_flight_;
  if (stopped_) {
    return;
  }
  const auto keep_alive = shared_from_this();
  if (payload.ok()) {
    Deliver(request, *payload);
  } else {
    requested_.erase(request.start_us);
    ++failures_[request.start_us];
  }
  Pump();
}

void DashTextLoader::Deliver(const Request& request,
                             const std::string& payload) const {
  if (request.init != nullptr) {
    DeliverMp4(request, payload);
    return;
  }
  config_.deliver(
      payload,
      {.start_seconds = static_cast<double>(request.start_us) / 1000000.0,
       .container_offset_seconds = 0.0});
}

void DashTextLoader::DeliverMp4(const Request& request,
                                const std::string& payload) const {
  std::vector<std::uint8_t> bytes(request.init->size() + payload.size());
  const auto media_begin = std::ranges::copy(*request.init, bytes.begin()).out;
  std::ranges::copy(payload, media_begin);
  TextSegmentOutput output;
  demux::Mp4Demuxer demuxer(output);
  demuxer.SetSourceInfo(bytes.size(), true);
  if (!demuxer.Append(0, penumbra::SharedBytes::Adopt(std::move(bytes))).ok()) {
    return;
  }
  demuxer.EndOfInput();
  for (std::size_t step_count = 0; step_count < kMaxDemuxSteps; ++step_count) {
    const auto step = demuxer.Step();
    if (!step.ok()) {
      return;
    }
    if (step->kind == demux::StepKind::kEndOfStream) {
      break;
    }
    if (step->kind == demux::StepKind::kNeedMoreData) {
      return;
    }
  }
  std::vector<penumbra::EncodedSample> wvtt;
  for (const penumbra::EncodedSample& sample : output.samples) {
    const auto stream = std::ranges::find_if(
        output.streams, [&sample](const penumbra::StreamInfo& candidate) {
          return candidate.track_id == sample.track_id &&
                 candidate.type() == penumbra::StreamType::kText;
        });
    if (stream == output.streams.end()) {
      continue;
    }
    if (stream->codec_string == "stpp") {
      static_cast<void>(LoadDashStppSample(
          *config_.track, sample,
          demuxer.ContainerTimestamp(sample.track_id, sample.pts),
          request.timing, config_.parse));
    } else if (stream->codec_string == "wvtt") {
      wvtt.push_back(sample);
    }
  }
  LoadDashWvttSamples(*config_.track, wvtt, request.timing, config_.parse);
}

bool DashTextLoader::Paused() const {
  return live_ && config_.track->mode() == TextTrackMode::kDisabled;
}

}
