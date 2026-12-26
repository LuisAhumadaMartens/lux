#include "umbra/pipeline/adaptive_source.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <functional>
#include <ios>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "absl/strings/str_cat.h"
#include "absl/time/time.h"
#include "fake_network.h"
#include "fake_port.h"
#include "gtest/gtest.h"
#include "mkv_builder.h"
#include "mp4_builder.h"
#include "penumbra/interface/crypto_provider.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/evidence.h"
#include "penumbra/interface/http_transport.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra/interface/stream_info.h"
#include "ts_builder.h"
#include "umbra/abr/bandwidth_estimator.h"
#include "umbra/abr/policy.h"
#include "umbra/base/error_catalogue.h"
#include "umbra/base/error_detail.h"
#include "umbra/base/task_runner.h"
#include "umbra/base/test_support/test_task_environment.h"
#include "umbra/base/time_ticks.h"
#include "umbra/codec/codec_string.h"
#include "umbra/demux/demuxer.h"
#include "umbra/demux/ts_packet.h"
#include "umbra/fetch/backoff.h"
#include "umbra/fetch/fetch_types.h"
#include "umbra/manifest/dash_mpd_parser.h"
#include "umbra/manifest/hls_parser.h"
#include "umbra/manifest/ids.h"
#include "umbra/manifest/presentation.h"
#include "umbra/manifest/refresh.h"
#include "umbra/manifest/segment.h"
#include "umbra/manifest/segment_index.h"
#include "umbra/pipeline/cmcd_options.h"
#include "umbra/pipeline/live_timeline.h"
#include "umbra/pipeline/media_events.h"
#include "umbra/pipeline/playback_state_machine.h"
#include "umbra/pipeline/producer_clock.h"
#include "umbra/pipeline/progressive_source.h"
#include "umbra/pipeline/sample_rendition.h"
#include "umbra/pipeline/sample_source.h"
#include "umbra/pipeline/stream_configuration.h"
#include "umbra/player/media_state.h"
#include "umbra/player/tracks.h"
#include "umbra/settings/platform.h"
#include "umbra/settings/settings_keys.h"
#include "umbra/settings/store.h"

namespace umbra::pipeline {
namespace {

class EmptyTransport final : public penumbra::HttpTransport {
 public:
  absl::StatusOr<std::unique_ptr<penumbra::HttpRequestHandle>> Start(
      penumbra::HttpRequest request,
      std::shared_ptr<penumbra::HttpTransportCallbacks> callbacks) override {
    static_cast<void>(request);
    static_cast<void>(callbacks);
    return absl::UnimplementedError("not used");
  }

  absl::Status Stop() override { return absl::OkStatus(); }
};

class RoutedTransport final : public penumbra::HttpTransport {
 public:
  std::shared_ptr<penumbra::test::FakeHttpTransport> primary;
  std::shared_ptr<penumbra::test::FakeHttpTransport> alternative;
  std::shared_ptr<penumbra::test::FakeHttpTransport> steering;

  absl::StatusOr<std::unique_ptr<penumbra::HttpRequestHandle>> Start(
      penumbra::HttpRequest request,
      std::shared_ptr<penumbra::HttpTransportCallbacks> callbacks) override {
    urls.push_back(request.url);
    if (request.url.starts_with("https://steering.example/")) {
      return steering->Start(std::move(request), std::move(callbacks));
    }
    if (request.url.starts_with("https://primary.example/")) {
      return primary->Start(std::move(request), std::move(callbacks));
    }
    return alternative->Start(std::move(request), std::move(callbacks));
  }

  absl::Status Stop() override { return absl::OkStatus(); }

  std::vector<std::string> urls;
};

class PlaylistTransport final : public penumbra::HttpTransport {
 public:
  std::shared_ptr<penumbra::test::FakeHttpTransport> video =
      std::make_shared<penumbra::test::FakeHttpTransport>();
  std::shared_ptr<penumbra::test::FakeHttpTransport> audio =
      std::make_shared<penumbra::test::FakeHttpTransport>();
  std::shared_ptr<penumbra::test::FakeHttpTransport> alternative =
      std::make_shared<penumbra::test::FakeHttpTransport>();
  std::shared_ptr<penumbra::test::FakeHttpTransport> media =
      std::make_shared<penumbra::test::FakeHttpTransport>();

  absl::StatusOr<std::unique_ptr<penumbra::HttpRequestHandle>> Start(
      penumbra::HttpRequest request,
      std::shared_ptr<penumbra::HttpTransportCallbacks> callbacks) override {
    auto endpoint = media;
    if (request.url == "https://cdn.example/video.m3u8") {
      endpoint = video;
    } else if (request.url == "https://cdn.example/audio.m3u8") {
      endpoint = audio;
    } else if (request.url == "https://cdn.example/alternate.m3u8") {
      endpoint = alternative;
    }
    return endpoint->Start(std::move(request), std::move(callbacks));
  }

  absl::Status Stop() override { return absl::OkStatus(); }
};

class FixedJitter final : public fetch::JitterSource {
 public:
  double NextUnit() override { return 1.0; }
};

class SegmentBodyTransport final : public penumbra::HttpTransport {
 public:
  std::map<std::string, std::vector<uint8_t>> bodies;
  std::vector<std::string> urls;

  absl::StatusOr<std::unique_ptr<penumbra::HttpRequestHandle>> Start(
      penumbra::HttpRequest request,
      std::shared_ptr<penumbra::HttpTransportCallbacks> callbacks) override {
    urls.push_back(request.url);
    const auto body = bodies.find(request.url);
    if (body == bodies.end()) {
      return absl::NotFoundError("no scripted body");
    }
    penumbra::test::HttpScript script;
    script.request_start = timeline_end_;
    script.response_start = timeline_end_ + absl::Milliseconds(1);
    script.completion = timeline_end_ + absl::Milliseconds(2);
    penumbra::HttpChunk chunk;
    chunk.data = penumbra::SharedBytes::Copy(body->second);
    chunk.arrival_time = script.completion;
    script.chunks.push_back(std::move(chunk));
    timeline_end_ = script.completion;
    auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
    absl::Status status = transport->SetScript(std::move(script));
    if (!status.ok()) {
      return status;
    }
    transports_.push_back(transport);
    return transport->Start(std::move(request), std::move(callbacks));
  }

  absl::Status Stop() override { return absl::OkStatus(); }

  void Pump() {
    const auto snapshot = transports_;
    for (const auto& transport : snapshot) {
      transport->Pump();
    }
  }

 private:
  std::vector<std::shared_ptr<penumbra::test::FakeHttpTransport>> transports_;
  absl::Duration timeline_end_ = absl::ZeroDuration();
};

class RangedBodyTransport final : public penumbra::HttpTransport {
 public:
  explicit RangedBodyTransport(std::vector<uint8_t> body)
      : body_(std::move(body)) {}

  absl::StatusOr<std::unique_ptr<penumbra::HttpRequestHandle>> Start(
      penumbra::HttpRequest request,
      std::shared_ptr<penumbra::HttpTransportCallbacks> callbacks) override {
    size_t offset = 0;
    size_t length = body_.size();
    if (request.range.has_value()) {
      offset =
          std::min(static_cast<size_t>(request.range->offset), body_.size());
      length = std::min(
          static_cast<size_t>(request.range->length.value_or(body_.size())),
          body_.size() - offset);
    }
    penumbra::test::HttpScript script;
    script.status = request.range.has_value() ? 206 : 200;
    script.request_start = absl::Milliseconds(0);
    script.response_start = absl::Milliseconds(1);
    script.completion = absl::Milliseconds(2);
    script.chunks.push_back(
        {.data = penumbra::SharedBytes::Copy(
             std::span<const uint8_t>(body_).subspan(offset, length)),
         .arrival_time = absl::Milliseconds(2)});
    auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
    absl::Status status = transport->SetScript(std::move(script));
    if (!status.ok()) {
      return status;
    }
    transports_.push_back(transport);
    return transport->Start(std::move(request), std::move(callbacks));
  }

  absl::Status Stop() override { return absl::OkStatus(); }

  void Pump() {
    const auto snapshot = transports_;
    for (const auto& transport : snapshot) {
      transport->Pump();
    }
  }

 private:
  std::vector<uint8_t> body_;
  std::vector<std::shared_ptr<penumbra::test::FakeHttpTransport>> transports_;
};

class RefreshTransport final : public penumbra::HttpTransport {
 public:
  std::shared_ptr<penumbra::test::FakeHttpTransport> manifest =
      std::make_shared<penumbra::test::FakeHttpTransport>();
  std::shared_ptr<penumbra::test::FakeHttpTransport> init =
      std::make_shared<penumbra::test::FakeHttpTransport>();
  std::shared_ptr<penumbra::test::FakeHttpTransport> media =
      std::make_shared<penumbra::test::FakeHttpTransport>();

  absl::StatusOr<std::unique_ptr<penumbra::HttpRequestHandle>> Start(
      penumbra::HttpRequest request,
      std::shared_ptr<penumbra::HttpTransportCallbacks> callbacks) override {
    if (request.request_class == penumbra::RequestClass::kManifest) {
      return manifest->Start(std::move(request), std::move(callbacks));
    }
    if (request.url.ends_with("init.mp4")) {
      return init->Start(std::move(request), std::move(callbacks));
    }
    return media->Start(std::move(request), std::move(callbacks));
  }

  absl::Status Stop() override { return absl::OkStatus(); }
};

class MirrorTransport final : public penumbra::HttpTransport {
 public:
  MirrorTransport(std::vector<uint8_t> body, int status,
                  std::uint64_t failing_from)
      : body_(std::move(body)), status_(status), failing_from_(failing_from) {}

  struct Request {
    std::string url;
    std::uint64_t offset = 0;
  };

  std::vector<Request> requests;

  absl::StatusOr<std::unique_ptr<penumbra::HttpRequestHandle>> Start(
      penumbra::HttpRequest request,
      std::shared_ptr<penumbra::HttpTransportCallbacks> callbacks) override {
    const size_t offset =
        request.range.has_value()
            ? std::min(static_cast<size_t>(request.range->offset), body_.size())
            : 0;
    const size_t length =
        request.range.has_value()
            ? std::min(static_cast<size_t>(
                           request.range->length.value_or(body_.size())),
                       body_.size() - offset)
            : body_.size();
    requests.push_back({.url = request.url, .offset = offset});
    penumbra::test::HttpScript script;
    script.request_start = timeline_end_;
    script.response_start = timeline_end_ + absl::Milliseconds(1);
    script.completion = timeline_end_ + absl::Milliseconds(2);
    timeline_end_ = script.completion;
    if (request.url.starts_with("https://first.example/") &&
        offset >= failing_from_) {
      script.status = status_;
    } else {
      script.status = request.range.has_value() ? 206 : 200;
      script.chunks.push_back(
          {.data = penumbra::SharedBytes::Copy(
               std::span<const uint8_t>(body_).subspan(offset, length)),
           .arrival_time = script.completion});
    }
    auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
    absl::Status status = transport->SetScript(std::move(script));
    if (!status.ok()) {
      return status;
    }
    transports_.push_back(transport);
    return transport->Start(std::move(request), std::move(callbacks));
  }

  absl::Status Stop() override { return absl::OkStatus(); }

  void Pump() {
    const auto snapshot = transports_;
    for (const auto& transport : snapshot) {
      transport->Pump();
    }
  }

 private:
  std::vector<uint8_t> body_;
  int status_;
  std::uint64_t failing_from_;
  std::vector<std::shared_ptr<penumbra::test::FakeHttpTransport>> transports_;
  absl::Duration timeline_end_ = absl::ZeroDuration();
};

class RecordingSink : public SampleSink {
 public:
  [[nodiscard]] std::optional<penumbra::MediaTime> PlaybackPosition(
      penumbra::SeekTicket ticket) const override {
    position_requests.push_back(ticket);
    return ticket == position_ticket ? position : std::nullopt;
  }
  [[nodiscard]] std::optional<double> PlaybackRate(
      penumbra::SeekTicket ticket) const override {
    return ticket == position_ticket ? rate : std::nullopt;
  }
  [[nodiscard]] bool TakeBufferStarvation(
      penumbra::SeekTicket ticket) override {
    ++starvation_polls;
    return ticket == position_ticket && std::exchange(starved, false);
  }
  void OnOpened(SourceDescription value) override {
    description = std::move(value);
    opened = true;
    ++opened_count;
    if (on_open != nullptr) {
      on_open();
    }
  }
  void OnOpenFailed(base::ErrorDetail value) override {
    error = std::move(value);
  }
  void OnTracksChanged(
      const std::vector<umbra::player::AudioTrack>& audio,
      const std::vector<umbra::player::VideoTrack>& video) override {
    track_updates.push_back({.audio = audio, .video = video});
  }
  void OnDurationChanged(penumbra::MediaTime duration) override {
    changed_duration = duration;
    timeline_order.emplace_back("duration");
    if (on_duration_changed != nullptr) {
      on_duration_changed();
    }
  }
  void OnSeekableRangeChanged(std::optional<SeekableRange> range) override {
    seekable_ranges.push_back(range);
    timeline_order.emplace_back("seekable");
  }
  void OnLiveTimelineChanged(std::optional<LiveTimeline> timeline) override {
    live_timelines.push_back(timeline);
    timeline_order.emplace_back("live");
  }
  void OnProducerReference(const ProducerReference& reference) override {
    producer_references.push_back(reference);
  }
  void OnSamples(penumbra::SeekTicket ticket, uint32_t track_id,
                 std::vector<penumbra::EncodedSample> values) override {
    sample_tickets.push_back(ticket);
    for (auto& sample : values) {
      sample_track_ids.push_back(track_id);
      samples.push_back(std::move(sample));
    }
  }
  [[nodiscard]] bool WantsRenditionProvenance() const override {
    return wants_provenance;
  }
  void OnSamplesWithRenditions(penumbra::SeekTicket ticket, uint32_t track_id,
                               std::vector<penumbra::EncodedSample> values,
                               SampleRenditions provenance) override {
    for (size_t index = 0; index < values.size(); ++index) {
      if (track_id == 1 && provenance[index] != nullptr) {
        periods.push_back(provenance[index]->period);
      }
    }
    OnSamples(ticket, track_id, std::move(values));
  }
  void OnEndOfStream(penumbra::SeekTicket ticket, uint32_t track_id) override {
    ended_tickets.push_back(ticket);
    ended_tracks.push_back(track_id);
    ended = true;
    if (on_end != nullptr) {
      on_end();
    }
  }
  void OnMediaDelivered(penumbra::SeekTicket ticket, uint32_t track_id,
                        const DeliveredMedia& value) override {
    delivered.push_back({.ticket = ticket,
                         .track_id = track_id,
                         .samples_before = samples.size(),
                         .media = value});
    if (on_first_delivery != nullptr) {
      std::exchange(on_first_delivery, {})();
    }
  }
  void OnSourceError(base::ErrorDetail value) override {
    error = std::move(value);
  }

  struct Delivery {
    penumbra::SeekTicket ticket;
    uint32_t track_id;
    size_t samples_before;
    DeliveredMedia media;
  };

  std::vector<Delivery> delivered;
  std::optional<penumbra::MediaTime> position;
  std::optional<double> rate;
  bool starved = false;
  int starvation_polls = 0;
  penumbra::SeekTicket position_ticket = 1;
  mutable std::vector<penumbra::SeekTicket> position_requests;
  struct TrackUpdate {
    std::vector<umbra::player::AudioTrack> audio;
    std::vector<umbra::player::VideoTrack> video;
  };

  SourceDescription description;
  std::vector<TrackUpdate> track_updates;
  std::vector<penumbra::EncodedSample> samples;
  std::vector<penumbra::SeekTicket> sample_tickets;
  bool wants_provenance = false;
  std::vector<std::int64_t> periods;
  std::vector<uint32_t> sample_track_ids;
  std::vector<uint32_t> ended_tracks;
  std::vector<penumbra::SeekTicket> ended_tickets;
  std::optional<base::ErrorDetail> error;
  std::optional<penumbra::MediaTime> changed_duration;
  std::vector<std::optional<SeekableRange>> seekable_ranges;
  std::vector<std::optional<LiveTimeline>> live_timelines;
  std::vector<ProducerReference> producer_references;
  std::vector<std::string> timeline_order;
  bool opened = false;
  size_t opened_count = 0;
  std::function<void()> on_open;
  std::function<void()> on_end;
  std::function<void()> on_first_delivery;
  std::function<void()> on_duration_changed;
  bool ended = false;
};

class EvidenceCollector final : public penumbra::EvidenceRecorder {
 public:
  void Record(const penumbra::EvidenceRecord& record) noexcept override {
    records_.push_back(record);
  }
  [[nodiscard]] int64_t NowNs() const noexcept override { return 0; }

  [[nodiscard]] std::vector<penumbra::EvidenceRecord> Renditions() const {
    std::vector<penumbra::EvidenceRecord> renditions;
    std::ranges::copy_if(records_, std::back_inserter(renditions),
                         [](const penumbra::EvidenceRecord& record) {
                           return record.kind ==
                                  penumbra::EvidenceKind::kRendition;
                         });
    return renditions;
  }

  [[nodiscard]] size_t Count() const { return records_.size(); }

 private:
  std::vector<penumbra::EvidenceRecord> records_;
};

int64_t SamplePtsUs(const penumbra::EncodedSample& sample) {
  const auto time =
      penumbra::ToMediaTime(sample.pts, penumbra::Rounding::kNearest);
  return time.has_value() ? time->InMicroseconds() : penumbra::kEvidenceUnknown;
}

class ScriptedAbrPolicy final : public abr::AbrPolicy {
 public:
  explicit ScriptedAbrPolicy(const RecordingSink* sink) : sink_(sink) {}

  [[nodiscard]] abr::AbrDecision Decide(
      const abr::AbrSnapshot& snapshot) const override {
    if (snapshot.current_rendition_id == 0) {
      abr::AbrDecision startup;
      startup.rendition_id = 1;
      startup.reason = abr::AbrReason::kStartup;
      return startup;
    }
    snapshots.push_back(snapshot);
    if (choice != 1 && !decided_at.has_value()) {
      decided_at = sink_->position;
    }
    abr::AbrDecision decision;
    decision.rendition_id = choice;
    decision.reason = abr::AbrReason::kThroughput;
    decision.abandon_in_flight_segment = abandon && choice != 1;
    return decision;
  }

  std::uint64_t choice = 1;
  bool abandon = false;
  mutable std::vector<abr::AbrSnapshot> snapshots;
  mutable std::optional<penumbra::MediaTime> decided_at;

 private:
  const RecordingSink* sink_;
};

class ClosingSink final : public RecordingSink {
 public:
  void OnOpened(SourceDescription value) override {
    RecordingSink::OnOpened(std::move(value));
    if (close_on_open) {
      close();
    }
  }
  void OnSamples(penumbra::SeekTicket ticket, uint32_t track_id,
                 std::vector<penumbra::EncodedSample> values) override {
    RecordingSink::OnSamples(ticket, track_id, std::move(values));
    if (!close_on_open) {
      close();
    }
  }
  std::function<void()> close;
  bool close_on_open = false;
};

std::shared_ptr<const manifest::Track> MakeVideoTrack(
    const std::string& extension = "m4s", int64_t segment_count = 3,
    std::string id = "video", int64_t segment_seconds = 4,
    const std::string& name = "segment") {
  manifest::ExplicitSegmentIndexParameters parameters;
  parameters.first_sequence_number = 0;
  for (int64_t sequence = 0; sequence < segment_count; ++sequence) {
    manifest::Segment segment;
    segment.sequence_number = sequence;
    segment.start =
        penumbra::MediaTime::FromSeconds(sequence * segment_seconds);
    segment.duration = penumbra::TimeDelta::FromSeconds(segment_seconds);
    segment.uri =
        absl::StrCat("https://cdn.example/", name, sequence, ".", extension);
    parameters.segments.push_back(std::move(segment));
  }
  auto index = manifest::ExplicitSegmentIndex::Create(std::move(parameters));
  EXPECT_TRUE(index.ok());
  manifest::Track track;
  track.id = manifest::TrackId(std::move(id));
  track.bandwidth_bps = 1'000'000;
  manifest::VideoTrackFormat format;
  format.width = 1280;
  format.height = 720;
  format.frame_rate = penumbra::Rational::Of(30, 1);
  track.format = format;
  track.segments = manifest::SegmentIndexProvider::Resolved(*index);
  return manifest::Freeze(std::move(track));
}

std::shared_ptr<const manifest::Track> MakeAudioTrack(std::string id) {
  manifest::Track track = *MakeVideoTrack("m4s", 1, std::move(id));
  track.format = manifest::AudioTrackFormat{
      .sample_rate = 48000,
      .channels = {.channel_count = 2, .object_based = false}};
  return manifest::Freeze(std::move(track));
}

std::shared_ptr<const manifest::Track> MakeTrackAt(const std::string& id,
                                                   penumbra::StreamType type,
                                                   int64_t start,
                                                   std::string uri) {
  manifest::Track track = type == penumbra::StreamType::kAudio
                              ? *MakeAudioTrack(id)
                              : *MakeVideoTrack("m4s", 1, id);
  manifest::ExplicitSegmentIndexParameters parameters;
  manifest::Segment segment;
  segment.sequence_number = 0;
  segment.start = penumbra::MediaTime::FromSeconds(start);
  segment.duration = penumbra::TimeDelta::FromSeconds(4);
  segment.uri = std::move(uri);
  parameters.segments.push_back(std::move(segment));
  auto index = manifest::ExplicitSegmentIndex::Create(std::move(parameters));
  EXPECT_TRUE(index.ok());
  track.segments = manifest::SegmentIndexProvider::Resolved(*index);
  return manifest::Freeze(std::move(track));
}

std::shared_ptr<const manifest::Track> MakeHlsAudioTrack(std::string uri) {
  manifest::ExplicitSegmentIndexParameters parameters;
  manifest::Segment segment;
  segment.sequence_number = 0;
  segment.start = penumbra::MediaTime::Zero();
  segment.duration = penumbra::TimeDelta::FromSeconds(4);
  segment.uri = std::move(uri);
  parameters.segments.push_back(std::move(segment));
  auto index = manifest::ExplicitSegmentIndex::Create(std::move(parameters));
  EXPECT_TRUE(index.ok());
  manifest::Track track = *MakeAudioTrack("packed-audio");
  track.segments = manifest::SegmentIndexProvider::Resolved(*index);
  manifest::HlsTrackExtension extension;
  extension.pathway_id = "primary";
  track.extension = std::move(extension);
  return manifest::Freeze(std::move(track));
}

std::shared_ptr<const manifest::Track> MakeHlsTrack(std::string id,
                                                    std::string uri,
                                                    std::string pathway) {
  manifest::ExplicitSegmentIndexParameters parameters;
  manifest::Segment segment;
  segment.sequence_number = 0;
  segment.start = penumbra::MediaTime::Zero();
  segment.duration = penumbra::TimeDelta::FromSeconds(4);
  segment.uri = std::move(uri);
  parameters.segments.push_back(std::move(segment));
  auto index = manifest::ExplicitSegmentIndex::Create(std::move(parameters));
  EXPECT_TRUE(index.ok());
  manifest::Track track = *MakeVideoTrack("ts", 1, std::move(id));
  track.segments = manifest::SegmentIndexProvider::Resolved(*index);
  manifest::HlsTrackExtension extension;
  extension.pathway_id = std::move(pathway);
  extension.stable_variant_id = "stable-variant";
  track.extension = std::move(extension);
  return manifest::Freeze(std::move(track));
}

std::shared_ptr<abr::BandwidthEstimator> StartOnTheFirstRendition(
    AdaptiveSourceConfig& config) {
  abr::BandwidthEstimatorConfig fast;
  fast.default_bandwidth_bps = 1'000'000'000;
  std::shared_ptr<abr::BandwidthEstimator> estimator =
      abr::CreateBandwidthEstimator(fast);
  config.bandwidth_estimator = estimator;
  return estimator;
}

void SlowTheLinkToTheDefaultEstimate(abr::BandwidthEstimator& estimator) {
  estimator.Reconfigure(abr::BandwidthEstimatorConfig{});
}

AdaptiveSourceConfig MakeConfig(base::TestTaskEnvironment& environment) {
  manifest::Presentation presentation;
  presentation.protocol = manifest::Protocol::kDash;
  presentation.type = manifest::PresentationType::kStatic;
  presentation.duration = penumbra::TimeDelta::FromSeconds(12);
  manifest::SwitchingSet set;
  set.id = manifest::SwitchingSetId("video");
  set.type = penumbra::StreamType::kVideo;
  set.tracks.push_back(MakeVideoTrack());
  manifest::Period period;
  period.id = manifest::PeriodId("period");
  period.start = penumbra::MediaTime::Zero();
  period.duration = presentation.duration;
  period.switching_sets.push_back(manifest::Freeze(std::move(set)));
  presentation.periods.push_back(manifest::Freeze(std::move(period)));

  AdaptiveSourceConfig config;
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  config.manifest_url = "https://cdn.example/manifest.mpd";
  config.transport = std::make_shared<EmptyTransport>();
  config.runner =
      environment.CreateSequencedTaskRunner(base::TaskPriority::kControl);
  config.clock = &environment.clock();
  config.jitter = std::make_shared<fetch::SeededJitter>(1);
  return config;
}

manifest::HlsRendition MakeHlsAudioRendition(std::string group,
                                             std::string name,
                                             std::string language,
                                             std::string uri) {
  manifest::HlsRendition rendition;
  rendition.type = manifest::RenditionType::kAudio;
  rendition.group_id = std::move(group);
  rendition.name = std::move(name);
  rendition.language = std::move(language);
  rendition.uri = std::move(uri);
  return rendition;
}

AdaptiveSourceConfig MakeHlsAudioConfig(
    base::TestTaskEnvironment& environment,
    const std::vector<manifest::HlsRendition>& renditions,
    const manifest::TrackId& initial) {
  AdaptiveSourceConfig config = MakeConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  presentation.protocol = manifest::Protocol::kHls;
  presentation.hls = manifest::HlsPresentationExtension{};
  presentation.hls->renditions = renditions;
  manifest::Period period;
  period.id = manifest::PeriodId("period");
  period.start = penumbra::MediaTime::Zero();
  period.duration = presentation.duration;
  std::vector<manifest::SwitchingSet> sets;
  for (const auto& rendition : renditions) {
    std::string characteristics;
    for (const auto& value : rendition.characteristics) {
      if (!characteristics.empty()) {
        characteristics.push_back(',');
      }
      characteristics += value;
    }
    const manifest::HlsRenditionKey key{
        .type = rendition.type,
        .group_id = rendition.group_id,
        .name = rendition.name,
        .language = rendition.language.value_or(""),
        .characteristics = std::move(characteristics)};
    const auto set_id = manifest::HlsRenditionSwitchingSetId(key);
    auto set = std::ranges::find(sets, set_id, &manifest::SwitchingSet::id);
    if (set == sets.end()) {
      manifest::SwitchingSet created;
      created.id = set_id;
      created.type = penumbra::StreamType::kAudio;
      created.label = rendition.name;
      created.language = rendition.language.value_or("");
      sets.push_back(std::move(created));
      set = sets.end() - 1;
    }
    manifest::Track track =
        *MakeTrackAt(manifest::HlsRenditionTrackId(key).Value(),
                     penumbra::StreamType::kAudio, 0, *rendition.uri);
    track.bandwidth_bps.reset();
    manifest::HlsTrackExtension extension;
    extension.associated_language = rendition.associated_language;
    extension.characteristics = rendition.characteristics;
    track.extension = std::move(extension);
    set->tracks.push_back(manifest::Freeze(std::move(track)));
  }
  for (auto& set : sets) {
    period.switching_sets.push_back(manifest::Freeze(std::move(set)));
  }
  presentation.periods.clear();
  presentation.periods.push_back(manifest::Freeze(std::move(period)));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  config.initial_audio_track = initial;
  config.recovery.backoff.max_attempts = 0;
  return config;
}

AdaptiveSourceConfig MakeTwoPeriodVideoConfig(
    base::TestTaskEnvironment& environment) {
  AdaptiveSourceConfig config = MakeConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  presentation.duration = penumbra::TimeDelta::FromSeconds(8);
  presentation.periods.clear();
  for (int64_t period_index = 0; period_index < 2; ++period_index) {
    manifest::Period period;
    period.id = manifest::PeriodId(std::to_string(period_index));
    period.start = penumbra::MediaTime::FromSeconds(period_index * 4);
    period.duration = penumbra::TimeDelta::FromSeconds(4);
    manifest::SwitchingSet video;
    video.id = manifest::SwitchingSetId("video");
    video.type = penumbra::StreamType::kVideo;
    video.tracks.push_back(MakeTrackAt(
        "video", penumbra::StreamType::kVideo, period_index * 4,
        "https://cdn.example/period" + std::to_string(period_index) + ".m4s"));
    period.switching_sets.push_back(manifest::Freeze(std::move(video)));
    presentation.periods.push_back(manifest::Freeze(std::move(period)));
  }
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  config.transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  return config;
}

AdaptiveSourceConfig MakeGappedDashConfig(
    base::TestTaskEnvironment& environment) {
  AdaptiveSourceConfig config = MakeTwoPeriodVideoConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  presentation.duration = penumbra::TimeDelta::FromSeconds(12);
  manifest::Period second = *presentation.periods.back();
  second.start = penumbra::MediaTime::FromSeconds(8);
  manifest::SwitchingSet video = *second.switching_sets.front();
  video.tracks.front() = MakeTrackAt("video", penumbra::StreamType::kVideo, 8,
                                     "https://cdn.example/period1.m4s");
  second.switching_sets.front() = manifest::Freeze(std::move(video));
  presentation.periods.back() = manifest::Freeze(std::move(second));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  return config;
}

std::vector<uint8_t> ReadFixture(const std::string& name) {
  std::ifstream input(std::string(LUX_ADAPTIVE_FIXTURE_DIR) + "/" + name,
                      std::ios::binary);
  return {std::istreambuf_iterator<char>(input),
          std::istreambuf_iterator<char>()};
}

penumbra::test::HttpScript BodyScript(std::string body) {
  penumbra::test::HttpScript script;
  script.request_start = absl::ZeroDuration();
  script.response_start = absl::Milliseconds(1);
  script.completion = absl::Milliseconds(2);
  script.chunks.push_back(
      {.data = penumbra::SharedBytes::Adopt(
           std::vector<std::uint8_t>(body.begin(), body.end())),
       .arrival_time = absl::Milliseconds(2)});
  return script;
}

std::shared_ptr<const manifest::Presentation> DirectHlsPresentation(
    const std::string& uri) {
  const std::string body =
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n#EXT-X-MEDIA-SEQUENCE:0\n"
      "#EXTINF:4,\nsegment0.ts\n";
  manifest::HlsParserOptions options;
  options.base_uri = uri;
  auto parsed = manifest::ParseHlsPlaylist(body, options);
  if (!parsed.ok()) {
    return nullptr;
  }
  return std::make_shared<const manifest::Presentation>(std::move(*parsed));
}

std::shared_ptr<const manifest::Presentation> HlsAudioVideoPresentation(
    bool alternate) {
  manifest::Presentation presentation;
  presentation.protocol = manifest::Protocol::kHls;
  presentation.type = manifest::PresentationType::kDynamic;
  presentation.duration = penumbra::TimeDelta::Unknown();
  manifest::LiveInfo live;
  live.window_start = penumbra::MediaTime::Zero();
  live.window_end = penumbra::MediaTime::Zero();
  presentation.live = live;
  auto deferred = [](manifest::Track track, const std::string& uri,
                     const std::string& pathway) {
    manifest::IndexLocation location;
    location.source = manifest::IndexLocation::Source::kHlsMediaPlaylist;
    location.uri = uri;
    track.segments = manifest::SegmentIndexProvider::Deferred(location);
    manifest::HlsTrackExtension extension;
    extension.pathway_id = pathway;
    extension.stable_variant_id = track.type() == penumbra::StreamType::kVideo
                                      ? "video-stable"
                                      : "audio-stable";
    track.extension = std::move(extension);
    return manifest::Freeze(std::move(track));
  };
  manifest::SwitchingSet video;
  video.id = manifest::SwitchingSetId("video");
  video.type = penumbra::StreamType::kVideo;
  video.tracks.push_back(deferred(*MakeVideoTrack("ts", 1, "v"),
                                  "https://cdn.example/video.m3u8", "video"));
  if (alternate) {
    video.tracks.push_back(deferred(*MakeVideoTrack("ts", 1, "alternate"),
                                    "https://cdn.example/alternate.m3u8", "b"));
  }
  manifest::SwitchingSet audio;
  audio.id = manifest::SwitchingSetId("audio");
  audio.type = penumbra::StreamType::kAudio;
  audio.tracks.push_back(
      deferred(*MakeAudioTrack("a"), "https://cdn.example/audio.m3u8", "a"));
  manifest::Period period;
  period.id = manifest::PeriodId("period");
  period.start = penumbra::MediaTime::Zero();
  period.duration = penumbra::TimeDelta::Unknown();
  period.switching_sets.push_back(manifest::Freeze(std::move(video)));
  period.switching_sets.push_back(manifest::Freeze(std::move(audio)));
  presentation.periods.push_back(manifest::Freeze(std::move(period)));
  return std::make_shared<const manifest::Presentation>(
      std::move(presentation));
}

class HlsPlaylistFailureTest : public ::testing::Test {
 protected:
  void Start(bool alternate, int status,
             std::vector<penumbra::HttpHeader> headers = {},
             absl::Duration exclusion = absl::Seconds(300)) {
    AdaptiveSourceConfig config = MakeConfig(environment);
    config.presentation = HlsAudioVideoPresentation(alternate);
    config.manifest_url = "https://cdn.example/master.m3u8";
    config.jitter = std::make_shared<FixedJitter>();
    config.recovery.pathway_exclusion = exclusion;
    runner = config.runner;
    transport = std::make_shared<PlaylistTransport>();
    const std::string playlist =
        "#EXTM3U\n#EXT-X-TARGETDURATION:4\n#EXT-X-MEDIA-SEQUENCE:0\n"
        "#EXTINF:4,\nsegment.ts\n";
    ASSERT_TRUE(transport->alternative->SetScript(BodyScript(playlist)).ok());
    penumbra::test::HttpScript failed;
    failed.status = status;
    failed.headers = std::move(headers);
    ASSERT_TRUE(transport->video->SetScript(BodyScript(playlist)).ok());
    ASSERT_TRUE(
        transport->audio
            ->SetScript(alternate ? BodyScript(playlist) : std::move(failed))
            .ok());
    const auto fixture = ReadFixture("h264_aac.ts");
    ASSERT_FALSE(fixture.empty());
    ASSERT_TRUE(
        transport->media
            ->SetScript(BodyScript(std::string(fixture.begin(), fixture.end())))
            .ok());
    config.transport = transport;
    auto created = AdaptiveSource::Create(std::move(config));
    ASSERT_TRUE(created.ok()) << created.status();
    source = std::move(*created);
    sink = std::make_shared<RecordingSink>();
    runner->PostTask([this] { source->Open(sink); });
    environment.RunUntilIdle();
    ASSERT_EQ(transport->video->Requests().size(), 1U);
    ASSERT_GT(transport->video->Pump(), 0U);
    environment.RunUntilIdle();
    ASSERT_EQ(transport->audio->Requests().size(), 1U);
  }

  void TearDown() override {
    if (source != nullptr) {
      runner->PostTask([this] { source->Close(); });
      environment.RunUntilIdle();
    }
  }

  base::TestTaskEnvironment environment;
  std::shared_ptr<base::SequencedTaskRunner> runner;
  std::shared_ptr<PlaylistTransport> transport;
  std::shared_ptr<RecordingSink> sink;
  std::unique_ptr<AdaptiveSource> source;
};

TEST_F(HlsPlaylistFailureTest, MissingInitialAudioReports404AndStops) {
  Start(false, 404);
  ASSERT_GT(transport->audio->Pump(), 0U);
  environment.RunUntilIdle();
  ASSERT_TRUE(sink->error.has_value());
  EXPECT_EQ(sink->error->context.at("http_status"), "404");
  EXPECT_EQ(sink->error->context.at("cause"), "NOT_FOUND");
  environment.FastForwardBy(absl::Minutes(1));
  EXPECT_EQ(transport->audio->Requests().size(), 1U);
}

TEST_F(HlsPlaylistFailureTest, ServerErrorRetriesWithBackoffThenFails) {
  Start(false, 503);
  for (int attempt = 0; attempt < 4; ++attempt) {
    ASSERT_EQ(transport->audio->Requests().size(),
              static_cast<std::size_t>(attempt + 1));
    ASSERT_GT(transport->audio->Pump(), 0U);
    environment.RunUntilIdle();
    if (attempt == 3) {
      break;
    }
    ASSERT_FALSE(sink->error.has_value())
        << (sink->error.has_value() ? sink->error->context.at("status_message")
                                    : "");
    const absl::Duration delay = absl::Milliseconds(500 * (1 << attempt));
    environment.FastForwardBy(delay - absl::Milliseconds(1));
    EXPECT_EQ(transport->audio->Requests().size(),
              static_cast<std::size_t>(attempt + 1));
    environment.FastForwardBy(absl::Milliseconds(1));
  }
  ASSERT_TRUE(sink->error.has_value());
  EXPECT_EQ(sink->error->context.at("http_status"), "503");
  EXPECT_EQ(sink->error->context.at("attempts"), "3");
  environment.FastForwardBy(absl::Minutes(1));
  EXPECT_EQ(transport->audio->Requests().size(), 4U);
}

TEST_F(HlsPlaylistFailureTest, VideoFailoverRequestsAlternatePlaylist) {
  Start(true, 404);
  ASSERT_GT(transport->audio->Pump(), 0U);
  environment.RunUntilIdle();
  ASSERT_GT(transport->media->Pump(), 0U);
  environment.RunUntilIdle();
  penumbra::test::HttpScript failed;
  failed.status = 404;
  ASSERT_TRUE(transport->video->SetScript(std::move(failed)).ok());
  environment.FastForwardBy(absl::Seconds(4));
  ASSERT_EQ(transport->video->Requests().size(), 2U);
  ASSERT_GT(transport->video->Pump(), 0U);
  environment.RunUntilIdle();
  ASSERT_EQ(transport->alternative->Requests().size(), 1U)
      << (sink->error.has_value() ? sink->error->context.at("status_message")
                                  : "");
  ASSERT_GT(transport->alternative->Pump(), 0U);
  environment.RunUntilIdle();
  EXPECT_FALSE(sink->error.has_value());
  EXPECT_EQ(transport->video->Requests().size(), 2U);
}

TEST_F(HlsPlaylistFailureTest, FailedAlternativesCannotCycleForever) {
  Start(true, 404, {}, absl::ZeroDuration());
  ASSERT_GT(transport->audio->Pump(), 0U);
  environment.RunUntilIdle();
  ASSERT_GT(transport->media->Pump(), 0U);
  environment.RunUntilIdle();
  penumbra::test::HttpScript failed;
  failed.status = 404;
  ASSERT_TRUE(transport->video->SetScript(failed).ok());
  ASSERT_TRUE(transport->alternative->SetScript(std::move(failed)).ok());
  environment.FastForwardBy(absl::Seconds(4));
  ASSERT_EQ(transport->video->Requests().size(), 2U);
  ASSERT_GT(transport->video->Pump(), 0U);
  environment.RunUntilIdle();
  ASSERT_EQ(transport->alternative->Requests().size(), 1U);
  ASSERT_GT(transport->alternative->Pump(), 0U);
  environment.RunUntilIdle();
  ASSERT_TRUE(sink->error.has_value());
  EXPECT_EQ(sink->error->context.at("http_status"), "404");
  environment.FastForwardBy(absl::Minutes(1));
  EXPECT_EQ(transport->video->Requests().size(), 2U);
  EXPECT_EQ(transport->alternative->Requests().size(), 1U);
}

TEST_F(HlsPlaylistFailureTest, RetryAfterHonoredAndSuccessResetsAttempts) {
  Start(false, 503, {{.name = "Retry-After", .value = "2"}});
  ASSERT_GT(transport->audio->Pump(), 0U);
  environment.RunUntilIdle();
  ASSERT_FALSE(sink->error.has_value());
  environment.FastForwardBy(absl::Milliseconds(1999));
  EXPECT_EQ(transport->audio->Requests().size(), 1U);
  const std::string playlist =
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n#EXT-X-MEDIA-SEQUENCE:0\n"
      "#EXTINF:4,\nsegment.ts\n";
  ASSERT_TRUE(transport->audio->SetScript(BodyScript(playlist)).ok());
  environment.FastForwardBy(absl::Milliseconds(1));
  ASSERT_EQ(transport->audio->Requests().size(), 2U);
  ASSERT_GT(transport->audio->Pump(), 0U);
  environment.RunUntilIdle();
  ASSERT_GT(transport->media->Pump(), 0U);
  environment.RunUntilIdle();
  ASSERT_FALSE(sink->error.has_value());
  ASSERT_TRUE(sink->opened);

  penumbra::test::HttpScript failed;
  failed.status = 503;
  ASSERT_TRUE(transport->audio->SetScript(std::move(failed)).ok());
  environment.FastForwardBy(absl::Seconds(2));
  ASSERT_GT(transport->video->Pump(), 0U);
  environment.RunUntilIdle();
  environment.FastForwardBy(absl::Seconds(2));
  ASSERT_GT(transport->video->Pump(), 0U);
  environment.RunUntilIdle();
  ASSERT_EQ(transport->audio->Requests().size(), 3U);
  ASSERT_GT(transport->audio->Pump(), 0U);
  environment.RunUntilIdle();
  ASSERT_FALSE(sink->error.has_value());
  runner->PostTask([this] {
    source->RequestSamples(1, 1, std::numeric_limits<size_t>::max());
  });
  environment.RunUntilIdle();
  EXPECT_FALSE(sink->samples.empty());
  environment.FastForwardBy(absl::Milliseconds(499));
  EXPECT_EQ(transport->audio->Requests().size(), 3U);
  environment.FastForwardBy(absl::Milliseconds(1));
  EXPECT_EQ(transport->audio->Requests().size(), 4U);
}

class OpenFailureSink final : public RecordingSink {
 public:
  void OnOpenFailed(base::ErrorDetail value) override {
    RecordingSink::OnOpenFailed(std::move(value));
    ++failure_count;
    if (close != nullptr) {
      close();
    }
  }
  void OnSourceError(base::ErrorDetail value) override {
    RecordingSink::OnSourceError(std::move(value));
    ++source_error_count;
  }
  size_t failure_count = 0;
  size_t source_error_count = 0;
  std::function<void()> close;
};

TEST(AdaptiveSourceTest, FetcherCreationFailureNotifiesSinkOnce) {
  for (const int mode : {0, 1, 2}) {
    for (const bool close_on_failure : {false, true}) {
      SCOPED_TRACE(mode);
      SCOPED_TRACE(close_on_failure);
      base::TestTaskEnvironment environment;
      AdaptiveSourceConfig config = MakeConfig(environment);
      auto presentation =
          std::make_shared<manifest::Presentation>(*config.presentation);
      if (mode == 1) {
        presentation->protocol = manifest::Protocol::kHls;
      } else if (mode == 2) {
        presentation->type = manifest::PresentationType::kDynamic;
        presentation->duration = penumbra::TimeDelta::Unknown();
        manifest::LiveInfo live;
        live.availability_start_time = absl::UnixEpoch();
        live.window_start = penumbra::MediaTime::Zero();
        live.window_end = penumbra::MediaTime::FromSeconds(12);
        live.time_shift_depth = penumbra::TimeDelta::FromSeconds(10);
        live.suggested_presentation_delay = penumbra::TimeDelta::FromSeconds(2);
        live.target_segment_duration = penumbra::TimeDelta::FromSeconds(4);
        presentation->live = live;
        config.wall_clock = [] {
          return absl::UnixEpoch() + absl::Seconds(10);
        };
      }
      config.presentation = std::move(presentation);
      config.fetch.max_concurrent_requests = 0;
      const auto runner = config.runner;
      auto created = AdaptiveSource::Create(std::move(config));
      ASSERT_TRUE(created.ok()) << created.status();
      auto source = std::move(*created);
      auto sink = std::make_shared<OpenFailureSink>();
      if (close_on_failure) {
        sink->close = [&source] { source->Close(); };
      }
      runner->PostTask([&source, sink] { source->Open(sink); });
      environment.RunUntilIdle();
      EXPECT_FALSE(sink->opened);
      EXPECT_EQ(sink->failure_count, 1U);
      EXPECT_EQ(sink->source_error_count, 0U);
      ASSERT_TRUE(sink->error.has_value());
      EXPECT_EQ(sink->error->code, base::ErrorCode::kManifestInvalid);
      EXPECT_EQ(sink->error->context.at("status"), "INVALID_ARGUMENT");
    }
  }
}

std::vector<uint8_t> AdtsFrame() {
  return {0xff, 0xf1, 0x50, 0x80, 0x01, 0x1f, 0xfc, 0x00};
}

std::vector<uint8_t> Mp3Frame() {
  std::vector<uint8_t> frame(417, 0);
  frame[0] = 0xff;
  frame[1] = 0xfb;
  frame[2] = 0x90;
  frame[3] = 0x64;
  return frame;
}

std::vector<uint8_t> Ac3Frame() {
  std::vector<uint8_t> frame = {0x0b, 0x77, 0x00, 0x00, 0x0a, 0x40, 0xe1};
  frame.resize(320, 0);
  return frame;
}

std::vector<uint8_t> Eac3Frame() {
  return {0x0b, 0x77, 0x00, 0x03, 0x00, 0x58, 0x00, 0x00};
}

std::vector<uint8_t> PackedTimestampTag(uint64_t timestamp) {
  constexpr std::string_view owner =
      "com.apple.streaming.transportStreamTimestamp";
  std::vector<uint8_t> body = {'P', 'R', 'I', 'V'};
  const size_t frame_size = owner.size() + 9;
  body.push_back(static_cast<uint8_t>((frame_size >> 21) & 0x7fU));
  body.push_back(static_cast<uint8_t>((frame_size >> 14) & 0x7fU));
  body.push_back(static_cast<uint8_t>((frame_size >> 7) & 0x7fU));
  body.push_back(static_cast<uint8_t>(frame_size & 0x7fU));
  body.insert(body.end(), {0, 0});
  body.insert(body.end(), owner.begin(), owner.end());
  body.push_back(0);
  for (int shift = 56; shift >= 0; shift -= 8) {
    body.push_back(static_cast<uint8_t>(timestamp >> shift));
  }
  std::vector<uint8_t> tag = {'I', 'D', '3', 4, 0, 0};
  tag.push_back(static_cast<uint8_t>((body.size() >> 21) & 0x7fU));
  tag.push_back(static_cast<uint8_t>((body.size() >> 14) & 0x7fU));
  tag.push_back(static_cast<uint8_t>((body.size() >> 7) & 0x7fU));
  tag.push_back(static_cast<uint8_t>(body.size() & 0x7fU));
  tag.insert(tag.end(), body.begin(), body.end());
  return tag;
}

AdaptiveSourceConfig MakeHlsAudioConfig(base::TestTaskEnvironment& environment,
                                        std::string uri) {
  AdaptiveSourceConfig config = MakeConfig(environment);
  manifest::Presentation presentation;
  presentation.protocol = manifest::Protocol::kHls;
  presentation.type = manifest::PresentationType::kStatic;
  presentation.duration = penumbra::TimeDelta::FromSeconds(4);
  manifest::SwitchingSet set;
  set.id = manifest::SwitchingSetId("audio");
  set.type = penumbra::StreamType::kAudio;
  set.tracks.push_back(MakeHlsAudioTrack(std::move(uri)));
  manifest::Period period;
  period.id = manifest::PeriodId("period");
  period.start = penumbra::MediaTime::Zero();
  period.duration = presentation.duration;
  period.switching_sets.push_back(manifest::Freeze(std::move(set)));
  presentation.periods.push_back(manifest::Freeze(std::move(period)));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  return config;
}

void Append(std::vector<uint8_t>& destination,
            const std::vector<uint8_t>& source) {
  destination.insert(destination.end(), source.begin(), source.end());
}

std::vector<uint8_t> PackedAdtsSegment(uint64_t timestamp, int frames) {
  std::vector<uint8_t> bytes = PackedTimestampTag(timestamp);
  for (int frame = 0; frame < frames; ++frame) {
    Append(bytes, AdtsFrame());
  }
  return bytes;
}

TEST(AdaptiveSourceTest, HlsLiveSourceExposesFetchedSamplesAndLiveTimeline) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  manifest::Presentation presentation;
  presentation.protocol = manifest::Protocol::kHls;
  presentation.type = manifest::PresentationType::kDynamic;
  presentation.duration = penumbra::TimeDelta::FromSeconds(4);
  manifest::LiveInfo live;
  live.window_start = penumbra::MediaTime::Zero();
  live.window_end = penumbra::MediaTime::FromSeconds(4);
  presentation.live = live;
  manifest::SwitchingSet set;
  set.id = manifest::SwitchingSetId("video");
  set.type = penumbra::StreamType::kVideo;
  set.tracks.push_back(MakeVideoTrack("ts", 1));
  set.tracks.push_back(MakeVideoTrack("ts", 1, "video-high"));
  manifest::Period period;
  period.id = manifest::PeriodId("period");
  period.start = penumbra::MediaTime::Zero();
  period.duration = presentation.duration;
  period.switching_sets.push_back(manifest::Freeze(std::move(set)));
  presentation.periods.push_back(manifest::Freeze(std::move(period)));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));

  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  const std::vector<uint8_t> fixture = ReadFixture("h264_aac.ts");
  ASSERT_FALSE(fixture.empty());
  penumbra::test::HttpScript script;
  script.request_start = absl::Milliseconds(0);
  script.response_start = absl::Milliseconds(1);
  script.completion = absl::Milliseconds(2);
  penumbra::HttpChunk chunk;
  chunk.data = penumbra::SharedBytes::Adopt(fixture);
  chunk.arrival_time = absl::Milliseconds(2);
  script.chunks.push_back(std::move(chunk));
  ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
  config.transport = transport;
  auto runner = config.runner;

  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] {
    source->Open(sink);
    EXPECT_TRUE(source
                    ->SelectRendition(fetch::StreamKind::kVideo,
                                      manifest::TrackId("video-high"))
                    .ok());
  });
  environment.RunUntilIdle();
  transport->Pump();
  environment.RunUntilIdle();

  ASSERT_TRUE(sink->opened);
  ASSERT_EQ(sink->description.streams.size(), 2U);
  EXPECT_EQ(sink->description.streams.front().info.type(),
            penumbra::StreamType::kVideo);
  EXPECT_EQ(sink->description.streams.back().info.type(),
            penumbra::StreamType::kAudio);
  EXPECT_EQ(sink->description.duration, penumbra::MediaTime::Infinite());
  EXPECT_FALSE(sink->description.seekable_range.has_value());
  ASSERT_TRUE(sink->description.live.has_value());
  EXPECT_EQ(sink->description.live->window_start, penumbra::MediaTime::Zero());
  EXPECT_EQ(sink->description.live->edge, penumbra::MediaTime::FromSeconds(4));
  EXPECT_EQ(sink->description.live->target_latency,
            penumbra::TimeDelta::FromMilliseconds(3500));
  EXPECT_EQ(sink->description.start_position,
            penumbra::MediaTime::FromMilliseconds(500));
  runner->PostTask([&source] {
    source->RequestSamples(1, 1, std::numeric_limits<size_t>::max());
  });
  environment.RunUntilIdle();
  EXPECT_FALSE(sink->samples.empty());
  EXPECT_EQ(sink->samples.front().track_id, 1U);
  EXPECT_FALSE(sink->error.has_value());
}

TEST(AdaptiveSourceTest, PolicySeesTheTargetLatencyOfALiveSource) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  manifest::Presentation presentation;
  presentation.protocol = manifest::Protocol::kHls;
  presentation.type = manifest::PresentationType::kDynamic;
  presentation.duration = penumbra::TimeDelta::FromSeconds(4);
  manifest::LiveInfo live;
  live.window_start = penumbra::MediaTime::Zero();
  live.window_end = penumbra::MediaTime::FromSeconds(4);
  presentation.live = live;
  manifest::SwitchingSet set;
  set.id = manifest::SwitchingSetId("video");
  set.type = penumbra::StreamType::kVideo;
  set.tracks.push_back(MakeVideoTrack("ts", 1));
  set.tracks.push_back(MakeVideoTrack("ts", 1, "video-high"));
  manifest::Period period;
  period.id = manifest::PeriodId("period");
  period.start = penumbra::MediaTime::Zero();
  period.duration = presentation.duration;
  period.switching_sets.push_back(manifest::Freeze(std::move(set)));
  presentation.periods.push_back(manifest::Freeze(std::move(period)));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  config.fetch.link_min_sample_bytes = 1;

  auto sink = std::make_shared<RecordingSink>();
  auto policy = std::make_shared<ScriptedAbrPolicy>(sink.get());
  config.abr_policy = policy;
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  const std::vector<uint8_t> fixture = ReadFixture("h264_aac.ts");
  ASSERT_FALSE(fixture.empty());
  penumbra::test::HttpScript script;
  script.request_start = absl::Milliseconds(0);
  script.response_start = absl::Milliseconds(1);
  script.completion = absl::Milliseconds(2);
  penumbra::HttpChunk chunk;
  chunk.data = penumbra::SharedBytes::Adopt(fixture);
  chunk.arrival_time = absl::Milliseconds(2);
  script.chunks.push_back(std::move(chunk));
  ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
  config.transport = transport;
  auto runner = config.runner;

  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  runner->PostTask([&source] {
    source->RequestSamples(1, 1, std::numeric_limits<size_t>::max());
  });
  for (int round = 0; round < 4; ++round) {
    environment.RunUntilIdle();
    transport->Pump();
  }
  environment.RunUntilIdle();

  ASSERT_TRUE(sink->opened);
  ASSERT_TRUE(sink->description.live.has_value());
  ASSERT_FALSE(policy->snapshots.empty());
  EXPECT_EQ(policy->snapshots.back().live_target_latency_ms,
            sink->description.live->target_latency.InMicroseconds() / 1000);
  runner->PostTask([&source] { source->Close(); });
  environment.RunUntilIdle();
}

TEST(AdaptiveSourceTest, HlsLiveRefreshLoadsSelectedPlaylistBeforeFetching) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  manifest::Presentation presentation;
  presentation.protocol = manifest::Protocol::kHls;
  presentation.type = manifest::PresentationType::kDynamic;
  presentation.duration = penumbra::TimeDelta::Unknown();
  manifest::LiveInfo live;
  live.window_start = penumbra::MediaTime::Zero();
  live.window_end = penumbra::MediaTime::Zero();
  presentation.live = live;
  manifest::Track video = *MakeVideoTrack("ts", 1);
  manifest::IndexLocation location;
  location.uri = "https://cdn.example/live.m3u8";
  video.segments =
      manifest::SegmentIndexProvider::Deferred(std::move(location));
  manifest::SwitchingSet set;
  set.id = manifest::SwitchingSetId("video");
  set.type = penumbra::StreamType::kVideo;
  set.tracks.push_back(manifest::Freeze(std::move(video)));
  manifest::Period period;
  period.id = manifest::PeriodId("period");
  period.start = penumbra::MediaTime::Zero();
  period.duration = penumbra::TimeDelta::Unknown();
  period.switching_sets.push_back(manifest::Freeze(std::move(set)));
  presentation.periods.push_back(manifest::Freeze(std::move(period)));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  config.manifest_url = "https://cdn.example/master.m3u8";

  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  const std::string playlist =
      "#EXTM3U\n"
      "#EXT-X-TARGETDURATION:4\n"
      "#EXT-X-MEDIA-SEQUENCE:0\n"
      "#EXTINF:4,\nsegment0.ts\n"
      "#EXTINF:4,\nsegment1.ts\n"
      "#EXTINF:4,\nsegment2.ts\n"
      "#EXTINF:4,\nsegment3.ts\n"
      "#EXTINF:4,\nsegment4.ts\n";
  penumbra::test::HttpScript playlist_script;
  playlist_script.request_start = absl::Milliseconds(0);
  playlist_script.response_start = absl::Milliseconds(1);
  playlist_script.completion = absl::Milliseconds(2);
  penumbra::HttpChunk playlist_chunk;
  playlist_chunk.data = penumbra::SharedBytes::Adopt(
      std::vector<uint8_t>(playlist.begin(), playlist.end()));
  playlist_chunk.arrival_time = absl::Milliseconds(2);
  playlist_script.chunks.push_back(std::move(playlist_chunk));
  ASSERT_TRUE(transport->SetScript(std::move(playlist_script)).ok());
  config.transport = transport;
  auto runner = config.runner;

  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  ASSERT_EQ(transport->Requests().size(), 1U);
  EXPECT_EQ(transport->Requests()[0].url, "https://cdn.example/live.m3u8");

  const std::vector<uint8_t> fixture = ReadFixture("h264_aac.ts");
  ASSERT_FALSE(fixture.empty());
  penumbra::test::HttpScript segment_script;
  segment_script.request_start = absl::Milliseconds(0);
  segment_script.response_start = absl::Milliseconds(1);
  segment_script.completion = absl::Milliseconds(2);
  penumbra::HttpChunk segment_chunk;
  segment_chunk.data = penumbra::SharedBytes::Adopt(fixture);
  segment_chunk.arrival_time = absl::Milliseconds(2);
  segment_script.chunks.push_back(std::move(segment_chunk));
  ASSERT_TRUE(transport->Pump() > 0U);
  ASSERT_TRUE(transport->SetScript(std::move(segment_script)).ok());
  environment.RunUntilIdle();
  transport->Pump();
  environment.RunUntilIdle();

  const std::vector<penumbra::HttpRequest> requests = transport->Requests();
  ASSERT_GE(requests.size(), 2U);
  EXPECT_EQ(requests[1].url, "https://cdn.example/segment2.ts");
  ASSERT_TRUE(sink->opened);
  runner->PostTask([&source] { source->Close(); });
  environment.RunUntilIdle();
}

TEST(AdaptiveSourceTest,
     HlsVodMasterWaitsForEverySelectedPlaylistBeforeFetching) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  config.presentation = HlsAudioVideoPresentation(false);
  config.manifest_url = "https://cdn.example/master.m3u8";
  auto runner = config.runner;
  auto transport = std::make_shared<PlaylistTransport>();
  const std::string playlist =
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n#EXT-X-MEDIA-SEQUENCE:0\n"
      "#EXTINF:4,\nsegment.ts\n#EXT-X-ENDLIST\n";
  ASSERT_TRUE(transport->video->SetScript(BodyScript(playlist)).ok());
  ASSERT_TRUE(transport->audio->SetScript(BodyScript(playlist)).ok());
  const auto fixture = ReadFixture("h264_aac.ts");
  ASSERT_FALSE(fixture.empty());
  ASSERT_TRUE(
      transport->media
          ->SetScript(BodyScript(std::string(fixture.begin(), fixture.end())))
          .ok());
  config.transport = transport;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  ASSERT_EQ(transport->video->Requests().size(), 1U);
  ASSERT_GT(transport->video->Pump(), 0U);
  environment.RunUntilIdle();
  ASSERT_EQ(transport->audio->Requests().size(), 1U);
  EXPECT_TRUE(transport->media->Requests().empty());
  ASSERT_GT(transport->audio->Pump(), 0U);
  environment.RunUntilIdle();
  ASSERT_EQ(transport->media->Requests().size(), 2U);
  for (const penumbra::HttpRequest& request : transport->media->Requests()) {
    EXPECT_EQ(request.url, "https://cdn.example/segment.ts");
  }
  EXPECT_FALSE(sink->error.has_value());
  runner->PostTask([&source] { source->Close(); });
  environment.RunUntilIdle();
}

TEST(AdaptiveSourceTest,
     HlsVodMasterBecomesStaticWithADurationAfterItsPlaylistLoads) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  manifest::Presentation presentation;
  presentation.protocol = manifest::Protocol::kHls;
  presentation.type = manifest::PresentationType::kDynamic;
  presentation.duration = penumbra::TimeDelta::Unknown();
  manifest::LiveInfo live;
  live.window_start = penumbra::MediaTime::Zero();
  live.window_end = penumbra::MediaTime::Zero();
  presentation.live = live;
  manifest::Track video = *MakeVideoTrack("ts", 1);
  manifest::IndexLocation location;
  location.uri = "https://cdn.example/live.m3u8";
  video.segments =
      manifest::SegmentIndexProvider::Deferred(std::move(location));
  manifest::SwitchingSet set;
  set.id = manifest::SwitchingSetId("video");
  set.type = penumbra::StreamType::kVideo;
  set.tracks.push_back(manifest::Freeze(std::move(video)));
  manifest::Period period;
  period.id = manifest::PeriodId("period");
  period.start = penumbra::MediaTime::Zero();
  period.duration = penumbra::TimeDelta::Unknown();
  period.switching_sets.push_back(manifest::Freeze(std::move(set)));
  presentation.periods.push_back(manifest::Freeze(std::move(period)));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  config.manifest_url = "https://cdn.example/master.m3u8";

  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  const std::string playlist =
      "#EXTM3U\n"
      "#EXT-X-TARGETDURATION:4\n"
      "#EXT-X-MEDIA-SEQUENCE:0\n"
      "#EXTINF:4,\nsegment0.ts\n"
      "#EXTINF:4,\nsegment1.ts\n"
      "#EXTINF:4,\nsegment2.ts\n"
      "#EXTINF:4,\nsegment3.ts\n"
      "#EXTINF:4,\nsegment4.ts\n"
      "#EXT-X-ENDLIST\n";
  penumbra::test::HttpScript playlist_script;
  playlist_script.request_start = absl::Milliseconds(0);
  playlist_script.response_start = absl::Milliseconds(1);
  playlist_script.completion = absl::Milliseconds(2);
  penumbra::HttpChunk playlist_chunk;
  playlist_chunk.data = penumbra::SharedBytes::Adopt(
      std::vector<uint8_t>(playlist.begin(), playlist.end()));
  playlist_chunk.arrival_time = absl::Milliseconds(2);
  playlist_script.chunks.push_back(std::move(playlist_chunk));
  ASSERT_TRUE(transport->SetScript(std::move(playlist_script)).ok());
  config.transport = transport;
  auto runner = config.runner;

  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  ASSERT_EQ(transport->Requests().size(), 1U);
  EXPECT_EQ(transport->Requests()[0].url, "https://cdn.example/live.m3u8");

  const std::vector<uint8_t> fixture = ReadFixture("h264_aac.ts");
  ASSERT_FALSE(fixture.empty());
  penumbra::test::HttpScript segment_script;
  segment_script.request_start = absl::Milliseconds(0);
  segment_script.response_start = absl::Milliseconds(1);
  segment_script.completion = absl::Milliseconds(2);
  penumbra::HttpChunk segment_chunk;
  segment_chunk.data = penumbra::SharedBytes::Adopt(fixture);
  segment_chunk.arrival_time = absl::Milliseconds(2);
  segment_script.chunks.push_back(std::move(segment_chunk));
  ASSERT_TRUE(transport->Pump() > 0U);
  ASSERT_TRUE(transport->SetScript(std::move(segment_script)).ok());
  environment.RunUntilIdle();
  transport->Pump();
  environment.RunUntilIdle();

  const std::vector<penumbra::HttpRequest> requests = transport->Requests();
  ASSERT_GE(requests.size(), 2U);
  EXPECT_EQ(requests[1].url, "https://cdn.example/segment0.ts");
  EXPECT_FALSE(sink->error.has_value());
  ASSERT_TRUE(sink->opened);
  EXPECT_EQ(sink->description.duration,
            penumbra::MediaTime::FromMicroseconds(20'000'000));
  runner->PostTask([&source] { source->Close(); });
  environment.RunUntilIdle();
}

TEST(AdaptiveSourceTest,
     HlsSlidingRefreshContinuesSamplesWithExtensionlessPlaylistUri) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  const std::string playlist_uri = "https://cdn.example/live";
  const auto playlist = [](int first_sequence, int count) {
    std::string body =
        "#EXTM3U\n#EXT-X-TARGETDURATION:4\n#EXT-X-MEDIA-SEQUENCE:" +
        std::to_string(first_sequence) + "\n";
    for (int offset = 0; offset < count; ++offset) {
      body.append("#EXTINF:4,\nsegment");
      body.append(std::to_string(first_sequence + offset));
      body.append(".ts\n");
    }
    return body;
  };
  manifest::HlsParserOptions options;
  options.base_uri = playlist_uri;
  const auto parsed = manifest::ParseHlsPlaylist(playlist(0, 1), options);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  ASSERT_TRUE(parsed->hls.has_value());
  ASSERT_TRUE(parsed->hls->media_playlist_uri.has_value());
  EXPECT_EQ(*parsed->hls->media_playlist_uri, playlist_uri);
  config.presentation = std::make_shared<const manifest::Presentation>(*parsed);
  config.manifest_url = playlist_uri;
  config.initial_position = penumbra::MediaTime::FromMilliseconds(100);

  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  ASSERT_TRUE(transport->SetScript(BodyScript(playlist(0, 1))).ok());
  config.transport = transport;
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  ASSERT_EQ(transport->Requests().size(), 1U);
  EXPECT_EQ(transport->Requests()[0].url, playlist_uri);

  ASSERT_GT(transport->Pump(), 0U);
  const std::vector<uint8_t> first_fixture = ReadFixture("hls_sliding_0.ts");
  const std::vector<uint8_t> next_fixture = ReadFixture("hls_sliding_1.ts");
  ASSERT_FALSE(first_fixture.empty());
  ASSERT_FALSE(next_fixture.empty());
  ASSERT_TRUE(transport
                  ->SetScript(BodyScript(
                      std::string(first_fixture.begin(), first_fixture.end())))
                  .ok());
  environment.RunUntilIdle();
  ASSERT_GT(transport->Pump(), 0U);
  environment.RunUntilIdle();
  ASSERT_TRUE(sink->opened);
  ASSERT_FALSE(sink->error.has_value());

  runner->PostTask([&source] {
    source->RequestSamples(1, 1, std::numeric_limits<size_t>::max());
  });
  environment.RunUntilIdle();
  ASSERT_FALSE(sink->samples.empty());
  const auto first_end = penumbra::ToMediaTime(sink->samples.back().pts,
                                               penumbra::Rounding::kDown);
  ASSERT_TRUE(first_end.has_value());
  const std::size_t sample_count_before = sink->samples.size();

  ASSERT_TRUE(transport->SetScript(BodyScript(playlist(1, 2))).ok());
  environment.FastForwardBy(absl::Seconds(4));
  const std::vector<penumbra::HttpRequest> before_refresh =
      transport->Requests();
  ASSERT_GE(before_refresh.size(), 2U);
  EXPECT_EQ(before_refresh.back().url, playlist_uri);
  ASSERT_GT(transport->Pump(), 0U);
  ASSERT_TRUE(transport
                  ->SetScript(BodyScript(
                      std::string(next_fixture.begin(), next_fixture.end())))
                  .ok());
  environment.RunUntilIdle();
  ASSERT_GT(transport->Pump(), 0U);
  environment.RunUntilIdle();
  ASSERT_FALSE(sink->error.has_value());

  const SeekPoint slid = source->ResolveSeek(
      penumbra::MediaTime::Zero(), SeekMode::kFast, FastSeekSnap::kPrevious);
  EXPECT_EQ(slid.presentation_time, penumbra::MediaTime::FromSeconds(4));
  EXPECT_EQ(slid.decode_time, penumbra::MediaTime::FromSeconds(4));
  std::string request_urls;
  for (const penumbra::HttpRequest& request : transport->Requests()) {
    request_urls.append(request.url).push_back('\n');
  }
  EXPECT_NE(request_urls.find("segment1.ts"), std::string::npos)
      << request_urls;
  runner->PostTask([&source] {
    source->RequestSamples(1, 1, std::numeric_limits<size_t>::max());
  });
  environment.RunUntilIdle();
  ASSERT_GT(sink->samples.size(), sample_count_before) << request_urls;
  const auto continued = penumbra::ToMediaTime(sink->samples.back().pts,
                                               penumbra::Rounding::kDown);
  ASSERT_TRUE(continued.has_value());
  EXPECT_GT(*continued, *first_end);
  EXPECT_FALSE(sink->error.has_value());
  runner->PostTask([&source] { source->Close(); });
  environment.RunUntilIdle();
}

std::string SlidingLivePlaylist(int first_sequence, int count,
                                const std::string& extra_header = {}) {
  std::string body = "#EXTM3U\n" + extra_header +
                     "#EXT-X-TARGETDURATION:4\n#EXT-X-MEDIA-SEQUENCE:" +
                     std::to_string(first_sequence) + "\n";
  for (int offset = 0; offset < count; ++offset) {
    body.append("#EXTINF:4,\nsegment");
    body.append(std::to_string(first_sequence + offset));
    body.append(".ts\n");
  }
  return body;
}

struct SlidingLiveScenario {
  static constexpr const char* kPlaylistUri = "https://cdn.example/live";

  void Start(const std::string& first_fixture, bool include_credentials) {
    const std::vector<uint8_t> fixture = ReadFixture(first_fixture);
    ASSERT_FALSE(fixture.empty());
    StartWithSegment(fixture, include_credentials);
  }

  void StartWithSegment(const std::vector<uint8_t>& fixture,
                        bool include_credentials) {
    AdaptiveSourceConfig config = MakeConfig(environment);
    config.fetch.include_credentials = include_credentials;
    manifest::HlsParserOptions options;
    options.base_uri = kPlaylistUri;
    const auto parsed =
        manifest::ParseHlsPlaylist(SlidingLivePlaylist(0, 1), options);
    ASSERT_TRUE(parsed.ok()) << parsed.status();
    config.presentation =
        std::make_shared<const manifest::Presentation>(*parsed);
    config.manifest_url = kPlaylistUri;
    config.initial_position = penumbra::MediaTime::FromMilliseconds(100);
    ASSERT_TRUE(
        transport->SetScript(BodyScript(SlidingLivePlaylist(0, 1))).ok());
    config.transport = transport;
    runner = config.runner;
    auto created = AdaptiveSource::Create(std::move(config));
    ASSERT_TRUE(created.ok()) << created.status();
    source = std::move(*created);
    runner->PostTask([this] { source->Open(sink); });
    environment.RunUntilIdle();
    ASSERT_EQ(transport->Requests().size(), 1U);
    ASSERT_GT(transport->Pump(), 0U);
    ASSERT_TRUE(
        transport
            ->SetScript(BodyScript(std::string(fixture.begin(), fixture.end())))
            .ok());
    environment.RunUntilIdle();
    ASSERT_GT(transport->Pump(), 0U);
    environment.RunUntilIdle();
    ASSERT_TRUE(sink->opened);
    ASSERT_FALSE(sink->error.has_value());
  }

  void Slide(const std::string& playlist, const std::string& next_fixture) {
    const std::vector<uint8_t> fixture = ReadFixture(next_fixture);
    ASSERT_FALSE(fixture.empty());
    SlideWithSegment(playlist, fixture);
  }

  void SlideWithSegment(const std::string& playlist,
                        const std::vector<uint8_t>& fixture) {
    ASSERT_TRUE(transport->SetScript(BodyScript(playlist)).ok());
    environment.FastForwardBy(absl::Seconds(4));
    ASSERT_GT(transport->Pump(), 0U);
    ASSERT_TRUE(
        transport
            ->SetScript(BodyScript(std::string(fixture.begin(), fixture.end())))
            .ok());
    environment.RunUntilIdle();
    ASSERT_GT(transport->Pump(), 0U);
    environment.RunUntilIdle();
  }

  void RequestSamples() {
    runner->PostTask([this] {
      source->RequestSamples(1, 1, std::numeric_limits<size_t>::max());
    });
    environment.RunUntilIdle();
  }

  void Close() {
    runner->PostTask([this] { source->Close(); });
    environment.RunUntilIdle();
  }

  base::TestTaskEnvironment environment;
  std::shared_ptr<penumbra::test::FakeHttpTransport> transport =
      std::make_shared<penumbra::test::FakeHttpTransport>();
  std::shared_ptr<base::SequencedTaskRunner> runner;
  std::unique_ptr<AdaptiveSource> source;
  std::shared_ptr<RecordingSink> sink = std::make_shared<RecordingSink>();
};

TEST(AdaptiveSourceTest, HlsLiveRefreshPublishesTheSlidingLiveTimeline) {
  SlidingLiveScenario scenario;
  scenario.Start("hls_sliding_0.ts", false);
  EXPECT_FALSE(scenario.sink->description.seekable_range.has_value());
  ASSERT_TRUE(scenario.sink->description.live.has_value());
  const LiveTimeline opened = *scenario.sink->description.live;
  EXPECT_EQ(opened.window_start, penumbra::MediaTime::Zero());
  EXPECT_EQ(opened.edge, penumbra::MediaTime::FromSeconds(4));
  EXPECT_EQ(opened.edge_step, penumbra::TimeDelta::FromSeconds(4));
  EXPECT_EQ(opened.target_latency, penumbra::TimeDelta::FromSeconds(12));
  EXPECT_EQ(scenario.sink->description.start_position,
            penumbra::MediaTime::FromMilliseconds(100));
  EXPECT_TRUE(scenario.sink->live_timelines.empty());

  scenario.Slide(SlidingLivePlaylist(1, 2), "hls_sliding_1.ts");
  ASSERT_FALSE(scenario.sink->error.has_value());
  ASSERT_FALSE(scenario.sink->live_timelines.empty());
  const std::optional<LiveTimeline> latest =
      scenario.sink->live_timelines.back();
  ASSERT_TRUE(latest.has_value());
  EXPECT_EQ(latest->window_start, penumbra::MediaTime::FromSeconds(4));
  EXPECT_EQ(latest->edge, penumbra::MediaTime::FromSeconds(12));
  EXPECT_EQ(latest->target_latency, opened.target_latency);
  EXPECT_TRUE(scenario.sink->seekable_ranges.empty());

  const std::size_t published = scenario.sink->live_timelines.size();
  scenario.environment.FastForwardBy(absl::Seconds(1));
  EXPECT_EQ(scenario.sink->live_timelines.size(), published);
  scenario.Close();
}

std::string LowLatencyPlaylist(bool parts, bool completed) {
  std::string body =
      "#EXTM3U\n#EXT-X-VERSION:9\n#EXT-X-TARGETDURATION:4\n"
      "#EXT-X-MEDIA-SEQUENCE:0\n"
      "#EXT-X-SERVER-CONTROL:CAN-BLOCK-RELOAD=YES,PART-HOLD-BACK=6\n"
      "#EXT-X-PART-INF:PART-TARGET=2\n"
      "#EXT-X-PROGRAM-DATE-TIME:2026-01-01T00:00:00.000Z\n"
      "#EXTINF:4,\nsegment0.ts\n";
  if (parts) {
    body.append(
        "#EXT-X-PART:DURATION=2,URI=\"segment1.0.ts\",INDEPENDENT=YES\n"
        "#EXT-X-PART:DURATION=2,URI=\"segment1.1.ts\"\n");
  }
  if (completed) {
    body.append("#EXTINF:4,\nsegment1.ts\n");
  }
  return body;
}

TEST(AdaptiveSourceTest, HlsAlternateAudioSwitchUsesItsRenditionReport) {
  constexpr std::string_view master =
      "#EXTM3U\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"audio\",NAME=\"English\","
      "LANGUAGE=\"en\",DEFAULT=YES,AUTOSELECT=YES,URI=\"en.m3u8\"\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"audio\",NAME=\"French\","
      "LANGUAGE=\"fr\",AUTOSELECT=YES,URI=\"fr.m3u8\"\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=1000000,AUDIO=\"audio\"\nvideo.m3u8\n";
  manifest::HlsParserOptions options;
  options.base_uri = "https://cdn.example/master.m3u8";
  auto presentation = manifest::ParseHlsPlaylist(master, options);
  ASSERT_TRUE(presentation.ok()) << presentation.status();
  const auto audio_id = [](std::string name, std::string language) {
    return manifest::HlsRenditionTrackId(
        {.type = manifest::RenditionType::kAudio,
         .group_id = "audio",
         .name = std::move(name),
         .language = std::move(language),
         .characteristics = ""});
  };
  const auto english = audio_id("English", "en");
  const auto french = audio_id("French", "fr");
  base::TestTaskEnvironment environment;
  auto config = MakeConfig(environment);
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(*presentation));
  config.manifest_url = options.base_uri;
  config.initial_audio_track = english;
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();

  ASSERT_TRUE(transport->SetScript(BodyScript(SlidingLivePlaylist(0, 2))).ok());
  runner->PostTask([&] { source->Open(sink); });
  environment.RunUntilIdle();
  ASSERT_EQ(transport->Requests().size(), 1U);
  EXPECT_EQ(transport->Requests()[0].url, "https://cdn.example/video.m3u8");

  const std::string english_playlist =
      LowLatencyPlaylist(true, false) +
      "#EXT-X-RENDITION-REPORT:URI=\"fr.m3u8\",LAST-MSN=1,LAST-PART=0\n";
  ASSERT_GT(transport->Pump(), 0U);
  ASSERT_TRUE(transport->SetScript(BodyScript(english_playlist)).ok());
  environment.RunUntilIdle();
  ASSERT_EQ(transport->Requests().size(), 2U);
  EXPECT_EQ(transport->Requests()[1].url, "https://cdn.example/en.m3u8");
  ASSERT_GT(transport->Pump(), 0U);
  environment.RunUntilIdle();
  ASSERT_FALSE(sink->error.has_value());
  ASSERT_EQ(source->SelectedAudioTrackId(), english.Value());
  const std::string video = source->SelectedVideoTrackId();
  ASSERT_FALSE(video.empty());

  runner->PostTask(
      [&] { EXPECT_TRUE(source->SelectAudioTrack(french.Value())); });
  environment.RunUntilIdle();
  EXPECT_EQ(source->SelectedAudioTrackId(), french.Value());
  EXPECT_EQ(source->SelectedVideoTrackId(), video);
  std::vector<std::string> french_requests;
  for (const auto& request : transport->Requests()) {
    if (request.url.starts_with("https://cdn.example/fr.m3u8")) {
      french_requests.push_back(request.url);
    }
  }
  EXPECT_EQ(french_requests,
            (std::vector<std::string>{
                "https://cdn.example/fr.m3u8?_HLS_msn=1&_HLS_part=0"}));
  runner->PostTask([&] { source->Close(); });
  environment.RunUntilIdle();
}

struct LowLatencyHlsRun {
  std::vector<std::string> video_pts;
  penumbra::MediaTime last_video = penumbra::MediaTime::Zero();
  std::string requests;
  std::optional<LiveTimeline> opened;
  bool failed = false;
};

LowLatencyHlsRun RunLowLatencyHls(bool parts) {
  LowLatencyHlsRun run;
  base::TestTaskEnvironment environment;
  settings::Store store(settings::GetRegistry(), settings::Platform::kLinux);
  EXPECT_TRUE(store
                  .Set(settings::Layer::kIntegrator,
                       settings::kHlsLlBlockingReload, false)
                  .ok());
  AdaptiveSourceConfig config = MakeConfig(environment);
  config.settings = store.TakeSnapshot();
  const std::string uri = "https://cdn.example/live";
  manifest::HlsParserOptions options;
  options.base_uri = uri;
  const std::string playlist = LowLatencyPlaylist(parts, !parts);
  const auto parsed = manifest::ParseHlsPlaylist(playlist, options);
  EXPECT_TRUE(parsed.ok()) << parsed.status();
  if (!parsed.ok()) {
    run.failed = true;
    return run;
  }
  config.presentation = std::make_shared<const manifest::Presentation>(*parsed);
  config.manifest_url = uri;
  config.initial_position = penumbra::MediaTime::FromMilliseconds(100);
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  EXPECT_TRUE(transport->SetScript(BodyScript(playlist)).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  EXPECT_TRUE(created.ok()) << created.status();
  if (!created.ok()) {
    run.failed = true;
    return run;
  }
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  const std::vector<uint8_t> first = ReadFixture("hls_sliding_0.ts");
  const std::vector<uint8_t> second = ReadFixture("hls_sliding_1.ts");
  const size_t half = (second.size() / 376) * 188;
  const auto body = [](const std::vector<uint8_t>& bytes, size_t begin,
                       size_t end) {
    return BodyScript(
        std::string(bytes.begin() + static_cast<std::ptrdiff_t>(begin),
                    bytes.begin() + static_cast<std::ptrdiff_t>(end)));
  };
  const auto step = [&environment,
                     &transport](penumbra::test::HttpScript next) {
    EXPECT_TRUE(transport->SetScript(std::move(next)).ok());
    transport->Pump();
    environment.RunUntilIdle();
  };
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  step(body(first, 0, first.size()));
  if (parts) {
    step(body(second, 0, half));
    step(body(second, half, second.size()));
    step(BodyScript(LowLatencyPlaylist(true, true)));
    transport->Pump();
    environment.RunUntilIdle();
    environment.FastForwardBy(absl::Seconds(4));
    transport->Pump();
    environment.RunUntilIdle();
  } else {
    step(body(second, 0, second.size()));
    transport->Pump();
    environment.RunUntilIdle();
  }
  run.opened = sink->description.live;
  for (int round = 0; round < 8; ++round) {
    runner->PostTask([&source] {
      source->RequestSamples(1, 1, std::numeric_limits<size_t>::max());
    });
    environment.RunUntilIdle();
  }
  for (const auto& sample : sink->samples) {
    if (sample.track_id == 1U) {
      run.video_pts.push_back(sample.pts.ToString());
      run.last_video =
          std::max(run.last_video,
                   penumbra::ToMediaTime(sample.pts, penumbra::Rounding::kDown)
                       .value_or(penumbra::MediaTime::Zero()));
    }
  }
  for (const penumbra::HttpRequest& request : transport->Requests()) {
    run.requests.append(request.url).push_back('\n');
  }
  run.failed = run.failed || sink->error.has_value();
  runner->PostTask([&source] { source->Close(); });
  environment.RunUntilIdle();
  return run;
}

TEST(AdaptiveSourceTest, LowLatencyHlsPartsDemuxLikeTheirWholeSegment) {
  const LowLatencyHlsRun whole = RunLowLatencyHls(false);
  const LowLatencyHlsRun parts = RunLowLatencyHls(true);
  ASSERT_FALSE(whole.failed);
  ASSERT_FALSE(parts.failed);
  for (const char* expected :
       {"/segment0.ts\n", "/segment1.0.ts\n", "/segment1.1.ts\n"}) {
    EXPECT_NE(parts.requests.find(expected), std::string::npos)
        << parts.requests;
  }
  EXPECT_EQ(parts.requests.find("/segment1.ts\n"), std::string::npos)
      << parts.requests;
  EXPECT_NE(whole.requests.find("/segment1.ts\n"), std::string::npos)
      << whole.requests;
  ASSERT_FALSE(whole.video_pts.empty());
  EXPECT_GT(whole.last_video, penumbra::MediaTime::FromSeconds(6));
  EXPECT_EQ(parts.video_pts, whole.video_pts);
  ASSERT_TRUE(parts.opened.has_value());
  EXPECT_EQ(parts.opened->edge, penumbra::MediaTime::FromSeconds(8));
  EXPECT_EQ(parts.opened->target_latency, penumbra::TimeDelta::FromSeconds(6));
}

TEST(AdaptiveSourceTest, HlsLiveEndPublishesDurationThenRangeThenNoTimeline) {
  SlidingLiveScenario scenario;
  scenario.Start("hls_sliding_0.ts", false);
  scenario.Slide(SlidingLivePlaylist(1, 2), "hls_sliding_1.ts");
  ASSERT_FALSE(scenario.sink->error.has_value());
  scenario.sink->timeline_order.clear();

  ASSERT_TRUE(scenario.transport
                  ->SetScript(BodyScript(SlidingLivePlaylist(1, 2) +
                                         "#EXT-X-ENDLIST\n"))
                  .ok());
  scenario.environment.FastForwardBy(absl::Seconds(4));
  ASSERT_GT(scenario.transport->Pump(), 0U);
  scenario.environment.RunUntilIdle();

  ASSERT_FALSE(scenario.sink->error.has_value());
  EXPECT_EQ(scenario.sink->changed_duration,
            penumbra::MediaTime::FromSeconds(12));
  ASSERT_FALSE(scenario.sink->seekable_ranges.empty());
  const std::optional<SeekableRange> range =
      scenario.sink->seekable_ranges.back();
  ASSERT_TRUE(range.has_value());
  EXPECT_EQ(range->start, penumbra::MediaTime::FromSeconds(4));
  EXPECT_EQ(range->end, penumbra::MediaTime::FromSeconds(12));
  ASSERT_FALSE(scenario.sink->live_timelines.empty());
  EXPECT_FALSE(scenario.sink->live_timelines.back().has_value());
  EXPECT_EQ(scenario.sink->timeline_order,
            (std::vector<std::string>{"duration", "seekable", "live"}));
  scenario.Close();
}

TEST(AdaptiveSourceTest, HlsLiveRefreshPlaysAcrossADiscontinuityInTheWindow) {
  SlidingLiveScenario scenario;
  scenario.Start("h264_aac.ts", false);
  scenario.Slide(
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n#EXT-X-MEDIA-SEQUENCE:0\n"
      "#EXTINF:4,\nsegment0.ts\n#EXT-X-DISCONTINUITY\n"
      "#EXTINF:4,\nsegment1.ts\n",
      "h264_aac_rebased.ts");
  ASSERT_FALSE(scenario.sink->error.has_value());
  scenario.RequestSamples();
  std::vector<std::int64_t> video_dts_ms;
  for (const penumbra::EncodedSample& sample : scenario.sink->samples) {
    if (sample.track_id != 1) {
      continue;
    }
    const penumbra::Timestamp& stamp =
        sample.dts.is_known() ? sample.dts : sample.pts;
    const auto time =
        penumbra::ToMediaTime(stamp, penumbra::Rounding::kNearest);
    ASSERT_TRUE(time.has_value());
    video_dts_ms.push_back(time->InMicroseconds() / 1000);
  }
  ASSERT_EQ(video_dts_ms.size(), 100U);
  EXPECT_TRUE(std::ranges::is_sorted(video_dts_ms));
  EXPECT_LT(video_dts_ms[49], 4000);
  EXPECT_GE(video_dts_ms[50], 4000);
  EXPECT_LT(video_dts_ms.back(), 8000);
  scenario.Close();
}

TEST(AdaptiveSourceTest, HlsLiveSeekAfterSlideResolvesAgainstTheNewWindow) {
  SlidingLiveScenario scenario;
  scenario.Start("hls_sliding_0.ts", false);
  scenario.Slide(SlidingLivePlaylist(1, 2), "hls_sliding_1.ts");
  ASSERT_FALSE(scenario.sink->error.has_value());
  const SeekPoint expired = scenario.source->ResolveSeek(
      penumbra::MediaTime::Zero(), SeekMode::kFast, FastSeekSnap::kPrevious);
  EXPECT_EQ(expired.presentation_time, penumbra::MediaTime::FromSeconds(4));
  const SeekPoint advanced =
      scenario.source->ResolveSeek(penumbra::MediaTime::FromSeconds(9),
                                   SeekMode::kFast, FastSeekSnap::kPrevious);
  EXPECT_GE(advanced.presentation_time, penumbra::MediaTime::FromSeconds(8));
  EXPECT_LE(advanced.presentation_time, penumbra::MediaTime::FromSeconds(9));
  scenario.Close();
}

TEST(AdaptiveSourceTest, HlsLiveMapsEmbeddedTimestampsToThePlaylistTimeline) {
  SlidingLiveScenario scenario;
  scenario.Start("h264_aac.ts", false);
  scenario.RequestSamples();
  ASSERT_FALSE(scenario.sink->samples.empty());
  const penumbra::EncodedSample& first = scenario.sink->samples.front();
  const penumbra::Timestamp& stamp =
      first.dts.is_known() ? first.dts : first.pts;
  const auto time = penumbra::ToMediaTime(stamp, penumbra::Rounding::kNearest);
  ASSERT_TRUE(time.has_value());
  EXPECT_EQ(*time, penumbra::MediaTime::Zero());
  const auto last = penumbra::ToMediaTime(scenario.sink->samples.back().pts,
                                          penumbra::Rounding::kNearest);
  ASSERT_TRUE(last.has_value());
  EXPECT_LT(*last, penumbra::MediaTime::FromSeconds(4));
  scenario.Close();
}

TEST(AdaptiveSourceTest, HlsTransportStreamAcrossThe33BitWrapHasNoTimeJump) {
  constexpr uint64_t kWrap = uint64_t{1} << 33;
  constexpr size_t kFrames = 100;
  umbra::demux::test::SyntheticSpec first_spec;
  first_spec.frames = kFrames;
  first_spec.start = kWrap - (uint64_t{2} * 90000);
  umbra::demux::test::SyntheticSpec second_spec = first_spec;
  second_spec.start =
      (first_spec.start +
       (kFrames * static_cast<uint64_t>(umbra::demux::test::kFrameTicks))) %
      kWrap;
  ASSERT_LT(second_spec.start, first_spec.start);
  SlidingLiveScenario scenario;
  scenario.StartWithSegment(
      umbra::demux::test::Flatten(
          umbra::demux::test::BuildSynthetic(first_spec).packets),
      false);
  scenario.SlideWithSegment(
      SlidingLivePlaylist(0, 2),
      umbra::demux::test::Flatten(
          umbra::demux::test::BuildSynthetic(second_spec).packets));
  ASSERT_FALSE(scenario.sink->error.has_value());
  scenario.RequestSamples();
  std::vector<std::int64_t> video_dts_us;
  for (const penumbra::EncodedSample& sample : scenario.sink->samples) {
    if (sample.track_id != 1) {
      continue;
    }
    const penumbra::Timestamp& stamp =
        sample.dts.is_known() ? sample.dts : sample.pts;
    const auto time =
        penumbra::ToMediaTime(stamp, penumbra::Rounding::kNearest);
    ASSERT_TRUE(time.has_value());
    video_dts_us.push_back(time->InMicroseconds());
  }
  ASSERT_EQ(video_dts_us.size(), 2 * kFrames);
  EXPECT_EQ(video_dts_us.front(), 0);
  for (size_t index = 1; index < video_dts_us.size(); ++index) {
    EXPECT_EQ(video_dts_us[index] - video_dts_us[index - 1], 40'000) << index;
  }
  scenario.Close();
}

TEST(AdaptiveSourceTest, HlsLivePlaylistAndSegmentRequestsCarryCredentials) {
  SlidingLiveScenario scenario;
  scenario.Start("hls_sliding_0.ts", true);
  scenario.Slide(SlidingLivePlaylist(1, 2), "hls_sliding_1.ts");
  const std::vector<penumbra::HttpRequest> requests =
      scenario.transport->Requests();
  std::size_t playlists = 0;
  for (const penumbra::HttpRequest& request : requests) {
    EXPECT_TRUE(request.include_credentials) << request.url;
    if (request.request_class == penumbra::RequestClass::kManifest) {
      ++playlists;
    }
  }
  EXPECT_GE(playlists, 2U);
  scenario.Close();
}

TEST(AdaptiveSourceTest, HlsLivePlaylistRequestsOmitCredentialsByDefault) {
  SlidingLiveScenario scenario;
  scenario.Start("hls_sliding_0.ts", false);
  scenario.Slide(SlidingLivePlaylist(1, 2), "hls_sliding_1.ts");
  for (const penumbra::HttpRequest& request : scenario.transport->Requests()) {
    EXPECT_FALSE(request.include_credentials) << request.url;
  }
  scenario.Close();
}

TEST(AdaptiveSourceTest, InitialHlsPlaylistHttpFailureSurfacesStatus) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  const std::string playlist_uri = "https://cdn.example/live";
  config.presentation = DirectHlsPresentation(playlist_uri);
  ASSERT_NE(config.presentation, nullptr);
  config.manifest_url = playlist_uri;
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  penumbra::test::HttpScript script;
  script.status = 404;
  script.response_start = absl::Milliseconds(1);
  script.completion = absl::Milliseconds(2);
  ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
  config.transport = transport;
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  ASSERT_EQ(transport->Requests().size(), 1U);
  ASSERT_GT(transport->Pump(), 0U);
  environment.RunUntilIdle();

  ASSERT_TRUE(sink->error.has_value());
  EXPECT_EQ(sink->error->context.at("http_status"), "404");
  EXPECT_EQ(sink->error->context.at("cause"), "NOT_FOUND");
  environment.FastForwardBy(absl::Minutes(1));
  environment.RunUntilIdle();
  EXPECT_EQ(transport->Requests().size(), 1U);
  runner->PostTask([&source] { source->Close(); });
  environment.RunUntilIdle();
}

TEST(AdaptiveSourceTest, InitialHlsPlaylistNetworkFailureIsSurfaced) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  config.recovery.backoff.max_attempts = 0;
  const std::string playlist_uri = "https://cdn.example/live";
  config.presentation = DirectHlsPresentation(playlist_uri);
  ASSERT_NE(config.presentation, nullptr);
  config.manifest_url = playlist_uri;
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  penumbra::test::HttpScript script;
  script.status = 0;
  script.failure = absl::UnavailableError("connection refused");
  ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
  config.transport = transport;
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  ASSERT_EQ(transport->Requests().size(), 1U);
  ASSERT_GT(transport->Pump(), 0U);
  environment.RunUntilIdle();

  ASSERT_TRUE(sink->error.has_value());
  EXPECT_EQ(sink->error->context.at("http_status"), "0");
  EXPECT_EQ(sink->error->context.at("cause"), "UNAVAILABLE");
  environment.FastForwardBy(absl::Minutes(1));
  environment.RunUntilIdle();
  EXPECT_EQ(transport->Requests().size(), 1U);
  runner->PostTask([&source] { source->Close(); });
  environment.RunUntilIdle();
}

TEST(AdaptiveSourceTest,
     InvalidSubsequentHlsRefreshStopsAndSurfacesManifestError) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  const std::string playlist_uri = "https://cdn.example/live";
  const std::string initial_playlist =
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n#EXT-X-MEDIA-SEQUENCE:0\n"
      "#EXTINF:4,\nsegment0.ts\n";
  manifest::HlsParserOptions options;
  options.base_uri = playlist_uri;
  const auto parsed = manifest::ParseHlsPlaylist(initial_playlist, options);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  config.presentation = std::make_shared<const manifest::Presentation>(*parsed);
  config.manifest_url = playlist_uri;
  config.initial_position = penumbra::MediaTime::FromMilliseconds(100);
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  ASSERT_TRUE(transport->SetScript(BodyScript(initial_playlist)).ok());
  config.transport = transport;
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  ASSERT_EQ(transport->Requests().size(), 1U);

  ASSERT_GT(transport->Pump(), 0U);
  const std::vector<uint8_t> fixture = ReadFixture("h264_aac.ts");
  ASSERT_FALSE(fixture.empty());
  ASSERT_TRUE(
      transport
          ->SetScript(BodyScript(std::string(fixture.begin(), fixture.end())))
          .ok());
  environment.RunUntilIdle();
  ASSERT_GT(transport->Pump(), 0U);
  environment.RunUntilIdle();
  ASSERT_TRUE(sink->opened);

  const std::string mismatched =
      "#EXTM3U\n#EXT-X-TARGETDURATION:4\n#EXT-X-MEDIA-SEQUENCE:0\n"
      "#EXTINF:4,\nchanged.ts\n";
  ASSERT_TRUE(transport->SetScript(BodyScript(mismatched)).ok());
  environment.FastForwardBy(absl::Seconds(4));
  ASSERT_GT(transport->Pump(), 0U);
  environment.RunUntilIdle();
  ASSERT_TRUE(sink->error.has_value());
  EXPECT_NE(sink->error->context.at("status_message")
                .find("changed the identity of segment"),
            std::string::npos);
  const std::size_t request_count = transport->Requests().size();
  environment.FastForwardBy(absl::Seconds(20));
  environment.RunUntilIdle();
  EXPECT_EQ(transport->Requests().size(), request_count);
  runner->PostTask([&source] { source->Close(); });
  environment.RunUntilIdle();
}

TEST(AdaptiveSourceTest, HlsLiveTimelineRequiresValidBounds) {
  struct Case {
    penumbra::MediaTime start;
    penumbra::MediaTime end;
    bool valid = false;
  };
  const auto zero = penumbra::MediaTime::Zero();
  const auto four = penumbra::MediaTime::FromSeconds(4);
  const auto unknown = penumbra::MediaTime::Unknown();
  const auto infinite = penumbra::MediaTime::Infinite();
  const std::array<Case, 9> cases{{
      {.start = unknown, .end = four, .valid = false},
      {.start = zero, .end = unknown, .valid = false},
      {.start = infinite, .end = four, .valid = false},
      {.start = zero, .end = infinite, .valid = false},
      {.start = penumbra::MediaTime::NegativeInfinite(),
       .end = four,
       .valid = false},
      {.start = zero,
       .end = penumbra::MediaTime::NegativeInfinite(),
       .valid = false},
      {.start = four, .end = zero, .valid = false},
      {.start = zero, .end = zero, .valid = true},
      {.start = zero, .end = four, .valid = true},
  }};
  for (const auto& test_case : cases) {
    SCOPED_TRACE(test_case.start.InMicroseconds());
    SCOPED_TRACE(test_case.end.InMicroseconds());
    base::TestTaskEnvironment environment;
    AdaptiveSourceConfig config = MakeConfig(environment);
    manifest::Presentation presentation = *config.presentation;
    presentation.protocol = manifest::Protocol::kHls;
    presentation.type = manifest::PresentationType::kDynamic;
    manifest::LiveInfo live;
    live.window_start = test_case.start;
    live.window_end = test_case.end;
    presentation.live = live;
    manifest::Period period = *presentation.periods.front();
    manifest::SwitchingSet set = *period.switching_sets.front();
    set.tracks = {MakeVideoTrack("ts", 1)};
    period.switching_sets = {manifest::Freeze(std::move(set))};
    presentation.periods = {manifest::Freeze(std::move(period))};
    config.presentation =
        std::make_shared<const manifest::Presentation>(std::move(presentation));

    auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
    const auto fixture = ReadFixture("h264_aac.ts");
    ASSERT_FALSE(fixture.empty());
    penumbra::test::HttpScript script;
    script.request_start = absl::Milliseconds(0);
    script.response_start = absl::Milliseconds(1);
    script.completion = absl::Milliseconds(2);
    script.chunks.push_back({.data = penumbra::SharedBytes::Adopt(fixture),
                             .arrival_time = absl::Milliseconds(2)});
    ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
    config.transport = transport;
    auto runner = config.runner;
    auto created = AdaptiveSource::Create(std::move(config));
    ASSERT_TRUE(created.ok()) << created.status();
    auto source = std::move(*created);
    auto sink = std::make_shared<RecordingSink>();
    runner->PostTask([&source, sink] { source->Open(sink); });
    environment.RunUntilIdle();
    transport->Pump();
    environment.RunUntilIdle();

    ASSERT_TRUE(sink->opened);
    EXPECT_FALSE(sink->description.seekable_range.has_value());
    ASSERT_EQ(sink->description.live.has_value(), test_case.valid);
    if (test_case.valid) {
      EXPECT_EQ(sink->description.live->window_start, test_case.start);
      EXPECT_EQ(sink->description.live->edge, test_case.end);
    }
    runner->PostTask([&source] { source->Close(); });
    environment.RunUntilIdle();
  }
}

TEST(AdaptiveSourceTest, HlsMuxedAudioGroupPlaysItsAudioWithoutUnrelatedAudio) {
  for (const int mode : {0, 1, 2, 3}) {
    const bool unrelated_audio = mode == 1;
    const bool alternate_audio = mode == 2;
    const bool several_embedded = mode == 3;
    SCOPED_TRACE(mode);
    base::TestTaskEnvironment environment;
    AdaptiveSourceConfig config = MakeConfig(environment);
    const std::string playlist =
        std::string("#EXTM3U\n#EXT-X-VERSION:7\n") +
        "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"muxed\",NAME=\"English\","
        "LANGUAGE=\"en\",DEFAULT=YES,AUTOSELECT=YES\n" +
        (several_embedded
             ? "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"muxed\",NAME=\"French\","
               "LANGUAGE=\"fr\"\n"
             : "") +
        (unrelated_audio
             ? "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"other\",NAME=\"Spanish\","
               "LANGUAGE=\"es\",DEFAULT=YES,"
               "URI=\"https://cdn.example/other.m3u8\"\n"
             : "") +
        (alternate_audio
             ? "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"muxed\",NAME=\"Commentary\","
               "LANGUAGE=\"en\",DEFAULT=NO,"
               "URI=\"https://cdn.example/commentary.m3u8\"\n"
             : "") +
        "#EXT-X-STREAM-INF:BANDWIDTH=2500000,"
        "CODECS=\"avc1.64001f,mp4a.40.2\",AUDIO=\"muxed\"\n"
        "https://cdn.example/video.m3u8\n";
    auto parsed = manifest::ParseHlsPlaylist(
        playlist, {.base_uri = "https://cdn.example/master.m3u8",
                   .query_parameters = {},
                   .imported_variables = {},
                   .strict = false,
                   .warning_sink = {}});
    ASSERT_TRUE(parsed.ok()) << parsed.status();
    manifest::Period period = *parsed->periods.front();
    for (auto& set : period.switching_sets) {
      if (set->type != penumbra::StreamType::kVideo) {
        continue;
      }
      manifest::SwitchingSet video = *set;
      manifest::Track track = *video.tracks.front();
      track.segments = MakeVideoTrack("ts", 1)->segments;
      video.tracks.front() = manifest::Freeze(std::move(track));
      set = manifest::Freeze(std::move(video));
    }
    parsed->periods.front() = manifest::Freeze(std::move(period));
    config.presentation =
        std::make_shared<const manifest::Presentation>(std::move(*parsed));
    auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
    const std::vector<uint8_t> fixture = ReadFixture("h264_aac.ts");
    ASSERT_FALSE(fixture.empty());
    penumbra::test::HttpScript script;
    script.request_start = absl::Milliseconds(0);
    script.response_start = absl::Milliseconds(1);
    script.completion = absl::Milliseconds(2);
    penumbra::HttpChunk chunk;
    chunk.data = penumbra::SharedBytes::Copy(fixture);
    chunk.arrival_time = absl::Milliseconds(2);
    script.chunks.push_back(std::move(chunk));
    ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
    config.transport = transport;
    const auto runner = config.runner;
    auto created = AdaptiveSource::Create(std::move(config));
    ASSERT_TRUE(created.ok()) << created.status();
    auto source = std::move(*created);
    auto sink = std::make_shared<RecordingSink>();
    runner->PostTask([&source, sink] { source->Open(sink); });
    environment.RunUntilIdle();
    transport->Pump();
    environment.RunUntilIdle();
    ASSERT_TRUE(sink->opened);
    ASSERT_EQ(sink->description.streams.size(), 2U);
    EXPECT_EQ(sink->description.streams.front().info.type(),
              penumbra::StreamType::kVideo);
    EXPECT_EQ(sink->description.streams.back().info.type(),
              penumbra::StreamType::kAudio);
    EXPECT_EQ(sink->description.streams.back().info.track_id, 2U);
    const auto selected =
        std::ranges::find(sink->description.audio_tracks, true,
                          &umbra::player::AudioTrack::enabled);
    ASSERT_NE(selected, sink->description.audio_tracks.end());
    EXPECT_EQ(selected->label, several_embedded ? "Embedded audio" : "English");
    if (several_embedded) {
      EXPECT_EQ(sink->description.audio_tracks.size(), 1U);
      EXPECT_TRUE(selected->language.empty());
    }
    EXPECT_EQ(selected->id, source->SelectedAudioTrackId());
    ASSERT_EQ(transport->Requests().size(), 1U);
    EXPECT_EQ(transport->Requests().front().url,
              "https://cdn.example/segment0.ts");
    runner->PostTask([&source, unrelated_audio, several_embedded] {
      if (unrelated_audio) {
        const auto id = manifest::HlsRenditionTrackId(
            {.type = manifest::RenditionType::kAudio,
             .group_id = "other",
             .name = "Spanish",
             .language = "es",
             .characteristics = ""});
        EXPECT_FALSE(source->SelectAudioTrack(id.Value()));
      }
      if (several_embedded) {
        const auto named = manifest::HlsRenditionTrackId(
            {.type = manifest::RenditionType::kAudio,
             .group_id = "muxed",
             .name = "French",
             .language = "fr",
             .characteristics = ""});
        EXPECT_FALSE(source->SelectAudioTrack(named.Value()));
      }
      source->RequestSamples(1, 1, std::numeric_limits<size_t>::max());
      source->RequestSamples(1, 2, std::numeric_limits<size_t>::max());
    });
    environment.RunUntilIdle();
    EXPECT_FALSE(sink->samples.empty());
    EXPECT_GT(std::ranges::count(sink->sample_track_ids, 1U), 0);
    EXPECT_GT(std::ranges::count(sink->sample_track_ids, 2U), 0);
    EXPECT_FALSE(sink->error.has_value());
  }
}

TEST(AdaptiveSourceTest, DemuxesAndDeliversFetchedDashSegment) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  const std::vector<uint8_t> fixture = ReadFixture("fragmented_sidx.mp4");
  ASSERT_FALSE(fixture.empty());
  penumbra::test::HttpScript script;
  script.request_start = absl::Milliseconds(0);
  script.response_start = absl::Milliseconds(1);
  script.completion = absl::Milliseconds(2);
  penumbra::HttpChunk chunk;
  chunk.data = penumbra::SharedBytes::Adopt(fixture);
  chunk.arrival_time = absl::Milliseconds(2);
  script.chunks.push_back(std::move(chunk));
  ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  transport->Pump();
  environment.RunUntilIdle();

  ASSERT_TRUE(sink->opened);
  ASSERT_EQ(sink->description.streams.size(), 1U);
  EXPECT_EQ(sink->description.streams.front().info.type(),
            penumbra::StreamType::kVideo);
  runner->PostTask([&source] {
    source->RequestSamples(1, 1, std::numeric_limits<size_t>::max());
  });
  environment.RunUntilIdle();
  EXPECT_FALSE(sink->samples.empty());
  EXPECT_EQ(sink->samples.front().track_id, 1U);
  EXPECT_FALSE(sink->error.has_value());
}

TEST(AdaptiveSourceTest, ReportsEachFetchedSegmentBeforeItsFirstSample) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  const std::vector<uint8_t> fixture = ReadFixture("fragmented_sidx.mp4");
  ASSERT_FALSE(fixture.empty());
  penumbra::test::HttpScript script;
  script.request_start = absl::Milliseconds(0);
  script.response_start = absl::Milliseconds(1);
  script.completion = absl::Milliseconds(2);
  penumbra::HttpChunk chunk;
  chunk.data = penumbra::SharedBytes::Adopt(fixture);
  chunk.arrival_time = absl::Milliseconds(2);
  script.chunks.push_back(std::move(chunk));
  ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  sink->position = penumbra::MediaTime::Zero();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  transport->Pump();
  environment.RunUntilIdle();
  ASSERT_TRUE(sink->opened);
  EXPECT_TRUE(sink->delivered.empty());

  runner->PostTask([&source] {
    source->RequestSamples(1, 1, std::numeric_limits<size_t>::max());
  });
  environment.RunUntilIdle();
  for (int round = 0; round < 8; ++round) {
    transport->Pump();
    environment.RunUntilIdle();
  }
  ASSERT_FALSE(sink->samples.empty());
  ASSERT_EQ(sink->delivered.size(), 3U);
  for (size_t index = 0; index < sink->delivered.size(); ++index) {
    SCOPED_TRACE(index);
    const RecordingSink::Delivery& delivery = sink->delivered.at(index);
    EXPECT_EQ(delivery.ticket, 1U);
    EXPECT_EQ(delivery.track_id, 1U);
    if (index == 0) {
      EXPECT_EQ(delivery.samples_before, 0U);
    } else {
      EXPECT_GT(delivery.samples_before,
                sink->delivered.at(index - 1).samples_before);
    }
    EXPECT_EQ(delivery.media.type, penumbra::StreamType::kVideo);
    EXPECT_EQ(delivery.media.rendition_id, "video");
    EXPECT_EQ(delivery.media.bitrate_bps, 1'000'000);
    EXPECT_EQ(delivery.media.bytes, fixture.size());
    EXPECT_EQ(delivery.media.start, penumbra::MediaTime::FromSeconds(
                                        static_cast<int64_t>(index) * 4));
    EXPECT_EQ(delivery.media.duration, penumbra::TimeDelta::FromSeconds(4));
  }
}

AdaptiveSourceConfig MakeLowLatencyConfig(
    base::TestTaskEnvironment& environment,
    std::vector<manifest::DashResync> resyncs = {}) {
  AdaptiveSourceConfig config = MakeConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  manifest::Period period = *presentation.periods.front();
  manifest::SwitchingSet set = *period.switching_sets.front();
  manifest::Track track = *set.tracks.front();
  manifest::DashTrackExtension extension;
  extension.availability_time_offset = penumbra::TimeDelta::FromSeconds(1);
  extension.resyncs = std::move(resyncs);
  track.extension = std::move(extension);
  set.tracks.front() = manifest::Freeze(std::move(track));
  period.switching_sets.front() = manifest::Freeze(std::move(set));
  presentation.periods.front() = manifest::Freeze(std::move(period));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  return config;
}

struct ChunkedDashRun {
  std::vector<penumbra::EncodedSample> samples;
  std::vector<RecordingSink::Delivery> delivered;
  std::vector<ProducerReference> producer_references;
  size_t events = 0;
  size_t events_to_first_sample = 0;
  bool failed = false;
};

penumbra::test::HttpScript ChunkedFixtureScript(
    const std::vector<uint8_t>& fixture, size_t chunk_size) {
  penumbra::test::HttpScript script;
  script.request_start = absl::Milliseconds(0);
  script.response_start = absl::Milliseconds(1);
  absl::Duration arrival = absl::Milliseconds(1);
  for (size_t offset = 0; offset < fixture.size(); offset += chunk_size) {
    const size_t size = std::min(chunk_size, fixture.size() - offset);
    penumbra::HttpChunk chunk;
    chunk.data = penumbra::SharedBytes::Copy(
        std::span<const uint8_t>(fixture).subspan(offset, size));
    arrival += absl::Milliseconds(1);
    chunk.arrival_time = arrival;
    script.chunks.push_back(std::move(chunk));
  }
  script.completion = arrival;
  return script;
}

ChunkedDashRun RunChunkedDash(size_t chunk_size, bool chunked_append,
                              bool low_latency = true,
                              const std::vector<uint8_t>& custom_fixture = {}) {
  ChunkedDashRun run;
  base::TestTaskEnvironment environment;
  settings::Store store(settings::GetRegistry(), settings::Platform::kLinux);
  EXPECT_TRUE(store
                  .Set(settings::Layer::kIntegrator,
                       settings::kDashLlChunkedAppend, chunked_append)
                  .ok());
  AdaptiveSourceConfig config =
      low_latency ? MakeLowLatencyConfig(environment) : MakeConfig(environment);
  config.settings = store.TakeSnapshot();
  const std::vector<uint8_t> fixture = custom_fixture.empty()
                                           ? ReadFixture("fragmented_sidx.mp4")
                                           : custom_fixture;
  EXPECT_FALSE(fixture.empty());
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  EXPECT_TRUE(
      transport->SetScript(ChunkedFixtureScript(fixture, chunk_size)).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  EXPECT_TRUE(created.ok()) << created.status();
  if (!created.ok()) {
    return run;
  }
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  sink->position = penumbra::MediaTime::Zero();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  runner->PostTask([&source] {
    source->RequestSamples(1, 1, std::numeric_limits<size_t>::max());
  });
  environment.RunUntilIdle();
  while (transport->Pump(1) > 0) {
    ++run.events;
    environment.RunUntilIdle();
    runner->PostTask([&source] {
      source->RequestSamples(1, 1, std::numeric_limits<size_t>::max());
    });
    environment.RunUntilIdle();
    if (run.events_to_first_sample == 0 && !sink->samples.empty()) {
      run.events_to_first_sample = run.events;
    }
  }
  run.failed = sink->error.has_value();
  run.samples = sink->samples;
  run.delivered = sink->delivered;
  run.producer_references = sink->producer_references;
  runner->PostTask([&source] { source->Close(); });
  environment.RunUntilIdle();
  return run;
}

std::vector<uint8_t> FixtureWithProducerReference(uint32_t track_id,
                                                  uint64_t ntp,
                                                  uint64_t media_time) {
  std::vector<uint8_t> fixture = ReadFixture("fragmented_sidx.mp4");
  constexpr size_t kFirstMoofOffset = 1341;
  const std::vector<uint8_t> prft =
      demux::test::PrftBox(track_id, ntp, media_time, 0);
  fixture.insert(
      fixture.begin() + static_cast<std::ptrdiff_t>(kFirstMoofOffset),
      prft.begin(), prft.end());
  return fixture;
}

void ExpectSameSamples(const ChunkedDashRun& actual,
                       const ChunkedDashRun& expected) {
  ASSERT_EQ(actual.samples.size(), expected.samples.size());
  for (size_t index = 0; index < actual.samples.size(); ++index) {
    SCOPED_TRACE(index);
    const penumbra::EncodedSample& left = actual.samples.at(index);
    const penumbra::EncodedSample& right = expected.samples.at(index);
    EXPECT_EQ(left.track_id, right.track_id);
    EXPECT_EQ(left.pts.value, right.pts.value);
    EXPECT_EQ(left.dts.value, right.dts.value);
    EXPECT_EQ(left.duration.value, right.duration.value);
    EXPECT_EQ(left.key_frame, right.key_frame);
    EXPECT_EQ(left.data.size(), right.data.size());
  }
}

TEST(AdaptiveSourceTest, DashChunksDemuxToTheSamplesOfTheWholeSegment) {
  const ChunkedDashRun whole =
      RunChunkedDash(std::numeric_limits<size_t>::max(), false);
  ASSERT_FALSE(whole.failed);
  ASSERT_FALSE(whole.samples.empty());
  for (const size_t chunk_size : {1U, 7U, 64U, 1000U, 4096U}) {
    SCOPED_TRACE(chunk_size);
    const ChunkedDashRun chunked = RunChunkedDash(chunk_size, true);
    EXPECT_FALSE(chunked.failed);
    ExpectSameSamples(chunked, whole);
  }
}

struct ResyncRunOptions {
  std::vector<manifest::DashResync> resyncs;
  penumbra::MediaTime position = penumbra::MediaTime::Zero();
  bool enabled = true;
  bool chunked = true;
  size_t chunk_size = std::numeric_limits<size_t>::max();
  bool seek = false;
};

manifest::DashResync ResyncEvery(int64_t milliseconds, int32_t sap_type = 1) {
  return manifest::DashResync{
      .sap_type = sap_type,
      .interval = penumbra::TimeDelta::FromMilliseconds(milliseconds),
      .marker = false};
}

ChunkedDashRun RunResyncDash(const ResyncRunOptions& options) {
  ChunkedDashRun run;
  base::TestTaskEnvironment environment;
  settings::Store store(settings::GetRegistry(), settings::Platform::kLinux);
  EXPECT_TRUE(store
                  .Set(settings::Layer::kIntegrator,
                       settings::kDashLlChunkedAppend, options.chunked)
                  .ok());
  EXPECT_TRUE(store
                  .Set(settings::Layer::kIntegrator,
                       settings::kDashLlResyncEnabled, options.enabled)
                  .ok());
  AdaptiveSourceConfig config =
      MakeLowLatencyConfig(environment, options.resyncs);
  config.settings = store.TakeSnapshot();
  if (!options.seek) {
    config.initial_position = options.position;
  }
  const std::vector<uint8_t> fixture = ReadFixture("fragmented_sidx.mp4");
  EXPECT_FALSE(fixture.empty());
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  EXPECT_TRUE(
      transport->SetScript(ChunkedFixtureScript(fixture, options.chunk_size))
          .ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  EXPECT_TRUE(created.ok()) << created.status();
  if (!created.ok()) {
    return run;
  }
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  sink->position =
      options.seek ? penumbra::MediaTime::Zero() : options.position;
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  penumbra::SeekTicket ticket = 1;
  const auto request = [&] {
    runner->PostTask([&source, ticket] {
      source->RequestSamples(ticket, 1, std::numeric_limits<size_t>::max());
    });
    environment.RunUntilIdle();
  };
  request();
  if (options.seek) {
    while (transport->Pump(1) > 0) {
      environment.RunUntilIdle();
      request();
    }
    sink->samples.clear();
    sink->position = options.position;
    ticket = 2;
    sink->position_ticket = ticket;
    runner->PostTask([&source, ticket, &options] {
      source->Seek(ticket, options.position);
    });
    environment.RunUntilIdle();
    request();
  }
  while (transport->Pump(1) > 0) {
    environment.RunUntilIdle();
    request();
  }
  run.failed = sink->error.has_value();
  run.samples = sink->samples;
  runner->PostTask([&source] { source->Close(); });
  environment.RunUntilIdle();
  return run;
}

int64_t PtsMilliseconds(const penumbra::EncodedSample& sample) {
  const std::optional<penumbra::MediaTime> time =
      penumbra::ToMediaTime(sample.pts, penumbra::Rounding::kNearest);
  EXPECT_TRUE(time.has_value());
  return time.has_value() ? time->InMicroseconds() / 1000 : -1;
}

void ExpectSamplesFrom(const ChunkedDashRun& actual,
                       const ChunkedDashRun& whole, size_t first) {
  ASSERT_LT(first, whole.samples.size());
  ChunkedDashRun tail;
  tail.samples.assign(
      whole.samples.begin() + static_cast<std::ptrdiff_t>(first),
      whole.samples.end());
  ExpectSameSamples(actual, tail);
}

size_t IndexOfKeyFrameAt(const ChunkedDashRun& run, int64_t milliseconds) {
  for (size_t index = 0; index < run.samples.size(); ++index) {
    if (run.samples.at(index).key_frame &&
        PtsMilliseconds(run.samples.at(index)) == milliseconds) {
      return index;
    }
  }
  ADD_FAILURE() << "no key frame at " << milliseconds;
  return 0;
}

TEST(AdaptiveSourceResyncTest, ADecodeStartsAtTheResyncPointBeforeTheJoin) {
  const ChunkedDashRun whole = RunResyncDash({.resyncs = {}});
  ASSERT_FALSE(whole.failed);
  ASSERT_EQ(PtsMilliseconds(whole.samples.front()), 80);
  const size_t key = IndexOfKeyFrameAt(whole, 1080);
  ASSERT_GT(key, 0U);
  for (const bool chunked : {true, false}) {
    for (const size_t chunk_size :
         {std::numeric_limits<size_t>::max(), size_t{1000}, size_t{7}}) {
      SCOPED_TRACE(chunked);
      SCOPED_TRACE(chunk_size);
      const ChunkedDashRun run = RunResyncDash(
          {.resyncs = {ResyncEvery(1000)},
           .position = penumbra::MediaTime::FromMilliseconds(1500),
           .chunked = chunked,
           .chunk_size = chunk_size});
      EXPECT_FALSE(run.failed);
      ASSERT_FALSE(run.samples.empty());
      EXPECT_TRUE(run.samples.front().key_frame);
      EXPECT_EQ(PtsMilliseconds(run.samples.front()), 1080);
      ExpectSamplesFrom(run, whole, key);
    }
  }
}

TEST(AdaptiveSourceResyncTest, ASeekStartsAtTheResyncPointBeforeTheTarget) {
  const ChunkedDashRun whole = RunResyncDash({.resyncs = {}});
  const size_t key = IndexOfKeyFrameAt(whole, 1080);
  const ChunkedDashRun run =
      RunResyncDash({.resyncs = {ResyncEvery(1000)},
                     .position = penumbra::MediaTime::FromMilliseconds(1500),
                     .seek = true});
  EXPECT_FALSE(run.failed);
  ASSERT_FALSE(run.samples.empty());
  EXPECT_EQ(PtsMilliseconds(run.samples.front()), 1080);
  EXPECT_TRUE(run.samples.front().key_frame);
  ExpectSamplesFrom(run, whole, key);
}

TEST(AdaptiveSourceResyncTest, TheSettingTurnsTheResyncStartOff) {
  const ChunkedDashRun whole = RunResyncDash({.resyncs = {}});
  const ChunkedDashRun run =
      RunResyncDash({.resyncs = {ResyncEvery(1000)},
                     .position = penumbra::MediaTime::FromMilliseconds(1500),
                     .enabled = false});
  EXPECT_FALSE(run.failed);
  ExpectSameSamples(run, whole);
}

TEST(AdaptiveSourceResyncTest, ATrackWithoutResyncPointsKeepsTheWholeSegment) {
  const ChunkedDashRun whole = RunResyncDash({.resyncs = {}});
  const penumbra::MediaTime position =
      penumbra::MediaTime::FromMilliseconds(1500);
  for (const std::vector<manifest::DashResync>& resyncs :
       {std::vector<manifest::DashResync>{},
        std::vector<manifest::DashResync>{ResyncEvery(1000, 0)},
        std::vector<manifest::DashResync>{ResyncEvery(1000, 3)}}) {
    const ChunkedDashRun run =
        RunResyncDash({.resyncs = resyncs, .position = position});
    EXPECT_FALSE(run.failed);
    ExpectSameSamples(run, whole);
  }
}

TEST(AdaptiveSourceResyncTest, AJoinBeforeTheFirstResyncPointKeepsTheSegment) {
  const ChunkedDashRun whole = RunResyncDash({.resyncs = {}});
  const ChunkedDashRun run =
      RunResyncDash({.resyncs = {ResyncEvery(1000)},
                     .position = penumbra::MediaTime::FromMilliseconds(900)});
  EXPECT_FALSE(run.failed);
  ExpectSameSamples(run, whole);
}

TEST(AdaptiveSourceResyncTest, ARandomAccessPointAfterTheJoinIsNotUsed) {
  const ChunkedDashRun whole = RunResyncDash({.resyncs = {}});
  for (const size_t chunk_size :
       {std::numeric_limits<size_t>::max(), size_t{1000}}) {
    const ChunkedDashRun run =
        RunResyncDash({.resyncs = {ResyncEvery(1000)},
                       .position = penumbra::MediaTime::FromMilliseconds(1050),
                       .chunk_size = chunk_size});
    EXPECT_FALSE(run.failed);
    ExpectSameSamples(run, whole);
  }
}

TEST(AdaptiveSourceResyncTest, AResyncPointWithoutAKeyFrameKeepsTheSegment) {
  const ChunkedDashRun whole = RunResyncDash({.resyncs = {}});
  const ChunkedDashRun run =
      RunResyncDash({.resyncs = {ResyncEvery(500)},
                     .position = penumbra::MediaTime::FromMilliseconds(750)});
  EXPECT_FALSE(run.failed);
  ExpectSameSamples(run, whole);
}

TEST(AdaptiveSourceResyncTest,
     ASegmentThatEndsBeforeTheKeyFrameIsDeliveredWhole) {
  const ChunkedDashRun whole = RunResyncDash({.resyncs = {}});
  for (const bool chunked : {true, false}) {
    for (const size_t chunk_size :
         {std::numeric_limits<size_t>::max(), size_t{1000}}) {
      SCOPED_TRACE(chunked);
      SCOPED_TRACE(chunk_size);
      const ChunkedDashRun run = RunResyncDash(
          {.resyncs = {ResyncEvery(1000)},
           .position = penumbra::MediaTime::FromMilliseconds(3500),
           .chunked = chunked,
           .chunk_size = chunk_size});
      EXPECT_FALSE(run.failed);
      ExpectSameSamples(run, whole);
    }
  }
}

TEST(AdaptiveSourceTest, ProducerReferenceTimesReachTheSinkOnTheMediaTimeline) {
  constexpr uint64_t kNtpSeconds = 2208988800ULL + 1700000000ULL;
  const uint64_t ntp = (kNtpSeconds << 32) | (1ULL << 31);
  const std::vector<uint8_t> fixture =
      FixtureWithProducerReference(1, ntp, 90000);
  const ChunkedDashRun plain =
      RunChunkedDash(std::numeric_limits<size_t>::max(), false, true);
  EXPECT_TRUE(plain.producer_references.empty());
  for (const size_t chunk_size :
       {std::numeric_limits<size_t>::max(), size_t{1000}}) {
    SCOPED_TRACE(chunk_size);
    const ChunkedDashRun run = RunChunkedDash(chunk_size, true, true, fixture);
    EXPECT_FALSE(run.failed);
    ASSERT_FALSE(run.producer_references.empty());
    const ProducerReference& reference = run.producer_references.front();
    EXPECT_EQ(reference.wall_clock_unix_us, 1700000000500000LL);
    ASSERT_FALSE(run.samples.empty());
    const std::optional<penumbra::MediaTime> expected = penumbra::ToMediaTime(
        penumbra::Timestamp{.value = 90000,
                            .time_base = run.samples.front().pts.time_base},
        penumbra::Rounding::kNearest);
    ASSERT_TRUE(expected.has_value());
    EXPECT_EQ(reference.presentation_time, *expected);
  }
}

TEST(AdaptiveSourceTest, ProducerReferenceTimesWithoutAWallClockAreDropped) {
  const std::vector<uint8_t> fixture =
      FixtureWithProducerReference(1, 0, 90000);
  const ChunkedDashRun run =
      RunChunkedDash(std::numeric_limits<size_t>::max(), true, true, fixture);
  EXPECT_FALSE(run.failed);
  EXPECT_FALSE(run.samples.empty());
  EXPECT_TRUE(run.producer_references.empty());
}

TEST(AdaptiveSourceTest, DashChunksQueueSamplesBeforeTheRequestCompletes) {
  const ChunkedDashRun whole =
      RunChunkedDash(std::numeric_limits<size_t>::max(), false);
  const ChunkedDashRun disabled = RunChunkedDash(1000, false);
  const ChunkedDashRun chunked = RunChunkedDash(1000, true);
  ASSERT_FALSE(chunked.samples.empty());
  EXPECT_GT(chunked.events, whole.events);
  EXPECT_LT(chunked.events_to_first_sample, disabled.events_to_first_sample);
  EXPECT_LT(chunked.events_to_first_sample, chunked.events);
}

TEST(AdaptiveSourceTest, DashTracksWithoutAnAvailabilityOffsetAreNotStreamed) {
  const ChunkedDashRun disabled = RunChunkedDash(1000, false);
  const ChunkedDashRun regular = RunChunkedDash(1000, true, false);
  ASSERT_FALSE(regular.samples.empty());
  EXPECT_EQ(regular.events_to_first_sample, disabled.events_to_first_sample);
  EXPECT_EQ(regular.delivered.size(), disabled.delivered.size());
}

TEST(AdaptiveSourceTest, DashChunkedDeliveriesAccountTheirBytesAndDuration) {
  const ChunkedDashRun whole =
      RunChunkedDash(std::numeric_limits<size_t>::max(), false);
  const ChunkedDashRun chunked = RunChunkedDash(1000, true);
  uint64_t whole_bytes = 0;
  for (const RecordingSink::Delivery& delivery : whole.delivered) {
    whole_bytes += delivery.media.bytes;
  }
  uint64_t chunked_bytes = 0;
  penumbra::TimeDelta chunked_duration = penumbra::TimeDelta::Zero();
  for (const RecordingSink::Delivery& delivery : chunked.delivered) {
    chunked_bytes += delivery.media.bytes;
    chunked_duration = chunked_duration + delivery.media.duration;
    EXPECT_EQ(delivery.media.rendition_id, "video");
  }
  penumbra::TimeDelta sample_duration = penumbra::TimeDelta::Zero();
  for (const penumbra::EncodedSample& sample : chunked.samples) {
    const std::optional<penumbra::TimeDelta> duration =
        penumbra::ToTimeDelta(sample.duration, penumbra::Rounding::kNearest);
    ASSERT_TRUE(duration.has_value());
    sample_duration = sample_duration + *duration;
  }
  EXPECT_LE(chunked_bytes, whole_bytes);
  EXPECT_GT(chunked_bytes * 2, whole_bytes);
  EXPECT_EQ(chunked_duration, sample_duration);
  EXPECT_GT(chunked.delivered.size(), whole.delivered.size());
}

TEST(AdaptiveSourceTest, DashRetryAfterAPartialSegmentDoesNotRepeatSamples) {
  const ChunkedDashRun whole =
      RunChunkedDash(std::numeric_limits<size_t>::max(), false);
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeLowLatencyConfig(environment);
  const std::vector<uint8_t> fixture = ReadFixture("fragmented_sidx.mp4");
  ASSERT_FALSE(fixture.empty());
  const penumbra::test::HttpScript healthy =
      ChunkedFixtureScript(fixture, 1000);
  penumbra::test::HttpScript broken = ChunkedFixtureScript(fixture, 1000);
  broken.chunks.resize(8);
  broken.completion = broken.chunks.back().arrival_time;
  broken.failure = absl::UnavailableError("connection reset");
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  ASSERT_TRUE(transport->SetScript(broken).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  sink->position = penumbra::MediaTime::Zero();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  ASSERT_EQ(transport->Requests().size(), 1U);
  ASSERT_TRUE(transport->SetScript(healthy).ok());
  runner->PostTask([&source] {
    source->RequestSamples(1, 1, std::numeric_limits<size_t>::max());
  });
  environment.RunUntilIdle();
  for (int step = 0; step < 4000; ++step) {
    environment.FastForwardBy(absl::Milliseconds(50));
    if (transport->Pump(1) > 0) {
      environment.RunUntilIdle();
    }
  }
  EXPECT_FALSE(sink->error.has_value());
  EXPECT_GE(transport->Requests().size(), 4U);
  EXPECT_EQ(sink->samples.size(), whole.samples.size());
}

TEST(AdaptiveSourceTest, DashSeekDuringAChunkedSegmentCancelsItAndRestarts) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeLowLatencyConfig(environment);
  const std::vector<uint8_t> fixture = ReadFixture("fragmented_sidx.mp4");
  ASSERT_FALSE(fixture.empty());
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  ASSERT_TRUE(transport->SetScript(ChunkedFixtureScript(fixture, 1000)).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  sink->position = penumbra::MediaTime::Zero();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  runner->PostTask([&source] {
    source->RequestSamples(1, 1, std::numeric_limits<size_t>::max());
  });
  environment.RunUntilIdle();
  for (int round = 0; round < 6; ++round) {
    transport->Pump(1);
    environment.RunUntilIdle();
    runner->PostTask([&source] {
      source->RequestSamples(1, 1, std::numeric_limits<size_t>::max());
    });
    environment.RunUntilIdle();
  }
  ASSERT_EQ(transport->Requests().size(), 1U);
  const size_t samples_before_seek = sink->samples.size();
  const size_t batches_before_seek = sink->sample_tickets.size();
  ASSERT_GT(samples_before_seek, 0U);
  ASSERT_FALSE(sink->ended);

  sink->position_ticket = 2;
  sink->position = penumbra::MediaTime::FromSeconds(8);
  runner->PostTask([&source] {
    source->Seek(2, penumbra::MediaTime::FromSeconds(8));
    source->RequestSamples(2, 1, std::numeric_limits<size_t>::max());
  });
  environment.RunUntilIdle();
  const std::vector<bool> cancelled = transport->CancelledRequests();
  ASSERT_GE(cancelled.size(), 1U);
  EXPECT_TRUE(cancelled.front());
  const std::vector<penumbra::HttpRequest> requests = transport->Requests();
  ASSERT_EQ(requests.size(), 2U);
  EXPECT_EQ(requests.front().url, "https://cdn.example/segment0.m4s");
  EXPECT_EQ(requests.back().url, "https://cdn.example/segment2.m4s");

  while (transport->Pump(1) > 0) {
    environment.RunUntilIdle();
    runner->PostTask([&source] {
      source->RequestSamples(2, 1, std::numeric_limits<size_t>::max());
    });
    environment.RunUntilIdle();
  }
  EXPECT_FALSE(sink->error.has_value());
  ASSERT_GT(sink->sample_tickets.size(), batches_before_seek);
  for (size_t index = batches_before_seek; index < sink->sample_tickets.size();
       ++index) {
    EXPECT_EQ(sink->sample_tickets.at(index), penumbra::SeekTicket{2});
  }
  EXPECT_GT(sink->samples.size(), samples_before_seek);
  runner->PostTask([&source] { source->Close(); });
  environment.RunUntilIdle();
}

TEST(AdaptiveSourceTest, ReportsASegmentWhenItsFirstSampleIsGranted) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  const std::vector<uint8_t> fixture = ReadFixture("fragmented_sidx.mp4");
  ASSERT_FALSE(fixture.empty());
  penumbra::test::HttpScript script;
  script.request_start = absl::Milliseconds(0);
  script.response_start = absl::Milliseconds(1);
  script.completion = absl::Milliseconds(2);
  penumbra::HttpChunk chunk;
  chunk.data = penumbra::SharedBytes::Adopt(fixture);
  chunk.arrival_time = absl::Milliseconds(2);
  script.chunks.push_back(std::move(chunk));
  ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  sink->position = penumbra::MediaTime::Zero();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  transport->Pump();
  environment.RunUntilIdle();
  ASSERT_TRUE(sink->opened);

  for (size_t grants = 0; grants < 4000 && sink->delivered.size() < 3;
       ++grants) {
    runner->PostTask([&source] { source->RequestSamples(1, 1, 1); });
    environment.RunUntilIdle();
    transport->Pump();
    environment.RunUntilIdle();
  }
  ASSERT_EQ(sink->delivered.size(), 3U);
  EXPECT_EQ(sink->delivered.at(0).samples_before, 0U);
  EXPECT_GT(sink->delivered.at(1).samples_before,
            sink->delivered.at(0).samples_before);
  EXPECT_GT(sink->delivered.at(2).samples_before,
            sink->delivered.at(1).samples_before);
  EXPECT_EQ(sink->delivered.at(2).samples_before + 1, sink->samples.size());
  EXPECT_EQ(sink->delivered.at(1).media.start,
            penumbra::MediaTime::FromSeconds(4));
  EXPECT_EQ(sink->delivered.at(2).media.start,
            penumbra::MediaTime::FromSeconds(8));
}

TEST(AdaptiveSourceTest, AutomaticRenditionIsDecidedWithoutAPlaybackPosition) {
  for (const auto& [known_position, bind_ticket] :
       {std::pair{false, true}, std::pair{true, false},
        std::pair{true, true}}) {
    SCOPED_TRACE(known_position);
    SCOPED_TRACE(bind_ticket);
    base::TestTaskEnvironment environment;
    AdaptiveSourceConfig config = MakeConfig(environment);
    manifest::Presentation presentation = *config.presentation;
    manifest::Period period = *presentation.periods.front();
    manifest::SwitchingSet set = *period.switching_sets.front();
    manifest::Track high = *MakeVideoTrack("m4s", 1, "high");
    manifest::Track low = *MakeVideoTrack("m4s", 1, "low");
    low.bandwidth_bps = 100'000;
    set.tracks = {manifest::Freeze(std::move(high)),
                  manifest::Freeze(std::move(low))};
    period.switching_sets.front() = manifest::Freeze(std::move(set));
    presentation.periods.front() = manifest::Freeze(std::move(period));
    config.presentation =
        std::make_shared<const manifest::Presentation>(std::move(presentation));
    auto sink = std::make_shared<RecordingSink>();
    auto policy = std::make_shared<ScriptedAbrPolicy>(sink.get());
    policy->choice = 2;
    config.abr_policy = policy;

    auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
    const auto fixture = ReadFixture("fragmented_sidx.mp4");
    ASSERT_FALSE(fixture.empty());
    penumbra::test::HttpScript script;
    script.response_start = absl::Milliseconds(1);
    script.completion = absl::Seconds(1);
    penumbra::HttpChunk chunk;
    chunk.data = penumbra::SharedBytes::Adopt(fixture);
    chunk.arrival_time = absl::Seconds(1);
    script.chunks.push_back(std::move(chunk));
    ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
    config.transport = transport;
    auto runner = config.runner;
    auto created = AdaptiveSource::Create(std::move(config));
    ASSERT_TRUE(created.ok()) << created.status();
    auto source = std::move(*created);
    if (known_position) {
      sink->position = penumbra::MediaTime::Zero();
    }
    sink->position_ticket = 7;
    if (bind_ticket) {
      sink->on_open = [&] { source->RequestSamples(7, 1, 1); };
    }
    runner->PostTask([&] { source->Open(sink); });
    environment.RunUntilIdle();
    transport->Pump();
    environment.RunUntilIdle();

    ASSERT_TRUE(sink->opened);
    EXPECT_FALSE(sink->error.has_value());
    EXPECT_EQ(source->SelectedVideoTrackId(), bind_ticket ? "low" : "high");
    EXPECT_EQ(policy->snapshots.empty(), !bind_ticket);
    for (const abr::AbrSnapshot& snapshot : policy->snapshots) {
      if (known_position) {
        EXPECT_GE(snapshot.buffer_ms, 0);
      } else {
        EXPECT_EQ(snapshot.buffer_ms, -1);
      }
    }
    EXPECT_EQ(sink->position_requests.empty(), !bind_ticket);
    EXPECT_TRUE(std::ranges::all_of(
        sink->position_requests,
        [](penumbra::SeekTicket ticket) { return ticket == 7; }));
  }
}

std::shared_ptr<const manifest::Presentation> MakeDatedHlsPresentation(
    absl::Time first_date) {
  manifest::ExplicitSegmentIndexParameters parameters;
  for (int64_t sequence = 0; sequence < 3; ++sequence) {
    manifest::Segment segment;
    segment.sequence_number = sequence;
    segment.start = penumbra::MediaTime::FromSeconds(sequence * 4);
    segment.duration = penumbra::TimeDelta::FromSeconds(4);
    segment.uri =
        "https://cdn.example/segment" + std::to_string(sequence) + ".ts";
    segment.program_date_time = first_date + absl::Seconds(sequence * 4);
    parameters.segments.push_back(std::move(segment));
  }
  auto index = manifest::ExplicitSegmentIndex::Create(std::move(parameters));
  EXPECT_TRUE(index.ok());
  manifest::Track track = *MakeVideoTrack("ts", 1);
  track.segments = manifest::SegmentIndexProvider::Resolved(*index);
  manifest::Presentation presentation;
  presentation.protocol = manifest::Protocol::kHls;
  presentation.type = manifest::PresentationType::kStatic;
  presentation.duration = penumbra::TimeDelta::FromSeconds(12);
  manifest::SwitchingSet set;
  set.id = manifest::SwitchingSetId("video");
  set.type = penumbra::StreamType::kVideo;
  set.tracks.push_back(manifest::Freeze(std::move(track)));
  manifest::Period period;
  period.id = manifest::PeriodId("period");
  period.start = penumbra::MediaTime::Zero();
  period.duration = presentation.duration;
  period.switching_sets.push_back(manifest::Freeze(std::move(set)));
  presentation.periods.push_back(manifest::Freeze(std::move(period)));
  return std::make_shared<const manifest::Presentation>(
      std::move(presentation));
}

TEST(AdaptiveSourceTest, MapsPositionsToHlsDatesAndFollowsPresentationUpdates) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  const absl::Time first = absl::FromUnixMillis(1'704'067'200'250);
  config.presentation = MakeDatedHlsPresentation(first);
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  const std::vector<uint8_t> fixture = ReadFixture("h264_aac.ts");
  ASSERT_FALSE(fixture.empty());
  penumbra::test::HttpScript script;
  script.request_start = absl::Milliseconds(0);
  script.response_start = absl::Milliseconds(1);
  script.completion = absl::Milliseconds(2);
  penumbra::HttpChunk chunk;
  chunk.data = penumbra::SharedBytes::Adopt(fixture);
  chunk.arrival_time = absl::Milliseconds(2);
  script.chunks.push_back(std::move(chunk));
  ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  transport->Pump();
  environment.RunUntilIdle();
  ASSERT_TRUE(sink->opened);

  EXPECT_EQ(source->TimelineStartDate(), first);
  EXPECT_EQ(source->DateAt(penumbra::MediaTime::FromMilliseconds(5'500)),
            first + absl::Milliseconds(5'500));
  EXPECT_FALSE(source->DateAt(penumbra::MediaTime::FromSeconds(40)));

  const absl::Time refreshed = absl::FromUnixMillis(1'704'067'300'000);
  runner->PostTask([&] {
    EXPECT_TRUE(
        source->UpdatePresentation(MakeDatedHlsPresentation(refreshed)).ok());
  });
  environment.RunUntilIdle();
  EXPECT_EQ(source->TimelineStartDate(), refreshed);
  EXPECT_EQ(source->DateAt(penumbra::MediaTime::FromSeconds(4)),
            refreshed + absl::Seconds(4));
  runner->PostTask([&source] { source->Close(); });
  environment.RunUntilIdle();
}

std::string DiscontinuousPlaylist(const std::vector<std::int64_t>& sequences) {
  std::string playlist = "#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:2\n";
  if (!sequences.empty() && sequences.front() != 0) {
    playlist +=
        "#EXT-X-DISCONTINUITY-SEQUENCE:" + std::to_string(sequences.front()) +
        "\n";
  }
  for (size_t position = 0; position < sequences.size(); ++position) {
    if (position > 0 && sequences[position] != sequences[position - 1]) {
      playlist += "#EXT-X-DISCONTINUITY\n";
    }
    playlist += "#EXTINF:2,\npart" + std::to_string(position) + ".ts\n";
  }
  playlist += "#EXT-X-ENDLIST\n";
  return playlist;
}

std::shared_ptr<const manifest::Presentation> MakeDiscontinuousHlsPresentation(
    const std::vector<std::int64_t>& sequences) {
  manifest::HlsParserOptions options;
  options.base_uri = "https://cdn.example/index.m3u8";
  auto parsed =
      manifest::ParseHlsPlaylist(DiscontinuousPlaylist(sequences), options);
  EXPECT_TRUE(parsed.ok()) << parsed.status();
  if (!parsed.ok()) {
    return nullptr;
  }
  return std::make_shared<const manifest::Presentation>(*std::move(parsed));
}

struct DiscontinuityPlayback {
  std::vector<std::int64_t> video_dts_ms;
  std::vector<std::string> requested;
};

DiscontinuityPlayback PlayDiscontinuousHls(
    const std::vector<std::int64_t>& sequences,
    const std::vector<std::string>& fixtures,
    std::optional<penumbra::MediaTime> seek_to = std::nullopt) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  config.presentation = MakeDiscontinuousHlsPresentation(sequences);
  auto transport = std::make_shared<SegmentBodyTransport>();
  for (size_t position = 0; position < fixtures.size(); ++position) {
    std::vector<uint8_t> body = ReadFixture(fixtures[position]);
    EXPECT_FALSE(body.empty());
    transport->bodies["https://cdn.example/part" + std::to_string(position) +
                      ".ts"] = std::move(body);
  }
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  EXPECT_TRUE(created.ok()) << created.status();
  DiscontinuityPlayback result;
  if (!created.ok()) {
    return result;
  }
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  if (seek_to.has_value()) {
    runner->PostTask([&source, seek_to] { source->Seek(2, *seek_to); });
  }
  const std::uint64_t ticket = seek_to.has_value() ? 2 : 1;
  environment.RunUntilIdle();
  transport->Pump();
  environment.RunUntilIdle();
  EXPECT_TRUE(sink->opened);
  for (int round = 0; round < 8; ++round) {
    transport->Pump();
    environment.RunUntilIdle();
    runner->PostTask([&source, ticket] {
      source->RequestSamples(ticket, 1, std::numeric_limits<size_t>::max());
    });
    environment.RunUntilIdle();
  }
  result.requested = transport->urls;
  for (const penumbra::EncodedSample& sample : sink->samples) {
    const penumbra::Timestamp& stamp =
        sample.dts.is_known() ? sample.dts : sample.pts;
    const auto time =
        penumbra::ToMediaTime(stamp, penumbra::Rounding::kNearest);
    EXPECT_TRUE(time.has_value());
    if (!time.has_value()) {
      continue;
    }
    result.video_dts_ms.push_back(time->InMicroseconds() / 1000);
  }
  runner->PostTask([&source] { source->Close(); });
  environment.RunUntilIdle();
  return result;
}

class PassThroughAesDecryptor final : public penumbra::Aes128CbcDecryptor {
 public:
  penumbra::CryptoResult Update(
      std::span<const std::uint8_t> ciphertext) override {
    return {.bytes =
                std::vector<std::uint8_t>(ciphertext.begin(), ciphertext.end()),
            .ok = true};
  }
  penumbra::CryptoResult Finalize() override {
    return {.bytes = {}, .ok = true};
  }
};

class RecordingCryptoProvider final : public penumbra::CryptoProvider {
 public:
  std::unique_ptr<penumbra::Aes128CbcDecryptor> CreateAes128CbcDecryptor(
      std::span<const std::uint8_t> key,
      std::span<const std::uint8_t> iv) override {
    keys.emplace_back(key.begin(), key.end());
    ivs.emplace_back(iv.begin(), iv.end());
    return std::make_unique<PassThroughAesDecryptor>();
  }
  std::unique_ptr<penumbra::Aes128Cipher> CreateAes128Cipher(
      std::span<const std::uint8_t> key) override {
    cipher_keys.emplace_back(key.begin(), key.end());
    if (!ciphers) {
      return nullptr;
    }
    return std::make_unique<PassThroughCipher>(&cbc_blocks, &ctr_bytes);
  }
  std::vector<std::vector<std::uint8_t>> keys;
  std::vector<std::vector<std::uint8_t>> ivs;
  std::vector<std::vector<std::uint8_t>> cipher_keys;
  size_t cbc_blocks = 0;
  size_t ctr_bytes = 0;
  bool ciphers = true;

 private:
  class PassThroughCipher final : public penumbra::Aes128Cipher {
   public:
    PassThroughCipher(size_t* blocks, size_t* ctr_bytes)
        : blocks_(blocks), ctr_bytes_(ctr_bytes) {}
    bool DecryptCtr(std::span<const std::uint8_t> counter,
                    std::span<const std::uint8_t> input,
                    std::span<std::uint8_t> output) override {
      static_cast<void>(counter);
      *ctr_bytes_ += input.size();
      std::ranges::copy(input, output.begin());
      return true;
    }
    bool DecryptCbc(std::span<const std::uint8_t> iv,
                    std::span<const std::uint8_t> input,
                    std::span<std::uint8_t> output) override {
      static_cast<void>(iv);
      *blocks_ += input.size() / 16;
      std::ranges::copy(input, output.begin());
      return true;
    }

   private:
    size_t* blocks_;
    size_t* ctr_bytes_;
  };
};

std::vector<std::uint8_t> MarkSampleAes(std::vector<std::uint8_t> ts) {
  constexpr size_t kPacket = 188;
  std::optional<std::uint16_t> pmt_pid;
  const std::span<std::uint8_t> all(ts);
  for (size_t at = 0; at + kPacket <= all.size(); at += kPacket) {
    const std::span<std::uint8_t> packet = all.subspan(at, kPacket);
    const auto pid =
        static_cast<std::uint16_t>(((packet[1] & 0x1f) << 8) | packet[2]);
    if ((packet[1] & 0x40) == 0 || (packet[3] & 0x10) == 0) {
      continue;
    }
    size_t start = 4;
    if ((packet[3] & 0x20) != 0) {
      start += 1 + packet[4];
    }
    start += 1 + packet[start];
    const std::span<std::uint8_t> section = packet.subspan(start);
    const size_t length =
        static_cast<size_t>(((section[1] & 0x0f) << 8) | section[2]) + 3;
    if (pid == 0 && section[0] == 0x00) {
      pmt_pid =
          static_cast<std::uint16_t>(((section[10] & 0x1f) << 8) | section[11]);
      continue;
    }
    if (!pmt_pid.has_value() || pid != *pmt_pid || section[0] != 0x02) {
      continue;
    }
    const auto program_info =
        static_cast<size_t>(((section[10] & 0x0f) << 8) | section[11]);
    for (size_t es = 12 + program_info; es + 5 <= length - 4;) {
      if (section[es] == 0x1b) {
        section[es] = 0xdb;
      } else if (section[es] == 0x0f) {
        section[es] = 0xcf;
      }
      es += 5 + static_cast<size_t>(((section[es + 3] & 0x0f) << 8) |
                                    section[es + 4]);
    }
    const std::uint32_t crc = demux::ts::Crc32Mpeg(section.first(length - 4));
    section[length - 4] = static_cast<std::uint8_t>(crc >> 24);
    section[length - 3] = static_cast<std::uint8_t>(crc >> 16);
    section[length - 2] = static_cast<std::uint8_t>(crc >> 8);
    section[length - 1] = static_cast<std::uint8_t>(crc);
  }
  return ts;
}

struct SampleAesPlayback {
  std::shared_ptr<RecordingCryptoProvider> crypto;
  std::shared_ptr<RecordingSink> sink;
};

struct SampleAesHls {
  bool ciphers = true;
  std::string method = "SAMPLE-AES";
  std::string segment = "part0.ts";
  std::vector<std::uint8_t> body;
  std::vector<std::uint8_t> init;
  uint32_t track_id = 1;
};

SampleAesPlayback PlaySampleAesHls(SampleAesHls hls) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  manifest::HlsParserOptions options;
  options.base_uri = "https://cdn.example/index.m3u8";
  const std::string map =
      hls.init.empty() ? "" : "#EXT-X-MAP:URI=\"init.mp4\"\n";
  auto parsed = manifest::ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-VERSION:6\n#EXT-X-TARGETDURATION:2\n"
      "#EXT-X-MEDIA-SEQUENCE:7\n#EXT-X-KEY:METHOD=" +
          hls.method + ",URI=\"media.key\"\n" + map + "#EXTINF:2,\n" +
          hls.segment + "\n#EXT-X-ENDLIST\n",
      options);
  EXPECT_TRUE(parsed.ok()) << parsed.status();
  config.presentation =
      std::make_shared<const manifest::Presentation>(*std::move(parsed));
  auto transport = std::make_shared<SegmentBodyTransport>();
  transport->bodies["https://cdn.example/media.key"] =
      std::vector<std::uint8_t>(16, 0x5a);
  transport->bodies["https://cdn.example/" + hls.segment] =
      hls.body.empty() ? MarkSampleAes(ReadFixture("h264_aac.ts"))
                       : std::move(hls.body);
  if (!hls.init.empty()) {
    transport->bodies["https://cdn.example/init.mp4"] = std::move(hls.init);
  }
  config.transport = transport;
  SampleAesPlayback played{
      .crypto = std::make_shared<RecordingCryptoProvider>(),
      .sink = std::make_shared<RecordingSink>()};
  played.crypto->ciphers = hls.ciphers;
  config.crypto = played.crypto;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  EXPECT_TRUE(created.ok()) << created.status();
  if (!created.ok()) {
    return played;
  }
  auto source = std::move(*created);
  runner->PostTask([&source, &played] { source->Open(played.sink); });
  environment.RunUntilIdle();
  for (int round = 0; round < 8; ++round) {
    transport->Pump();
    environment.RunUntilIdle();
    runner->PostTask([&source, track_id = hls.track_id] {
      source->RequestSamples(1, track_id, std::numeric_limits<size_t>::max());
    });
    environment.RunUntilIdle();
  }
  runner->PostTask([&source] { source->Close(); });
  environment.RunUntilIdle();
  return played;
}

TEST(AdaptiveSourceTest, HlsSampleAesTransportStreamsAreDecryptedPerSample) {
  const SampleAesPlayback played = PlaySampleAesHls(SampleAesHls{});
  EXPECT_TRUE(played.sink->opened);
  EXPECT_FALSE(played.sink->error.has_value());
  EXPECT_EQ(played.sink->samples.size(), 50U);
  EXPECT_TRUE(played.crypto->keys.empty());
  ASSERT_FALSE(played.crypto->cipher_keys.empty());
  EXPECT_EQ(played.crypto->cipher_keys[0], std::vector<std::uint8_t>(16, 0x5a));
  EXPECT_GT(played.crypto->cbc_blocks, 0U);
}

TEST(AdaptiveSourceTest, HlsSampleAesFailsWithoutACipher) {
  SampleAesHls hls;
  hls.ciphers = false;
  const SampleAesPlayback played = PlaySampleAesHls(std::move(hls));
  EXPECT_TRUE(played.sink->samples.empty());
  EXPECT_TRUE(played.sink->error.has_value());
  EXPECT_FALSE(played.crypto->cipher_keys.empty());
}

TEST(AdaptiveSourceTest, HlsSampleAesPackedAudioIsDecryptedPerFrame) {
  std::vector<std::uint8_t> body = PackedTimestampTag(900000);
  for (int frame = 0; frame < 3; ++frame) {
    Append(body, Ac3Frame());
  }
  SampleAesHls hls;
  hls.segment = "audio0.ac3";
  hls.body = std::move(body);
  hls.track_id = 2;
  const SampleAesPlayback played = PlaySampleAesHls(std::move(hls));
  EXPECT_TRUE(played.sink->opened);
  EXPECT_FALSE(played.sink->error.has_value());
  EXPECT_EQ(played.sink->samples.size(), 3U);
  ASSERT_FALSE(played.crypto->cipher_keys.empty());
  EXPECT_EQ(played.crypto->cbc_blocks, 3U * ((320 - 16) / 16));
}

TEST(AdaptiveSourceTest, HlsSampleAesPackedMp3IsUnsupported) {
  std::vector<std::uint8_t> body = PackedTimestampTag(900000);
  Append(body, Mp3Frame());
  SampleAesHls hls;
  hls.segment = "audio0.mp3";
  hls.body = std::move(body);
  hls.track_id = 2;
  const SampleAesPlayback played = PlaySampleAesHls(std::move(hls));
  EXPECT_TRUE(played.sink->samples.empty());
  EXPECT_TRUE(played.sink->error.has_value());
  EXPECT_TRUE(played.crypto->cipher_keys.empty());
}

std::pair<std::vector<std::uint8_t>, std::vector<std::uint8_t>>
SplitFragmentedFixture(const std::string& name) {
  const std::vector<std::uint8_t> file = ReadFixture(name);
  size_t at = 0;
  while (at + 8 <= file.size()) {
    const auto size =
        static_cast<size_t>((file[at] << 24) | (file[at + 1] << 16) |
                            (file[at + 2] << 8) | file[at + 3]);
    if (std::string(file.begin() + static_cast<std::ptrdiff_t>(at) + 4,
                    file.begin() + static_cast<std::ptrdiff_t>(at) + 8) ==
        "moof") {
      break;
    }
    at += size;
  }
  const auto split = file.begin() + static_cast<std::ptrdiff_t>(at);
  return {std::vector<std::uint8_t>(file.begin(), split),
          std::vector<std::uint8_t>(split, file.end())};
}

SampleAesPlayback PlayFragmentedSampleAes(const std::string& method,
                                          const std::string& fixture,
                                          bool ciphers = true) {
  auto [init, fragments] = SplitFragmentedFixture(fixture);
  SampleAesHls hls;
  hls.ciphers = ciphers;
  hls.method = method;
  hls.segment = "part0.m4s";
  hls.body = std::move(fragments);
  hls.init = std::move(init);
  return PlaySampleAesHls(std::move(hls));
}

TEST(AdaptiveSourceTest, HlsSampleAesFragmentedMp4IsDecryptedAsCbcs) {
  const SampleAesPlayback played =
      PlayFragmentedSampleAes("SAMPLE-AES", "cbcs_video.mp4");
  EXPECT_TRUE(played.sink->opened);
  EXPECT_FALSE(played.sink->error.has_value());
  EXPECT_EQ(played.sink->samples.size(), 100U);
  for (const penumbra::EncodedSample& sample : played.sink->samples) {
    EXPECT_FALSE(sample.encryption.has_value());
  }
  ASSERT_EQ(played.crypto->cipher_keys.size(), 1U);
  EXPECT_EQ(played.crypto->cipher_keys[0], std::vector<std::uint8_t>(16, 0x5a));
  EXPECT_GT(played.crypto->cbc_blocks, 0U);
  EXPECT_EQ(played.crypto->ctr_bytes, 0U);
}

TEST(AdaptiveSourceTest, HlsSampleAesCtrFragmentedMp4IsDecryptedAsCenc) {
  const SampleAesPlayback played =
      PlayFragmentedSampleAes("SAMPLE-AES-CTR", "cenc_video.mp4");
  EXPECT_TRUE(played.sink->opened);
  EXPECT_FALSE(played.sink->error.has_value());
  EXPECT_EQ(played.sink->samples.size(), 100U);
  for (const penumbra::EncodedSample& sample : played.sink->samples) {
    EXPECT_FALSE(sample.encryption.has_value());
  }
  EXPECT_EQ(played.crypto->cipher_keys.size(), 1U);
  EXPECT_GT(played.crypto->ctr_bytes, 0U);
  EXPECT_EQ(played.crypto->cbc_blocks, 0U);
}

TEST(AdaptiveSourceTest, HlsSampleAesFragmentedMp4FailsWithoutACipher) {
  const SampleAesPlayback played =
      PlayFragmentedSampleAes("SAMPLE-AES", "cbcs_video.mp4", false);
  EXPECT_TRUE(played.sink->samples.empty());
  EXPECT_TRUE(played.sink->error.has_value());
}

struct LowLatencySampleAes {
  std::string method = "SAMPLE-AES";
  std::string extension = ".ts";
  int segment_seconds = 4;
  int part_seconds = 2;
  std::vector<std::uint8_t> init;
  std::vector<std::uint8_t> complete;
  std::vector<std::vector<std::uint8_t>> parts;
  std::optional<size_t> rotate_at;
};

struct LowLatencySampleAesRun {
  std::shared_ptr<RecordingCryptoProvider> crypto =
      std::make_shared<RecordingCryptoProvider>();
  std::shared_ptr<RecordingSink> sink = std::make_shared<RecordingSink>();
  std::vector<std::string> video_pts;
  std::vector<std::string> urls;
};

std::vector<std::uint8_t> KeyBytes(std::uint8_t value) {
  std::vector<std::uint8_t> bytes(16, value);
  return bytes;
}

LowLatencySampleAesRun PlayLowLatencySampleAes(LowLatencySampleAes hls) {
  LowLatencySampleAesRun run;
  base::TestTaskEnvironment environment;
  settings::Store store(settings::GetRegistry(), settings::Platform::kLinux);
  EXPECT_TRUE(store
                  .Set(settings::Layer::kIntegrator,
                       settings::kHlsLlBlockingReload, false)
                  .ok());
  AdaptiveSourceConfig config = MakeConfig(environment);
  config.settings = store.TakeSnapshot();
  const std::string uri = "https://cdn.example/live";
  std::string playlist = absl::StrCat(
      "#EXTM3U\n#EXT-X-VERSION:9\n#EXT-X-TARGETDURATION:", hls.segment_seconds,
      "\n#EXT-X-MEDIA-SEQUENCE:0\n"
      "#EXT-X-SERVER-CONTROL:CAN-BLOCK-RELOAD=YES,PART-HOLD-BACK=",
      hls.part_seconds * 3, "\n#EXT-X-PART-INF:PART-TARGET=", hls.part_seconds,
      "\n#EXT-X-PROGRAM-DATE-TIME:2026-01-01T00:00:00.000Z\n");
  if (!hls.init.empty()) {
    playlist.append("#EXT-X-MAP:URI=\"init.mp4\"\n");
  }
  absl::StrAppend(&playlist, "#EXT-X-KEY:METHOD=", hls.method,
                  ",URI=\"a.key\"\n#EXTINF:", hls.segment_seconds,
                  ",\nsegment0", hls.extension, "\n");
  auto transport = std::make_shared<SegmentBodyTransport>();
  for (size_t part = 0; part < hls.parts.size(); ++part) {
    if (hls.rotate_at == part) {
      absl::StrAppend(&playlist, "#EXT-X-KEY:METHOD=", hls.method,
                      ",URI=\"b.key\"\n");
    }
    const std::string name = absl::StrCat("segment1.", part, hls.extension);
    absl::StrAppend(&playlist, "#EXT-X-PART:DURATION=", hls.part_seconds,
                    ",URI=\"", name, "\"", part == 0 ? ",INDEPENDENT=YES" : "",
                    "\n");
    transport->bodies["https://cdn.example/" + name] =
        std::move(hls.parts[part]);
  }
  manifest::HlsParserOptions options;
  options.base_uri = uri;
  auto parsed = manifest::ParseHlsPlaylist(playlist, options);
  EXPECT_TRUE(parsed.ok()) << parsed.status();
  if (!parsed.ok()) {
    return run;
  }
  config.presentation =
      std::make_shared<const manifest::Presentation>(*std::move(parsed));
  config.manifest_url = uri;
  config.initial_position = penumbra::MediaTime::FromMilliseconds(100);
  transport->bodies[uri] =
      std::vector<std::uint8_t>(playlist.begin(), playlist.end());
  transport->bodies["https://cdn.example/a.key"] = KeyBytes(0x5a);
  transport->bodies["https://cdn.example/b.key"] = KeyBytes(0x6b);
  transport->bodies["https://cdn.example/segment0" + hls.extension] =
      std::move(hls.complete);
  if (!hls.init.empty()) {
    transport->bodies["https://cdn.example/init.mp4"] = std::move(hls.init);
  }
  config.transport = transport;
  config.crypto = run.crypto;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  EXPECT_TRUE(created.ok()) << created.status();
  if (!created.ok()) {
    return run;
  }
  auto source = std::move(*created);
  runner->PostTask([&source, sink = run.sink] { source->Open(sink); });
  environment.RunUntilIdle();
  const auto pump = [&] {
    for (int round = 0; round < 6; ++round) {
      transport->Pump();
      environment.RunUntilIdle();
      runner->PostTask([&source] {
        source->RequestSamples(1, 1, std::numeric_limits<size_t>::max());
      });
      environment.RunUntilIdle();
    }
  };
  pump();
  absl::StrAppend(&playlist, "#EXTINF:", hls.segment_seconds, ",\nsegment1",
                  hls.extension, "\n");
  transport->bodies[uri] =
      std::vector<std::uint8_t>(playlist.begin(), playlist.end());
  environment.FastForwardBy(absl::Seconds(hls.segment_seconds));
  pump();
  for (const penumbra::EncodedSample& sample : run.sink->samples) {
    if (sample.track_id == 1U) {
      run.video_pts.push_back(sample.pts.ToString());
    }
  }
  run.urls = transport->urls;
  runner->PostTask([&source] { source->Close(); });
  environment.RunUntilIdle();
  return run;
}

std::vector<std::vector<std::uint8_t>> SplitTransportStream(
    const std::vector<std::uint8_t>& stream) {
  const size_t half = (stream.size() / 376) * 188;
  return {
      std::vector<std::uint8_t>(
          stream.begin(), stream.begin() + static_cast<std::ptrdiff_t>(half)),
      std::vector<std::uint8_t>(
          stream.begin() + static_cast<std::ptrdiff_t>(half), stream.end())};
}

std::vector<std::vector<std::uint8_t>> SplitFragments(
    const std::vector<std::uint8_t>& fragments) {
  std::vector<std::vector<std::uint8_t>> split;
  size_t at = 0;
  size_t begin = 0;
  while (at + 8 <= fragments.size()) {
    const auto size =
        static_cast<size_t>((fragments[at] << 24) | (fragments[at + 1] << 16) |
                            (fragments[at + 2] << 8) | fragments[at + 3]);
    if (at > begin &&
        std::string(fragments.begin() + static_cast<std::ptrdiff_t>(at) + 4,
                    fragments.begin() + static_cast<std::ptrdiff_t>(at) + 8) ==
            "moof") {
      split.emplace_back(fragments.begin() + static_cast<std::ptrdiff_t>(begin),
                         fragments.begin() + static_cast<std::ptrdiff_t>(at));
      begin = at;
    }
    at += size;
  }
  split.emplace_back(fragments.begin() + static_cast<std::ptrdiff_t>(begin),
                     fragments.end());
  return split;
}

LowLatencySampleAes TransportStreamParts(std::optional<size_t> rotate_at) {
  LowLatencySampleAes hls;
  hls.complete = MarkSampleAes(ReadFixture("hls_sliding_0.ts"));
  hls.parts =
      SplitTransportStream(MarkSampleAes(ReadFixture("hls_sliding_1.ts")));
  hls.rotate_at = rotate_at;
  return hls;
}

LowLatencySampleAes FragmentedParts(const std::string& method,
                                    const std::string& fixture,
                                    std::optional<size_t> rotate_at) {
  auto [init, fragments] = SplitFragmentedFixture(fixture);
  std::vector<std::vector<std::uint8_t>> split = SplitFragments(fragments);
  EXPECT_EQ(split.size(), 4U);
  LowLatencySampleAes hls;
  hls.method = method;
  hls.extension = ".m4s";
  hls.segment_seconds = 2;
  hls.part_seconds = 1;
  hls.init = std::move(init);
  if (split.size() == 4) {
    hls.complete = split[0];
    hls.complete.insert(hls.complete.end(), split[1].begin(), split[1].end());
    hls.parts = {split[2], split[3]};
  }
  hls.rotate_at = rotate_at;
  return hls;
}

bool Requested(const LowLatencySampleAesRun& run, const std::string& url) {
  return std::ranges::count(run.urls, "https://cdn.example/" + url) > 0;
}

TEST(AdaptiveSourceTest, LowLatencySampleAesTransportStreamPartsAreDecrypted) {
  const LowLatencyHlsRun clear = RunLowLatencyHls(true);
  const LowLatencySampleAesRun run =
      PlayLowLatencySampleAes(TransportStreamParts(std::nullopt));
  ASSERT_FALSE(clear.failed);
  EXPECT_FALSE(run.sink->error.has_value());
  EXPECT_TRUE(Requested(run, "segment1.0.ts"));
  EXPECT_TRUE(Requested(run, "segment1.1.ts"));
  EXPECT_FALSE(Requested(run, "segment1.ts"));
  EXPECT_EQ(run.video_pts, clear.video_pts);
  EXPECT_EQ(run.crypto->cipher_keys, (std::vector<std::vector<std::uint8_t>>{
                                         KeyBytes(0x5a), KeyBytes(0x5a)}));
  EXPECT_GT(run.crypto->cbc_blocks, 0U);
}

TEST(AdaptiveSourceTest, LowLatencySampleAesKeyRotationMidSegmentSwapsTheKey) {
  const LowLatencySampleAesRun steady =
      PlayLowLatencySampleAes(TransportStreamParts(std::nullopt));
  const LowLatencySampleAesRun rotated =
      PlayLowLatencySampleAes(TransportStreamParts(1));
  EXPECT_FALSE(rotated.sink->error.has_value());
  EXPECT_TRUE(Requested(rotated, "b.key"));
  EXPECT_EQ(rotated.video_pts, steady.video_pts);
  EXPECT_EQ(rotated.crypto->cipher_keys,
            (std::vector<std::vector<std::uint8_t>>{
                KeyBytes(0x5a), KeyBytes(0x5a), KeyBytes(0x6b)}));
}

TEST(AdaptiveSourceTest, LowLatencySampleAesFragmentedPartsAreDecrypted) {
  for (const auto& [method, fixture] :
       std::vector<std::pair<std::string, std::string>>{
           {"SAMPLE-AES", "cbcs_video.mp4"},
           {"SAMPLE-AES-CTR", "cenc_video.mp4"}}) {
    const LowLatencySampleAesRun run =
        PlayLowLatencySampleAes(FragmentedParts(method, fixture, 1));
    EXPECT_FALSE(run.sink->error.has_value()) << method;
    EXPECT_TRUE(Requested(run, "segment1.1.m4s")) << method;
    EXPECT_EQ(run.sink->samples.size(), 100U) << method;
    for (const penumbra::EncodedSample& sample : run.sink->samples) {
      EXPECT_FALSE(sample.encryption.has_value()) << method;
    }
    EXPECT_EQ(run.crypto->cipher_keys,
              (std::vector<std::vector<std::uint8_t>>{
                  KeyBytes(0x5a), KeyBytes(0x5a), KeyBytes(0x6b)}))
        << method;
    EXPECT_GT(
        method == "SAMPLE-AES" ? run.crypto->cbc_blocks : run.crypto->ctr_bytes,
        0U)
        << method;
  }
}

TEST(AdaptiveSourceTest, HlsSampleAesCtrTransportStreamsAreUnsupported) {
  SampleAesHls hls;
  hls.method = "SAMPLE-AES-CTR";
  const SampleAesPlayback played = PlaySampleAesHls(std::move(hls));
  EXPECT_TRUE(played.sink->samples.empty());
  EXPECT_TRUE(played.sink->error.has_value());
  EXPECT_TRUE(played.crypto->cipher_keys.empty());
}

TEST(AdaptiveSourceTest, HlsAes128SegmentsUseTheConfiguredCryptoProvider) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  manifest::HlsParserOptions options;
  options.base_uri = "https://cdn.example/index.m3u8";
  auto parsed = manifest::ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:2\n"
      "#EXT-X-MEDIA-SEQUENCE:7\n"
      "#EXT-X-KEY:METHOD=AES-128,URI=\"media.key\"\n"
      "#EXTINF:2,\npart0.ts\n#EXT-X-ENDLIST\n",
      options);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  config.presentation =
      std::make_shared<const manifest::Presentation>(*std::move(parsed));
  auto transport = std::make_shared<SegmentBodyTransport>();
  const std::vector<uint8_t> key(16, 0x5a);
  transport->bodies["https://cdn.example/media.key"] = key;
  transport->bodies["https://cdn.example/part0.ts"] =
      ReadFixture("h264_aac.ts");
  config.transport = transport;
  auto crypto = std::make_shared<RecordingCryptoProvider>();
  config.crypto = crypto;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  for (int round = 0; round < 8; ++round) {
    transport->Pump();
    environment.RunUntilIdle();
    runner->PostTask([&source] {
      source->RequestSamples(1, 1, std::numeric_limits<size_t>::max());
    });
    environment.RunUntilIdle();
  }

  EXPECT_TRUE(sink->opened);
  EXPECT_EQ(sink->samples.size(), 50U);
  ASSERT_EQ(crypto->keys.size(), 1U);
  EXPECT_EQ(crypto->keys[0], key);
  std::vector<std::uint8_t> iv(16, 0);
  iv[15] = 7;
  EXPECT_EQ(crypto->ivs[0], iv);
  runner->PostTask([&source] { source->Close(); });
  environment.RunUntilIdle();
}

TEST(AdaptiveSourceTest, HlsPlaysAcrossATimestampBaseDiscontinuity) {
  const DiscontinuityPlayback played =
      PlayDiscontinuousHls({0, 1}, {"h264_aac.ts", "h264_aac_rebased.ts"});
  ASSERT_EQ(played.video_dts_ms.size(), 100U);
  EXPECT_TRUE(std::ranges::is_sorted(played.video_dts_ms));
  EXPECT_EQ(played.video_dts_ms.front(), 0);
  EXPECT_EQ(played.video_dts_ms[49], 1960);
  EXPECT_EQ(played.video_dts_ms[50], 2000);
  EXPECT_EQ(played.video_dts_ms.back(), 3960);
}

TEST(AdaptiveSourceTest, HlsRequestsEverySegmentAcrossADiscontinuity) {
  const DiscontinuityPlayback played = PlayDiscontinuousHls(
      {0, 1, 1, 2}, {"h264_aac.ts", "h264_aac_rebased.ts",
                     "h264_aac_rebased.ts", "h264_aac.ts"});
  EXPECT_EQ(
      played.requested,
      (std::vector<std::string>{
          "https://cdn.example/part0.ts", "https://cdn.example/part1.ts",
          "https://cdn.example/part2.ts", "https://cdn.example/part3.ts"}));
  EXPECT_EQ(played.video_dts_ms.size(), 200U);
}

TEST(AdaptiveSourceTest, HlsVodStartingLateStartsItsTimelineAtZero) {
  const DiscontinuityPlayback played =
      PlayDiscontinuousHls({0}, {"h264_aac_rebased.ts"});
  ASSERT_EQ(played.video_dts_ms.size(), 50U);
  EXPECT_EQ(played.video_dts_ms.front(), 0);
  EXPECT_EQ(played.video_dts_ms.back(), 1960);
}

TEST(AdaptiveSourceTest, HlsSeekBeforeTheFirstSampleUsesTheSameTimeline) {
  const DiscontinuityPlayback played = PlayDiscontinuousHls(
      {0, 0}, {"h264_aac_rebased.ts", "h264_aac_rebased.ts"},
      penumbra::MediaTime::FromSeconds(2));
  ASSERT_EQ(played.video_dts_ms.size(), 50U);
  EXPECT_EQ(played.video_dts_ms.front(), 2000);
}

TEST(AdaptiveSourceTest, HlsWithoutDiscontinuityDoesNotRebaseLaterSegments) {
  const DiscontinuityPlayback played =
      PlayDiscontinuousHls({0, 0}, {"h264_aac.ts", "h264_aac_rebased.ts"});
  ASSERT_EQ(played.video_dts_ms.size(), 100U);
  EXPECT_EQ(played.video_dts_ms.front(), 0);
  EXPECT_EQ(played.video_dts_ms[49], 1960);
  EXPECT_GT(played.video_dts_ms[50], 3'000'000);
}

TEST(AdaptiveSourceTest, HlsReusesTheShiftOfASequenceForLaterSegments) {
  const DiscontinuityPlayback played = PlayDiscontinuousHls(
      {0, 1, 1}, {"h264_aac.ts", "h264_aac_rebased.ts", "h264_aac_rebased.ts"});
  ASSERT_EQ(played.video_dts_ms.size(), 150U);
  EXPECT_EQ(played.video_dts_ms[50], 2000);
  EXPECT_EQ(played.video_dts_ms[100], 2000);
  for (size_t index = 0; index < 50; ++index) {
    EXPECT_EQ(played.video_dts_ms[100 + index],
              played.video_dts_ms[50 + index]);
  }
}

TEST(AdaptiveSourceTest, HlsRebasesEverySequenceAfterTheAnchor) {
  const DiscontinuityPlayback played = PlayDiscontinuousHls(
      {4, 5, 6}, {"h264_aac.ts", "h264_aac_rebased.ts", "h264_aac.ts"});
  ASSERT_EQ(played.video_dts_ms.size(), 150U);
  EXPECT_TRUE(std::ranges::is_sorted(played.video_dts_ms));
  EXPECT_EQ(played.video_dts_ms[50], 2000);
  EXPECT_EQ(played.video_dts_ms[100], 4000);
}

class MetadataTimes final : public ProgressiveTextObserver {
 public:
  void OnFontAttachments(std::vector<penumbra::SharedBytes> fonts) override {
    static_cast<void>(fonts);
  }
  void OnTextStreams(std::vector<penumbra::StreamInfo> streams) override {
    static_cast<void>(streams);
  }
  void OnTextSample(penumbra::StreamInfo stream,
                    penumbra::EncodedSample sample) override {
    static_cast<void>(stream);
    static_cast<void>(sample);
  }
  void OnMetadataStream(const demux::MetadataStreamInfo& stream) override {
    static_cast<void>(stream);
  }
  void OnTimedMetadata(demux::TimedMetadataItem item) override {
    const std::optional<penumbra::MediaTime> time =
        penumbra::ToMediaTime(item.time, penumbra::Rounding::kNearest);
    if (time.has_value()) {
      times_us.push_back(time->InMicroseconds());
    }
  }

  std::vector<std::int64_t> times_us;
};

struct Fmp4Playback {
  std::vector<penumbra::EncodedSample> video;
  std::vector<penumbra::EncodedSample> audio;
};

Fmp4Playback PlayHlsFmp4WithEditedVideo(
    manifest::PresentationType type,
    std::optional<std::int64_t> late_start_ticks = std::nullopt,
    std::int64_t shared_delay_ms = 0,
    std::shared_ptr<ProgressiveTextObserver> observer = nullptr,
    int metadata_count = 1) {
  demux::test::TrackSpec video;
  video.id = 1;
  video.timescale = 30000;
  video.codec = demux::test::TestCodec::kAvc;
  video.edits = {demux::test::MakeEdit(shared_delay_ms + 21, -1),
                 demux::test::MakeEdit(0, 0)};
  demux::test::TrackSpec audio;
  audio.id = 2;
  audio.timescale = 44100;
  audio.codec = demux::test::TestCodec::kAac;
  if (shared_delay_ms > 0) {
    audio.edits = {demux::test::MakeEdit(shared_delay_ms, -1),
                   demux::test::MakeEdit(0, 0)};
  }
  for (size_t index = 0; index < 8; ++index) {
    video.samples.push_back(demux::test::MakeSample(
        200 + static_cast<uint32_t>(index), 1001, 0, index % 4 == 0));
    audio.samples.push_back(demux::test::MakeSample(
        80 + static_cast<uint32_t>(index), 1024, 0, true));
  }
  demux::test::FragmentedSpec spec;
  if (late_start_ticks.has_value()) {
    audio.timescale = video.timescale;
    spec.tfdt_override[0] = *late_start_ticks;
  }
  spec.tracks = {video, audio};
  spec.fragments = 1;
  spec.samples_per_fragment = 8;
  if (observer != nullptr) {
    for (int index = 0; index < metadata_count; ++index) {
      const auto box = demux::test::EmsgV1(
          "https://aomedia.org/emsg/ID3", "", video.timescale,
          static_cast<std::uint64_t>(late_start_ticks.value_or(0)), 0,
          static_cast<std::uint32_t>(index + 1), {'I', 'D', '3', 4, 0});
      auto& boxes = spec.boxes_before_fragment[0];
      boxes.insert(boxes.end(), box.begin(), box.end());
    }
  }
  const demux::test::FragmentedFile file = demux::test::BuildFragmented(spec);
  const auto split = static_cast<std::ptrdiff_t>(file.init_size);

  const bool master = type == manifest::PresentationType::kDynamic;
  const std::string media_prefix =
      master ? "https://cdn.example/v0/" : "https://cdn.example/";
  const std::string media_playlist =
      "#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:2\n"
      "#EXT-X-PLAYLIST-TYPE:VOD\n#EXT-X-MAP:URI=\"init.mp4\"\n"
      "#EXTINF:2,\npart0.m4s\n#EXT-X-ENDLIST\n";
  manifest::HlsParserOptions options;
  options.base_uri = "https://cdn.example/index.m3u8";
  auto parsed = manifest::ParseHlsPlaylist(
      master ? "#EXTM3U\n#EXT-X-VERSION:7\n"
               "#EXT-X-STREAM-INF:BANDWIDTH=600000,RESOLUTION=320x180,"
               "CODECS=\"avc1.64000d,mp4a.40.2\"\nv0/index.m3u8\n"
             : media_playlist,
      options);
  EXPECT_TRUE(parsed.ok()) << parsed.status();
  Fmp4Playback result;
  if (!parsed.ok()) {
    return result;
  }
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  config.presentation =
      std::make_shared<const manifest::Presentation>(*std::move(parsed));
  auto transport = std::make_shared<SegmentBodyTransport>();
  transport->bodies[media_prefix + "index.m3u8"] = {media_playlist.begin(),
                                                    media_playlist.end()};
  transport->bodies[media_prefix + "init.mp4"] = {file.bytes.begin(),
                                                  file.bytes.begin() + split};
  transport->bodies[media_prefix + "part0.m4s"] = {file.bytes.begin() + split,
                                                   file.bytes.end()};
  config.transport = transport;
  config.text_observer = std::move(observer);
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  EXPECT_TRUE(created.ok()) << created.status();
  if (!created.ok()) {
    return result;
  }
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  for (int round = 0; round < 8; ++round) {
    transport->Pump();
    environment.RunUntilIdle();
    for (const uint32_t track : {1U, 2U}) {
      runner->PostTask([&source, track] {
        source->RequestSamples(1, track, std::numeric_limits<size_t>::max());
      });
      environment.RunUntilIdle();
    }
  }
  EXPECT_TRUE(sink->opened);
  for (const penumbra::EncodedSample& sample : sink->samples) {
    (sample.track_id == 1 ? result.video : result.audio).push_back(sample);
  }
  runner->PostTask([&source] { source->Close(); });
  environment.RunUntilIdle();
  return result;
}

void ExpectEditedVideoKeepsItsDelay(
    manifest::PresentationType type,
    std::optional<std::int64_t> late_start_ticks = std::nullopt,
    std::int64_t shared_delay_ms = 0) {
  const Fmp4Playback played =
      PlayHlsFmp4WithEditedVideo(type, late_start_ticks, shared_delay_ms);
  ASSERT_EQ(played.video.size(), 8U);
  ASSERT_EQ(played.audio.size(), 8U);
  const auto video = penumbra::ToMediaTime(played.video.front().dts,
                                           penumbra::Rounding::kNearest);
  const auto audio = penumbra::ToMediaTime(played.audio.front().dts,
                                           penumbra::Rounding::kNearest);
  ASSERT_TRUE(video.has_value());
  ASSERT_TRUE(audio.has_value());
  EXPECT_EQ(audio->InMicroseconds(), 0);
  EXPECT_EQ(video->InMicroseconds(), 21'000);
  EXPECT_EQ(played.video.front().pts.value, 630);
}

TEST(AdaptiveSourceTest, HlsFmp4KeepsTheInitialEmptyEditOfItsOwnTrack) {
  ExpectEditedVideoKeepsItsDelay(manifest::PresentationType::kStatic);
}

TEST(AdaptiveSourceTest, HlsFmp4VodStartingLateStartsItsTimelineAtZero) {
  ExpectEditedVideoKeepsItsDelay(manifest::PresentationType::kStatic,
                                 30000 * 100);
}

TEST(AdaptiveSourceTest, HlsFmp4MetadataAheadOfTheFirstSampleIsRebasedWithIt) {
  auto observer = std::make_shared<MetadataTimes>();
  const Fmp4Playback played = PlayHlsFmp4WithEditedVideo(
      manifest::PresentationType::kStatic, 30000 * 100, 0, observer);
  ASSERT_EQ(played.video.size(), 8U);
  EXPECT_EQ(observer->times_us, std::vector<std::int64_t>{0});
}

TEST(AdaptiveSourceTest, HlsFmp4MetadataBeyondTheHoldLimitIsDropped) {
  auto observer = std::make_shared<MetadataTimes>();
  const Fmp4Playback played = PlayHlsFmp4WithEditedVideo(
      manifest::PresentationType::kStatic, 30000 * 100, 0, observer, 65);
  ASSERT_EQ(played.video.size(), 8U);
  EXPECT_EQ(observer->times_us, std::vector<std::int64_t>(64, 0));
}

TEST(AdaptiveSourceTest, HlsFmp4VodDropsAnEmptyEditThatEveryTrackShares) {
  ExpectEditedVideoKeepsItsDelay(manifest::PresentationType::kStatic,
                                 std::nullopt, 100'000);
}

TEST(AdaptiveSourceTest,
     HlsFmp4OfAMultivariantPlaylistDropsAnEmptyEditThatEveryTrackShares) {
  ExpectEditedVideoKeepsItsDelay(manifest::PresentationType::kDynamic,
                                 std::nullopt, 100'000);
}

TEST(AdaptiveSourceTest,
     HlsFmp4OfAMultivariantPlaylistKeepsTheInitialEmptyEditOfItsOwnTrack) {
  ExpectEditedVideoKeepsItsDelay(manifest::PresentationType::kDynamic);
}

std::shared_ptr<const manifest::Presentation>
MakeDiscontinuousHlsAudioVideoPresentation() {
  const std::shared_ptr<const manifest::Presentation> video_presentation =
      manifest::JoinHlsMediaPeriods(MakeDiscontinuousHlsPresentation({0, 1}));
  manifest::ExplicitSegmentIndexParameters parameters;
  parameters.first_sequence_number = 0;
  for (int position = 0; position < 2; ++position) {
    manifest::Segment segment;
    segment.sequence_number = position;
    segment.start =
        penumbra::MediaTime::FromSeconds(std::int64_t{position} * 2);
    segment.duration = penumbra::TimeDelta::FromSeconds(2);
    segment.uri =
        "https://cdn.example/audio" + std::to_string(position) + ".aac";
    segment.discontinuity_sequence = position;
    parameters.segments.push_back(std::move(segment));
  }
  auto index = manifest::ExplicitSegmentIndex::Create(std::move(parameters));
  EXPECT_TRUE(index.ok());
  manifest::Track track = *MakeAudioTrack("packed");
  track.segments = manifest::SegmentIndexProvider::Resolved(*index);
  manifest::SwitchingSet set;
  set.id = manifest::SwitchingSetId("audio");
  set.type = penumbra::StreamType::kAudio;
  set.tracks.push_back(manifest::Freeze(std::move(track)));
  manifest::Presentation presentation = *video_presentation;
  manifest::Period period = *presentation.periods.front();
  period.switching_sets.push_back(manifest::Freeze(std::move(set)));
  presentation.periods.clear();
  presentation.periods.push_back(manifest::Freeze(std::move(period)));
  return std::make_shared<const manifest::Presentation>(
      std::move(presentation));
}

std::int64_t SampleMicroseconds(const penumbra::EncodedSample& sample) {
  const penumbra::Timestamp& stamp =
      sample.dts.is_known() ? sample.dts : sample.pts;
  const auto time = penumbra::ToMediaTime(stamp, penumbra::Rounding::kNearest);
  return time.has_value() ? time->InMicroseconds() : -1;
}

TEST(AdaptiveSourceTest,
     PackedAudioKeepsItsOffsetFromVideoAcrossADiscontinuity) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  config.presentation = MakeDiscontinuousHlsAudioVideoPresentation();
  auto transport = std::make_shared<SegmentBodyTransport>();
  transport->bodies["https://cdn.example/part0.ts"] =
      ReadFixture("h264_aac.ts");
  transport->bodies["https://cdn.example/part1.ts"] =
      ReadFixture("h264_aac_rebased.ts");
  transport->bodies["https://cdn.example/audio0.aac"] =
      PackedAdtsSegment(126000 + 1800, 4);
  transport->bodies["https://cdn.example/audio1.aac"] =
      PackedAdtsSegment(324118800 + 5400, 4);
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  for (int round = 0; round < 4; ++round) {
    transport->Pump();
    environment.RunUntilIdle();
  }
  ASSERT_TRUE(sink->opened);
  ASSERT_EQ(sink->description.streams.size(), 2U);
  for (int round = 0; round < 8; ++round) {
    transport->Pump();
    environment.RunUntilIdle();
    for (const uint32_t track : {1U, 2U}) {
      runner->PostTask([&source, track] {
        source->RequestSamples(1, track, std::numeric_limits<size_t>::max());
      });
      environment.RunUntilIdle();
    }
  }
  std::vector<std::int64_t> video;
  std::vector<std::int64_t> audio;
  for (const penumbra::EncodedSample& sample : sink->samples) {
    (sample.track_id == 1 ? video : audio)
        .push_back(SampleMicroseconds(sample));
  }
  ASSERT_EQ(video.size(), 100U);
  ASSERT_EQ(audio.size(), 8U);
  EXPECT_NEAR(audio[0] - video[0], 20000, 100);
  EXPECT_NEAR(audio[4] - video[50], 60000, 100);
  EXPECT_FALSE(sink->error.has_value());
  runner->PostTask([&source] { source->Close(); });
  environment.RunUntilIdle();
}

struct HlsSeekFixture {
  base::TestTaskEnvironment environment;
  std::shared_ptr<SegmentBodyTransport> transport =
      std::make_shared<SegmentBodyTransport>();
  std::shared_ptr<base::SequencedTaskRunner> runner;
  std::unique_ptr<AdaptiveSource> source;
  std::shared_ptr<RecordingSink> sink = std::make_shared<RecordingSink>();
  std::shared_ptr<EvidenceCollector> evidence;

  void Start(const std::vector<std::int64_t>& sequences,
             const std::vector<std::string>& fixtures) {
    AdaptiveSourceConfig config = MakeConfig(environment);
    config.evidence = evidence;
    config.presentation = MakeDiscontinuousHlsPresentation(sequences);
    for (size_t position = 0; position < fixtures.size(); ++position) {
      transport->bodies["https://cdn.example/part" + std::to_string(position) +
                        ".ts"] = ReadFixture(fixtures[position]);
    }
    config.transport = transport;
    runner = config.runner;
    auto created = AdaptiveSource::Create(std::move(config));
    ASSERT_TRUE(created.ok()) << created.status();
    source = std::move(*created);
    runner->PostTask([this] { source->Open(sink); });
    environment.RunUntilIdle();
    Settle();
    ASSERT_TRUE(sink->opened);
  }

  void Settle() {
    for (int round = 0; round < 4; ++round) {
      transport->Pump();
      environment.RunUntilIdle();
    }
  }

  void Request(penumbra::SeekTicket ticket) {
    for (int round = 0; round < 8; ++round) {
      runner->PostTask([this, ticket] {
        source->RequestSamples(ticket, 1, std::numeric_limits<size_t>::max());
      });
      environment.RunUntilIdle();
      Settle();
    }
  }

  void RequestTrack(penumbra::SeekTicket ticket, uint32_t track_id) {
    for (int round = 0; round < 8; ++round) {
      runner->PostTask([this, ticket, track_id] {
        source->RequestSamples(ticket, track_id,
                               std::numeric_limits<size_t>::max());
      });
      environment.RunUntilIdle();
      Settle();
    }
  }

  void SeekTo(penumbra::SeekTicket ticket, std::int64_t seconds) {
    sink->samples.clear();
    sink->sample_tickets.clear();
    sink->sample_track_ids.clear();
    runner->PostTask([this, ticket, seconds] {
      source->Seek(ticket, penumbra::MediaTime::FromSeconds(seconds));
    });
    environment.RunUntilIdle();
    Settle();
    Request(ticket);
  }

  std::int64_t FirstDtsMs() const {
    const penumbra::EncodedSample& sample = sink->samples.front();
    const penumbra::Timestamp& stamp =
        sample.dts.is_known() ? sample.dts : sample.pts;
    const auto time =
        penumbra::ToMediaTime(stamp, penumbra::Rounding::kNearest);
    return time.has_value() ? time->InMicroseconds() / 1000 : -1;
  }

  void Close() {
    runner->PostTask([this] { source->Close(); });
    environment.RunUntilIdle();
  }
};

TEST(AdaptiveSourceTest, HlsTransportStreamDeliversSamplesAfterASeek) {
  HlsSeekFixture fixture;
  fixture.Start({0, 1}, {"h264_aac.ts", "h264_aac_rebased.ts"});
  fixture.Request(1);
  ASSERT_EQ(fixture.sink->samples.size(), 100U);
  EXPECT_EQ(fixture.FirstDtsMs(), 0);

  fixture.SeekTo(2, 2);
  ASSERT_FALSE(fixture.sink->error.has_value());
  ASSERT_EQ(fixture.sink->samples.size(), 50U);
  EXPECT_EQ(fixture.FirstDtsMs(), 2000);
  EXPECT_TRUE(std::ranges::all_of(fixture.sink->sample_tickets,
                                  [](auto ticket) { return ticket == 2; }));

  fixture.SeekTo(3, 0);
  ASSERT_FALSE(fixture.sink->error.has_value());
  ASSERT_EQ(fixture.sink->samples.size(), 100U);
  EXPECT_EQ(fixture.FirstDtsMs(), 0);
  EXPECT_TRUE(fixture.sink->samples.front().discontinuity);
  fixture.Close();
}

std::vector<penumbra::EncodedSample> VideoSamples(const RecordingSink& sink);

TEST(AdaptiveSourceTest,
     RenditionEvidenceStartsAgainForTheFirstSampleAfterASeek) {
  HlsSeekFixture fixture;
  fixture.evidence = std::make_shared<EvidenceCollector>();
  fixture.Start({0, 1}, {"h264_aac.ts", "h264_aac_rebased.ts"});
  EXPECT_EQ(fixture.evidence->Count(), 0U);

  fixture.Request(1);
  std::vector<penumbra::EvidenceRecord> records =
      fixture.evidence->Renditions();
  ASSERT_EQ(records.size(), 1U);
  EXPECT_EQ(records.back().ticket, 1U);
  EXPECT_EQ(records.back().track_id, 1U);
  EXPECT_EQ(records.back().count, 0);
  EXPECT_EQ(records.back().media_time_us,
            SamplePtsUs(VideoSamples(*fixture.sink).front()));

  fixture.SeekTo(2, 2);
  records = fixture.evidence->Renditions();
  ASSERT_EQ(records.size(), 2U);
  EXPECT_EQ(records.back().ticket, 2U);
  EXPECT_EQ(records.back().track_id, 1U);
  EXPECT_EQ(records.back().media_time_us,
            SamplePtsUs(VideoSamples(*fixture.sink).front()));

  fixture.SeekTo(3, 0);
  records = fixture.evidence->Renditions();
  ASSERT_EQ(records.size(), 3U);
  EXPECT_EQ(records.back().ticket, 3U);
  EXPECT_EQ(records.back().media_time_us,
            SamplePtsUs(VideoSamples(*fixture.sink).front()));
  EXPECT_EQ(fixture.evidence->Count(), 3U);
  fixture.Close();
}

TEST(AdaptiveSourceTest, RenditionProvenanceCarriesTheDiscontinuityAsAPeriod) {
  HlsSeekFixture fixture;
  fixture.sink->wants_provenance = true;
  fixture.Start({0, 1}, {"h264_aac.ts", "h264_aac_rebased.ts"});
  fixture.Request(1);
  const std::vector<std::int64_t>& periods = fixture.sink->periods;
  ASSERT_FALSE(periods.empty());
  EXPECT_EQ(periods.front(), 0);
  EXPECT_EQ(periods.back(), 1);
  EXPECT_TRUE(std::ranges::is_sorted(periods));
  fixture.Close();
}

std::vector<penumbra::EncodedSample> VideoSamples(const RecordingSink& sink) {
  std::vector<penumbra::EncodedSample> video;
  for (size_t index = 0; index < sink.samples.size(); ++index) {
    if (sink.sample_track_ids.at(index) == 1) {
      video.push_back(sink.samples.at(index));
    }
  }
  return video;
}

TEST(AdaptiveSourceTest, HlsSeekIntoAMidGopSegmentStartsDecodingAtAKeyFrame) {
  HlsSeekFixture fixture;
  fixture.Start({0, 0}, {"h264_aac.ts", "ts_mid_gop_320x180.ts"});
  fixture.SeekTo(2, 2);
  ASSERT_FALSE(fixture.sink->error.has_value());
  const std::vector<penumbra::EncodedSample> video =
      VideoSamples(*fixture.sink);
  ASSERT_EQ(video.size(), 50U);
  EXPECT_TRUE(video.front().key_frame);
  EXPECT_TRUE(video.front().discontinuity);
  EXPECT_EQ(std::ranges::count_if(video,
                                  [](const penumbra::EncodedSample& sample) {
                                    return sample.discontinuity;
                                  }),
            1);
  fixture.Close();
}

TEST(AdaptiveSourceTest, HlsSeekIntoAKeyFrameSegmentDropsNothing) {
  HlsSeekFixture fixture;
  fixture.Start({0, 0}, {"h264_aac.ts", "h264_aac.ts"});
  fixture.SeekTo(2, 2);
  const std::vector<penumbra::EncodedSample> video =
      VideoSamples(*fixture.sink);
  ASSERT_EQ(video.size(), 50U);
  EXPECT_TRUE(video.front().key_frame);
  EXPECT_TRUE(video.front().discontinuity);
  fixture.Close();
}

TEST(AdaptiveSourceTest, HlsDiscontinuityIntoAMidGopSegmentWaitsForAKeyFrame) {
  HlsSeekFixture fixture;
  fixture.Start({0, 1}, {"h264_aac.ts", "ts_mid_gop_320x180.ts"});
  fixture.Request(1);
  ASSERT_FALSE(fixture.sink->error.has_value());
  const std::vector<penumbra::EncodedSample> video =
      VideoSamples(*fixture.sink);
  ASSERT_EQ(video.size(), 100U);
  EXPECT_TRUE(video.at(50).key_frame);
  EXPECT_TRUE(video.at(50).discontinuity);
  EXPECT_NE(video.at(50).config_change, nullptr);
  const std::optional<penumbra::MediaTime> key_time =
      penumbra::ToMediaTime(video.at(50).pts, penumbra::Rounding::kNearest);
  ASSERT_TRUE(key_time.has_value());
  EXPECT_EQ(key_time->InMicroseconds(), 3000000);
  fixture.Close();
}

TEST(AdaptiveSourceTest, HlsPlaysAMidGopSegmentOfTheSameSequenceUntouched) {
  HlsSeekFixture fixture;
  fixture.Start({0, 0}, {"h264_aac.ts", "ts_mid_gop_320x180.ts"});
  fixture.Request(1);
  ASSERT_FALSE(fixture.sink->error.has_value());
  EXPECT_EQ(VideoSamples(*fixture.sink).size(), 125U);
  fixture.Close();
}

TEST(AdaptiveSourceTest, HlsTransportStreamSeekKeepsTheOpenedDescription) {
  HlsSeekFixture fixture;
  fixture.Start({0, 0}, {"h264_aac.ts", "h264_aac.ts"});
  const size_t streams = fixture.sink->description.streams.size();
  ASSERT_EQ(streams, 2U);
  fixture.SeekTo(2, 2);
  ASSERT_FALSE(fixture.sink->samples.empty());
  EXPECT_EQ(fixture.sink->description.streams.size(), streams);
  EXPECT_EQ(fixture.sink->description.streams.front().info.type(),
            penumbra::StreamType::kVideo);
  EXPECT_EQ(fixture.sink->description.streams.back().info.type(),
            penumbra::StreamType::kAudio);
  fixture.Close();
}

TEST(AdaptiveSourceTest, HlsTransportStreamDeliversItsMuxedAudioAndEndsIt) {
  HlsSeekFixture fixture;
  fixture.Start({0, 0}, {"h264_aac.ts", "h264_aac.ts"});
  fixture.Request(1);
  fixture.RequestTrack(1, 2);
  const auto audio_samples =
      std::ranges::count(fixture.sink->sample_track_ids, 2U);
  const auto video_samples =
      std::ranges::count(fixture.sink->sample_track_ids, 1U);
  EXPECT_GT(audio_samples, 0);
  EXPECT_GT(video_samples, 0);
  EXPECT_GT(std::ranges::count(fixture.sink->ended_tracks, 1U), 0);
  EXPECT_GT(std::ranges::count(fixture.sink->ended_tracks, 2U), 0);
  EXPECT_FALSE(fixture.sink->error.has_value());
  fixture.Close();
}

TEST(AdaptiveSourceTest, HlsTransportStreamDeliversMuxedAudioAfterASeek) {
  HlsSeekFixture fixture;
  fixture.Start({0, 0}, {"h264_aac.ts", "h264_aac.ts"});
  fixture.Request(1);
  fixture.RequestTrack(1, 2);
  fixture.SeekTo(2, 2);
  fixture.RequestTrack(2, 2);
  EXPECT_GT(std::ranges::count(fixture.sink->sample_track_ids, 2U), 0);
  EXPECT_GT(std::ranges::count(fixture.sink->ended_tickets, 2U), 0);
  EXPECT_FALSE(fixture.sink->error.has_value());
  fixture.Close();
}

TEST(AdaptiveSourceTest, DashPresentationsHaveNoProgramDates) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  EXPECT_FALSE(source->TimelineStartDate());
  EXPECT_FALSE(source->DateAt(penumbra::MediaTime::Zero()));
  runner->PostTask([&source] { source->Close(); });
  environment.RunUntilIdle();
}

TEST(AdaptiveSourceTest, AutomaticHlsRenditionPreservesSelectedAudio) {
  struct Case {
    bool audio;
    bool muxed_candidate;
    bool alternative_allowed;
    bool current_allowed;
    bool unrestricted_alternative;
    bool preferred_allowed;
    const char* expected;
  };
  for (const Case& test : {Case{.audio = true,
                                .muxed_candidate = false,
                                .alternative_allowed = true,
                                .current_allowed = true,
                                .unrestricted_alternative = false,
                                .preferred_allowed = false,
                                .expected = "alternative"},
                           Case{.audio = true,
                                .muxed_candidate = true,
                                .alternative_allowed = true,
                                .current_allowed = true,
                                .unrestricted_alternative = false,
                                .preferred_allowed = false,
                                .expected = "alternative"},
                           Case{.audio = true,
                                .muxed_candidate = false,
                                .alternative_allowed = true,
                                .current_allowed = true,
                                .unrestricted_alternative = true,
                                .preferred_allowed = false,
                                .expected = "alternative"},
                           Case{.audio = true,
                                .muxed_candidate = false,
                                .alternative_allowed = false,
                                .current_allowed = true,
                                .unrestricted_alternative = false,
                                .preferred_allowed = false,
                                .expected = "current"},
                           Case{.audio = true,
                                .muxed_candidate = false,
                                .alternative_allowed = true,
                                .current_allowed = false,
                                .unrestricted_alternative = false,
                                .preferred_allowed = false,
                                .expected = "alternative"},
                           Case{.audio = true,
                                .muxed_candidate = false,
                                .alternative_allowed = true,
                                .current_allowed = false,
                                .unrestricted_alternative = false,
                                .preferred_allowed = true,
                                .expected = "preferred"},
                           Case{.audio = true,
                                .muxed_candidate = false,
                                .alternative_allowed = false,
                                .current_allowed = false,
                                .unrestricted_alternative = false,
                                .preferred_allowed = false,
                                .expected = "current"},
                           Case{.audio = false,
                                .muxed_candidate = false,
                                .alternative_allowed = true,
                                .current_allowed = true,
                                .unrestricted_alternative = false,
                                .preferred_allowed = false,
                                .expected = "preferred"}}) {
    SCOPED_TRACE(test.expected);
    SCOPED_TRACE(test.muxed_candidate);
    SCOPED_TRACE(test.current_allowed);
    SCOPED_TRACE(test.unrestricted_alternative);
    SCOPED_TRACE(test.preferred_allowed);
    base::TestTaskEnvironment environment;
    AdaptiveSourceConfig config = MakeConfig(environment);
    manifest::Presentation presentation = *config.presentation;
    presentation.protocol = manifest::Protocol::kHls;
    presentation.hls = manifest::HlsPresentationExtension{};
    if (test.muxed_candidate) {
      manifest::HlsRendition muxed;
      muxed.type = manifest::RenditionType::kAudio;
      muxed.group_id = "muxed";
      presentation.hls->renditions.push_back(std::move(muxed));
    }
    manifest::Period period = *presentation.periods.front();
    manifest::SwitchingSet video = *period.switching_sets.front();
    manifest::Track current = *MakeVideoTrack("m4s", 1, "current");
    current.bandwidth_bps = 100'000'000'000;
    current.allowed_audio.emplace_back(test.current_allowed ? "selected"
                                                            : "other");
    manifest::Track preferred = *MakeVideoTrack("m4s", 1, "preferred");
    preferred.bandwidth_bps = 10'000'000'000;
    preferred.allowed_audio.emplace_back(test.preferred_allowed ? "selected"
                                                                : "other");
    if (test.muxed_candidate) {
      manifest::HlsTrackExtension extension;
      extension.audio_group = "muxed";
      preferred.extension = std::move(extension);
      preferred.allowed_audio = {manifest::SwitchingSetId("selected")};
    }
    manifest::Track alternative = *MakeVideoTrack("m4s", 1, "alternative");
    alternative.bandwidth_bps = 20'000'000'000;
    if (!test.unrestricted_alternative) {
      alternative.allowed_audio.emplace_back(
          test.alternative_allowed ? "selected" : "other");
    }
    video.tracks = {manifest::Freeze(std::move(current)),
                    manifest::Freeze(std::move(preferred)),
                    manifest::Freeze(std::move(alternative))};
    period.switching_sets.front() = manifest::Freeze(std::move(video));
    if (test.audio) {
      manifest::SwitchingSet audio;
      audio.id = manifest::SwitchingSetId("selected");
      audio.type = penumbra::StreamType::kAudio;
      audio.tracks.push_back(MakeAudioTrack("audio"));
      period.switching_sets.push_back(manifest::Freeze(std::move(audio)));
      config.initial_audio_track = manifest::TrackId("audio");
    }
    presentation.periods.front() = manifest::Freeze(std::move(period));
    config.presentation =
        std::make_shared<const manifest::Presentation>(std::move(presentation));

    auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
    const auto fixture = ReadFixture("fragmented_sidx.mp4");
    ASSERT_FALSE(fixture.empty());
    penumbra::test::HttpScript script;
    script.response_start = absl::Milliseconds(1);
    script.completion = absl::Seconds(1);
    penumbra::HttpChunk chunk;
    chunk.data = penumbra::SharedBytes::Adopt(fixture);
    chunk.arrival_time = script.completion;
    script.chunks.push_back(std::move(chunk));
    ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
    config.transport = transport;
    auto runner = config.runner;
    auto created = AdaptiveSource::Create(std::move(config));
    ASSERT_TRUE(created.ok()) << created.status();
    auto source = std::move(*created);
    auto sink = std::make_shared<RecordingSink>();
    sink->position = penumbra::MediaTime::Zero();
    sink->on_open = [&] { source->RequestSamples(1, 1, 1); };
    runner->PostTask([&] { source->Open(sink); });
    environment.RunUntilIdle();
    transport->Pump();
    environment.RunUntilIdle();

    ASSERT_TRUE(sink->opened);
    EXPECT_FALSE(sink->error.has_value());
    EXPECT_EQ(source->SelectedVideoTrackId(), test.expected);
    EXPECT_EQ(source->SelectedAudioTrackId(), test.audio ? "audio" : "");
  }
}

AdaptiveSourceConfig MakeLadderConfig(
    base::TestTaskEnvironment& environment,
    const std::vector<std::pair<std::string, std::int64_t>>& ladder) {
  AdaptiveSourceConfig config = MakeConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  manifest::Period period = *presentation.periods.front();
  manifest::SwitchingSet video = *period.switching_sets.front();
  video.tracks.clear();
  for (const auto& [id, bandwidth] : ladder) {
    manifest::Track track = *MakeTrackAt(id, penumbra::StreamType::kVideo, 0,
                                         "https://cdn.example/" + id + ".m4s");
    track.bandwidth_bps = bandwidth;
    video.tracks.push_back(manifest::Freeze(std::move(track)));
  }
  period.switching_sets.front() = manifest::Freeze(std::move(video));
  presentation.periods.front() = manifest::Freeze(std::move(period));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  return config;
}

settings::Snapshot StartupSnapshot(std::int64_t default_bandwidth_bps,
                                   bool abr_enabled) {
  settings::Store store(settings::GetRegistry(), settings::Platform::kLinux);
  EXPECT_TRUE(store
                  .Set(settings::Layer::kIntegrator,
                       settings::kAbrDefaultBandwidthBps, default_bandwidth_bps)
                  .ok());
  EXPECT_TRUE(
      store
          .Set(settings::Layer::kIntegrator, settings::kAbrEnabled, abr_enabled)
          .ok());
  return store.TakeSnapshot();
}

class StartupLimitsSink final : public RecordingSink {
 public:
  explicit StartupLimitsSink(std::optional<AdaptationLimits> limits)
      : limits_(limits) {}

  [[nodiscard]] std::optional<AdaptationLimits> StartupAdaptationLimits()
      override {
    ++startup_pulls;
    return limits_;
  }

  int startup_pulls = 0;

 private:
  std::optional<AdaptationLimits> limits_;
};

void SetLadderHeights(AdaptiveSourceConfig& config,
                      const std::map<std::string, std::int32_t>& heights) {
  manifest::Presentation presentation = *config.presentation;
  manifest::Period period = *presentation.periods.front();
  manifest::SwitchingSet video = *period.switching_sets.front();
  for (auto& track : video.tracks) {
    manifest::Track edited = *track;
    const std::int32_t height = heights.at(edited.id.Value());
    edited.format =
        manifest::VideoTrackFormat{.width = height * 16 / 9,
                                   .height = height,
                                   .frame_rate = std::nullopt,
                                   .bit_depth = 0,
                                   .range = manifest::VideoRange::kUnspecified,
                                   .color = {},
                                   .dolby_vision = std::nullopt};
    track = manifest::Freeze(std::move(edited));
  }
  period.switching_sets.front() = manifest::Freeze(std::move(video));
  presentation.periods.front() = manifest::Freeze(std::move(period));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
}

const std::map<std::string, std::int32_t> kLadderHeights = {{"r8000", 1080},
                                                            {"r5000", 720},
                                                            {"r1500", 540},
                                                            {"r600", 360},
                                                            {"r300", 240}};

std::string FirstVideoRenditionOf(
    const std::vector<std::pair<std::string, std::int64_t>>& ladder,
    const std::optional<settings::Snapshot>& snapshot,
    const std::shared_ptr<abr::BandwidthEstimator>& estimator = nullptr,
    const std::optional<AdaptationLimits>& limits = std::nullopt) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeLadderConfig(environment, ladder);
  if (limits.has_value()) {
    SetLadderHeights(config, kLadderHeights);
  }
  config.settings = snapshot;
  config.bandwidth_estimator = estimator;
  const auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  config.transport = transport;
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  EXPECT_TRUE(created.ok()) << created.status();
  if (!created.ok()) {
    return {};
  }
  auto source = std::move(*created);
  const auto sink = std::make_shared<StartupLimitsSink>(limits);
  runner->PostTask([&] { source->Open(sink); });
  environment.RunUntilIdle();
  if (limits.has_value()) {
    EXPECT_EQ(sink->startup_pulls, 1);
  }
  const std::string selected = source->SelectedVideoTrackId();
  EXPECT_FALSE(transport->Requests().empty());
  if (!transport->Requests().empty()) {
    EXPECT_EQ(transport->Requests().front().url,
              "https://cdn.example/" + selected + ".m4s");
  }
  return selected;
}

const std::vector<std::pair<std::string, std::int64_t>> kHighestFirstLadder = {
    {"r8000", 8'000'000},
    {"r5000", 5'000'000},
    {"r1500", 1'500'000},
    {"r600", 600'000},
    {"r300", 300'000}};

TEST(AdaptiveSourceStartupTest, DefaultEstimateStartsAtTheHighestRungItFits) {
  EXPECT_EQ(FirstVideoRenditionOf(kHighestFirstLadder, std::nullopt), "r600");
  EXPECT_EQ(FirstVideoRenditionOf(kHighestFirstLadder,
                                  StartupSnapshot(1'000'000, true)),
            "r600");
}

TEST(AdaptiveSourceStartupTest, ConfiguredDefaultBandwidthMovesTheStartRung) {
  EXPECT_EQ(FirstVideoRenditionOf(kHighestFirstLadder,
                                  StartupSnapshot(10'000'000, true)),
            "r5000");
  EXPECT_EQ(FirstVideoRenditionOf(kHighestFirstLadder,
                                  StartupSnapshot(100'000, true)),
            "r300");
}

AdaptationLimits SmallDisplayLimits(bool cap_to_display) {
  return {
      .automatic = true,
      .cap_to_display = cap_to_display,
      .output = {
          .display_width = 640, .display_height = 360, .overload_height = 0}};
}

TEST(AdaptiveSourceStartupTest, DisplayCapBoundsTheFirstRendition) {
  const auto ten_megabits = StartupSnapshot(10'000'000, true);
  EXPECT_EQ(FirstVideoRenditionOf(kHighestFirstLadder, ten_megabits, nullptr,
                                  SmallDisplayLimits(true)),
            "r600");
  EXPECT_EQ(FirstVideoRenditionOf(kHighestFirstLadder, ten_megabits, nullptr,
                                  SmallDisplayLimits(false)),
            "r5000");
  EXPECT_EQ(FirstVideoRenditionOf(kHighestFirstLadder, ten_megabits, nullptr,
                                  AdaptationLimits{}),
            "r5000");
}

TEST(AdaptiveSourceStartupTest, DisplayCapAppliesWhateverTheManifestOrder) {
  const std::vector<std::pair<std::string, std::int64_t>> lowest_first(
      kHighestFirstLadder.rbegin(), kHighestFirstLadder.rend());
  EXPECT_EQ(
      FirstVideoRenditionOf(lowest_first, StartupSnapshot(10'000'000, true),
                            nullptr, SmallDisplayLimits(true)),
      "r600");
}

TEST(AdaptiveSourceStartupTest, OverloadHeightBoundsTheFirstRendition) {
  AdaptationLimits limits;
  limits.output.overload_height = 720;
  EXPECT_EQ(
      FirstVideoRenditionOf(kHighestFirstLadder,
                            StartupSnapshot(10'000'000, true), nullptr, limits),
      "r1500");
}

TEST(AdaptiveSourceStartupTest, MemoryCapBoundsTheFirstRendition) {
  AdaptationLimits limits;
  limits.memory_max_height = 540;
  EXPECT_EQ(
      FirstVideoRenditionOf(kHighestFirstLadder,
                            StartupSnapshot(10'000'000, true), nullptr, limits),
      "r1500");
}

TEST(AdaptiveSourceStartupTest, TheLowerOfTheMemoryAndDisplayCapsApplies) {
  AdaptationLimits limits = SmallDisplayLimits(true);
  limits.memory_max_height = 720;
  EXPECT_EQ(
      FirstVideoRenditionOf(kHighestFirstLadder,
                            StartupSnapshot(10'000'000, true), nullptr, limits),
      "r600");
  limits.memory_max_height = 240;
  EXPECT_EQ(
      FirstVideoRenditionOf(kHighestFirstLadder,
                            StartupSnapshot(10'000'000, true), nullptr, limits),
      "r300");
}

TEST(AdaptiveSourceStartupTest, ManifestOrderDoesNotChangeTheStartRung) {
  const std::vector<std::pair<std::string, std::int64_t>> lowest_first(
      kHighestFirstLadder.rbegin(), kHighestFirstLadder.rend());
  EXPECT_EQ(FirstVideoRenditionOf(lowest_first, std::nullopt), "r600");
  const std::vector<std::pair<std::string, std::int64_t>> shuffled = {
      kHighestFirstLadder[2], kHighestFirstLadder[4], kHighestFirstLadder[0],
      kHighestFirstLadder[3], kHighestFirstLadder[1]};
  EXPECT_EQ(FirstVideoRenditionOf(shuffled, std::nullopt), "r600");
}

TEST(AdaptiveSourceStartupTest, DisabledAbrKeepsTheManifestChoice) {
  EXPECT_EQ(FirstVideoRenditionOf(kHighestFirstLadder,
                                  StartupSnapshot(1'000'000, false)),
            "r8000");
}

TEST(AdaptiveSourceStartupTest, SingleRenditionIsKept) {
  EXPECT_EQ(FirstVideoRenditionOf({{"only", 8'000'000}}, std::nullopt), "only");
}

TEST(AdaptiveSourceStartupTest, SharedEstimatorStartsFromItsMeasurement) {
  abr::BandwidthEstimatorConfig fast;
  fast.default_bandwidth_bps = 1'000'000;
  fast.min_sample_bytes = 1;
  const std::shared_ptr<abr::BandwidthEstimator> estimator =
      abr::CreateBandwidthEstimator(fast);
  estimator->AddChunkSample(300'000, absl::Milliseconds(10), absl::Seconds(1));
  ASSERT_TRUE(estimator->GetEstimate().has_samples);
  EXPECT_EQ(FirstVideoRenditionOf(kHighestFirstLadder,
                                  StartupSnapshot(1'000'000, true), estimator),
            "r1500");
}

TEST(AdaptiveSourceStartupTest, DashUsesTheLadderInTheInitialPeriod) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeTwoPeriodVideoConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  manifest::Period period = *presentation.periods.back();
  manifest::SwitchingSet video = *period.switching_sets.front();
  manifest::Track lower = *MakeTrackAt("lower", penumbra::StreamType::kVideo, 4,
                                       "https://cdn.example/lower.m4s");
  lower.bandwidth_bps = 600'000;
  video.tracks.push_back(manifest::Freeze(std::move(lower)));
  period.switching_sets.front() = manifest::Freeze(std::move(video));
  presentation.periods.back() = manifest::Freeze(std::move(period));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  config.initial_position = penumbra::MediaTime::FromSeconds(4);
  const auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  config.transport = transport;
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  runner->PostTask([&] { source->Open(std::make_shared<RecordingSink>()); });
  environment.RunUntilIdle();
  ASSERT_FALSE(transport->Requests().empty());
  EXPECT_EQ(transport->Requests().front().url, "https://cdn.example/lower.m4s");
}

TEST(AdaptiveSourceStartupTest, HlsKeepsTheSelectedMuxedAudioGroup) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config =
      MakeLadderConfig(environment, {{"high", 5'000'000}, {"low", 500'000}});
  manifest::Presentation presentation = *config.presentation;
  presentation.protocol = manifest::Protocol::kHls;
  presentation.hls.emplace();
  manifest::HlsRendition muxed;
  muxed.type = manifest::RenditionType::kAudio;
  muxed.group_id = "muxed";
  presentation.hls->renditions.push_back(std::move(muxed));
  manifest::Period period = *presentation.periods.front();
  manifest::SwitchingSet video = *period.switching_sets.front();
  manifest::Track high = *video.tracks.front();
  manifest::HlsTrackExtension high_extension;
  high_extension.audio_group = "muxed";
  high.extension = std::move(high_extension);
  video.tracks.front() = manifest::Freeze(std::move(high));
  manifest::Track low = *video.tracks.back();
  manifest::HlsTrackExtension low_extension;
  low_extension.audio_group = "external";
  low.extension = std::move(low_extension);
  video.tracks.back() = manifest::Freeze(std::move(low));
  period.switching_sets.front() = manifest::Freeze(std::move(video));
  manifest::SwitchingSet audio;
  audio.type = penumbra::StreamType::kAudio;
  audio.id = manifest::SwitchingSetId("external");
  audio.tracks.push_back(MakeAudioTrack("audio"));
  period.switching_sets.push_back(manifest::Freeze(std::move(audio)));
  presentation.periods.front() = manifest::Freeze(std::move(period));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  const auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  config.transport = transport;
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  runner->PostTask([&] { source->Open(std::make_shared<RecordingSink>()); });
  environment.RunUntilIdle();
  ASSERT_FALSE(transport->Requests().empty());
  EXPECT_EQ(transport->Requests().front().url, "https://cdn.example/high.m4s");
  EXPECT_TRUE(source->SelectedAudioTrackId().empty());
}

void CheckMuxedAudioQualitySwitches(bool anonymous) {
  const std::string url = "https://cdn.example/master.m3u8";
  manifest::HlsParserOptions options;
  options.base_uri = url;
  const std::string high_spanish =
      anonymous ? "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"high\",NAME=\"Spanish\","
                  "LANGUAGE=\"es\"\n"
                : "";
  const std::string other_spanish =
      anonymous
          ? "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"low\",NAME=\"Spanish\","
            "LANGUAGE=\"es\"\n"
            "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"described\",NAME=\"Spanish\","
            "LANGUAGE=\"es\"\n"
          : "";
  auto presentation = manifest::ParseHlsPlaylist(
      "#EXTM3U\n" + high_spanish +
          "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"low\",NAME=\"English\","
          "LANGUAGE=\"en\",DEFAULT=YES,AUTOSELECT=YES\n"
          "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"high\",NAME=\"English\","
          "LANGUAGE=\"en\",DEFAULT=NO,AUTOSELECT=NO\n"
          "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"described\",NAME=\"English\","
          "LANGUAGE=\"en\",DEFAULT=YES,AUTOSELECT=YES,CHARACTERISTICS=\"public."
          "accessibility.describes-"
          "video\"\n" +
          other_spanish +
          "#EXT-X-STREAM-INF:BANDWIDTH=400000,CODECS=\"avc1.64001f,mp4a.40.2\","
          "AUDIO=\"low\"\nlow.m3u8\n"
          "#EXT-X-STREAM-INF:BANDWIDTH=2500000,CODECS=\"avc1.64001f,mp4a.40."
          "2\","
          "AUDIO=\"high\"\nhigh.m3u8\n"
          "#EXT-X-STREAM-INF:BANDWIDTH=4000000,CODECS=\"avc1.64001f,mp4a.40."
          "2\","
          "AUDIO=\"described\"\ndescribed.m3u8\n",
      options);
  ASSERT_TRUE(presentation.ok()) << presentation.status();
  const auto audio_id = [anonymous](std::string group) {
    if (anonymous) {
      return manifest::HlsEmbeddedAudioTrackId(group).Value();
    }
    return manifest::HlsRenditionTrackId(
               {.type = manifest::RenditionType::kAudio,
                .group_id = std::move(group),
                .name = "English",
                .language = "en",
                .characteristics = ""})
        .Value();
  };
  for (const bool automatic : {false, true}) {
    SCOPED_TRACE(automatic);
    base::TestTaskEnvironment environment;
    AdaptiveSourceConfig config = MakeConfig(environment);
    config.presentation =
        std::make_shared<const manifest::Presentation>(*presentation);
    config.manifest_url = url;
    config.fetch.link_min_sample_bytes = 1;
    const auto sink = std::make_shared<RecordingSink>();
    const auto policy = std::make_shared<ScriptedAbrPolicy>(sink.get());
    policy->choice = 2;
    config.abr_policy = policy;
    const auto transport = std::make_shared<SegmentBodyTransport>();
    const std::string playlist =
        "#EXTM3U\n#EXT-X-TARGETDURATION:2\n"
        "#EXTINF:2,\nclip.ts\n#EXT-X-ENDLIST\n";
    transport->bodies["https://cdn.example/low.m3u8"] = {playlist.begin(),
                                                         playlist.end()};
    transport->bodies["https://cdn.example/high.m3u8"] = {playlist.begin(),
                                                          playlist.end()};
    transport->bodies["https://cdn.example/clip.ts"] =
        ReadFixture("h264_aac.ts");
    config.transport = transport;
    const auto runner = config.runner;
    auto source = AdaptiveSource::Create(std::move(config));
    ASSERT_TRUE(source.ok()) << source.status();
    if (automatic) {
      sink->on_open = [&] { (*source)->RequestSamples(1, 1, 1); };
    }
    runner->PostTask([&] { (*source)->Open(sink); });
    environment.RunUntilIdle();
    for (int round = 0; round < 8 && !sink->opened; ++round) {
      transport->Pump();
      environment.RunUntilIdle();
    }
    ASSERT_TRUE(sink->opened);
    const auto& initial_audio = sink->description.audio_tracks;
    const auto enabled = std::ranges::find(initial_audio, true,
                                           &umbra::player::AudioTrack::enabled);
    ASSERT_NE(enabled, initial_audio.end());
    EXPECT_EQ(enabled->id, audio_id("low"));
    const auto& video = sink->description.video_tracks;
    const auto high = std::ranges::find(
        video, 2'500'000, &umbra::player::VideoTrack::bitrate_bps);
    ASSERT_NE(high, video.end());
    EXPECT_FALSE(high->selected);
    if (automatic) {
      ASSERT_FALSE(policy->snapshots.empty());
      EXPECT_EQ(policy->snapshots.back().candidates.size(), 2U);
    } else {
      const auto described = std::ranges::find(
          video, 4'000'000, &umbra::player::VideoTrack::bitrate_bps);
      ASSERT_NE(described, video.end());
      runner->PostTask([&] {
        EXPECT_FALSE((*source)->SelectVideoTrack(described->id));
        EXPECT_EQ((*source)->SelectedAudioTrackId(), audio_id("low"));
        EXPECT_TRUE((*source)->SelectVideoTrack(high->id));
      });
      environment.RunUntilIdle();
    }
    EXPECT_EQ((*source)->SelectedVideoTrackId(), high->id);
    EXPECT_EQ((*source)->SelectedAudioTrackId(), audio_id("high"));
    ASSERT_FALSE(sink->track_updates.empty());
    const auto& updated = sink->track_updates.back().audio;
    const auto remapped =
        std::ranges::find(updated, true, &umbra::player::AudioTrack::enabled);
    ASSERT_NE(remapped, updated.end());
    EXPECT_EQ(remapped->id, audio_id("high"));
    EXPECT_EQ(remapped->language, anonymous ? "" : "en");
    EXPECT_EQ(remapped->label, anonymous ? "Embedded audio" : "English");
    if (!automatic) {
      runner->PostTask(
          [&] { EXPECT_TRUE((*source)->ClearVideoTrackSelection()); });
      environment.RunUntilIdle();
      EXPECT_EQ((*source)->SelectedAudioTrackId(), audio_id("low"));
    }
    EXPECT_FALSE(sink->error.has_value());
    runner->PostTask([&] { (*source)->Close(); });
    environment.RunUntilIdle();
  }
}

TEST(AdaptiveSourceTest, ManualAndAutomaticVideoSwitchesRemapMuxedAudio) {
  CheckMuxedAudioQualitySwitches(false);
}

TEST(AdaptiveSourceTest,
     ManualAndAutomaticVideoSwitchesRemapAnonymousMuxedAudio) {
  CheckMuxedAudioQualitySwitches(true);
}

TEST(AdaptiveSourceTest, CmsdHintsCapAutomaticVideoRendition) {
  struct Case {
    const char* name;
    bool enabled;
    bool through_settings;
    const char* header;
    const char* expected;
  };
  for (const Case& test : {Case{.name = "maximum suggested bitrate",
                                .enabled = true,
                                .through_settings = false,
                                .header = "\"edge\";mb=2000",
                                .expected = "mid"},
                           Case{.name = "estimated throughput",
                                .enabled = true,
                                .through_settings = false,
                                .header = "\"edge\";etp=900",
                                .expected = "low"},
                           Case{.name = "lowest value wins",
                                .enabled = true,
                                .through_settings = false,
                                .header = "\"edge\";etp=900;mb=2000",
                                .expected = "low"},
                           Case{.name = "never removes the lowest rendition",
                                .enabled = true,
                                .through_settings = false,
                                .header = "\"edge\";mb=10",
                                .expected = "low"},
                           Case{.name = "invalid hint is ignored",
                                .enabled = true,
                                .through_settings = false,
                                .header = "\"edge\";mb=0",
                                .expected = "high"},
                           Case{.name = "disabled",
                                .enabled = false,
                                .through_settings = false,
                                .header = "\"edge\";mb=2000",
                                .expected = "high"},
                           Case{.name = "settings key",
                                .enabled = false,
                                .through_settings = true,
                                .header = "\"edge\";mb=2000",
                                .expected = "mid"},
                           Case{.name = "absent",
                                .enabled = true,
                                .through_settings = false,
                                .header = "",
                                .expected = "high"}}) {
    SCOPED_TRACE(test.name);
    base::TestTaskEnvironment environment;
    AdaptiveSourceConfig config = MakeConfig(environment);
    config.cmsd_enabled = test.enabled;
    settings::Store store(settings::GetRegistry(), settings::Platform::kLinux);
    if (test.through_settings) {
      ASSERT_TRUE(store
                      .Set(settings::Layer::kIntegrator,
                           settings::kNetworkCmsdEnabled, true)
                      .ok());
      ASSERT_TRUE(store
                      .Set(settings::Layer::kIntegrator,
                           settings::kAbrDefaultBandwidthBps, 1'000'000'000)
                      .ok());
      config.settings = store.TakeSnapshot();
    }
    manifest::Presentation presentation = *config.presentation;
    manifest::Period period = *presentation.periods.front();
    manifest::SwitchingSet video = *period.switching_sets.front();
    manifest::Track high = *MakeVideoTrack("m4s", 1, "high");
    high.bandwidth_bps = 8'000'000;
    manifest::Track mid = *MakeVideoTrack("m4s", 1, "mid");
    mid.bandwidth_bps = 1'500'000;
    manifest::Track low = *MakeVideoTrack("m4s", 1, "low");
    low.bandwidth_bps = 500'000;
    video.tracks = {manifest::Freeze(std::move(high)),
                    manifest::Freeze(std::move(mid)),
                    manifest::Freeze(std::move(low))};
    period.switching_sets.front() = manifest::Freeze(std::move(video));
    presentation.periods.front() = manifest::Freeze(std::move(period));
    config.presentation =
        std::make_shared<const manifest::Presentation>(std::move(presentation));

    auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
    const auto fixture = ReadFixture("fragmented_sidx.mp4");
    ASSERT_FALSE(fixture.empty());
    penumbra::test::HttpScript script;
    script.response_start = absl::Milliseconds(1);
    script.completion = absl::Milliseconds(11);
    if (*test.header != '\0') {
      script.headers.push_back({.name = "CMSD-Dynamic", .value = test.header});
    }
    penumbra::HttpChunk chunk;
    chunk.data = penumbra::SharedBytes::Adopt(fixture);
    chunk.arrival_time = script.completion;
    script.chunks.push_back(std::move(chunk));
    ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
    config.transport = transport;
    auto runner = config.runner;
    StartOnTheFirstRendition(config);
    auto created = AdaptiveSource::Create(std::move(config));
    ASSERT_TRUE(created.ok()) << created.status();
    auto source = std::move(*created);
    auto sink = std::make_shared<RecordingSink>();
    sink->position = penumbra::MediaTime::Zero();
    sink->on_open = [&] { source->RequestSamples(1, 1, 1); };
    runner->PostTask([&] { source->Open(sink); });
    environment.RunUntilIdle();
    transport->Pump();
    environment.RunUntilIdle();

    ASSERT_TRUE(sink->opened);
    EXPECT_FALSE(sink->error.has_value());
    EXPECT_EQ(source->SelectedVideoTrackId(), test.expected);
  }
}

penumbra::test::HttpScript TimedFixtureScript(
    const std::vector<uint8_t>& fixture, const std::vector<size_t>& offsets,
    const std::vector<uint64_t>& decode_times, uint64_t sequence) {
  std::vector<uint8_t> bytes = fixture;
  for (size_t i = 0; i < offsets.size(); ++i) {
    const uint64_t timescale = i % 2 == 0 ? 12800 : 44100;
    uint64_t value = decode_times[i] + (sequence * 2 * timescale);
    for (size_t byte = 0; byte < 8; ++byte) {
      bytes[offsets[i] + 15 - byte] = static_cast<uint8_t>(value & 0xff);
      value >>= 8;
    }
  }
  penumbra::test::HttpScript script;
  script.response_start = absl::Milliseconds(1);
  script.completion = absl::Milliseconds(451);
  penumbra::HttpChunk chunk;
  chunk.data = penumbra::SharedBytes::Adopt(std::move(bytes));
  chunk.arrival_time = script.completion;
  script.chunks.push_back(std::move(chunk));
  return script;
}

TEST(AdaptiveSourceTest, AutomaticRenditionTracksTheAdvancingPlayhead) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  manifest::ExplicitSegmentIndexParameters parameters;
  for (int64_t sequence = 0; sequence < 12; ++sequence) {
    manifest::Segment segment;
    segment.sequence_number = sequence;
    segment.start = penumbra::MediaTime::FromSeconds(sequence * 2);
    segment.duration = penumbra::TimeDelta::FromSeconds(2);
    segment.uri =
        "https://cdn.example/segment" + std::to_string(sequence) + ".m4s";
    parameters.segments.push_back(std::move(segment));
  }
  auto index = manifest::ExplicitSegmentIndex::Create(std::move(parameters));
  ASSERT_TRUE(index.ok()) << index.status();
  manifest::Presentation presentation = *config.presentation;
  presentation.duration = penumbra::TimeDelta::FromSeconds(24);
  manifest::Period period = *presentation.periods.front();
  period.duration = presentation.duration;
  manifest::SwitchingSet set = *period.switching_sets.front();
  manifest::Track high = *MakeVideoTrack("m4s", 1, "high");
  manifest::Track low = *MakeVideoTrack("m4s", 1, "low");
  high.segments = manifest::SegmentIndexProvider::Resolved(*index);
  low.segments = high.segments;
  low.bandwidth_bps = 500'000;
  set.tracks = {manifest::Freeze(std::move(high)),
                manifest::Freeze(std::move(low))};
  period.switching_sets.front() = manifest::Freeze(std::move(set));
  presentation.periods.front() = manifest::Freeze(std::move(period));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  config.fetch.max_concurrent_requests = 1;
  config.fetch.link_min_sample_bytes = 1;

  const auto fixture = ReadFixture("fragmented_sidx.mp4");
  ASSERT_FALSE(fixture.empty());
  constexpr std::array<uint8_t, 4> tag = {'t', 'f', 'd', 't'};
  std::vector<size_t> offsets;
  for (auto current = fixture.cbegin(); current != fixture.cend();) {
    const auto found =
        std::search(current, fixture.cend(), tag.begin(), tag.end());
    if (found == fixture.cend()) {
      break;
    }
    offsets.push_back(static_cast<size_t>(found - fixture.cbegin()));
    current = found + static_cast<std::ptrdiff_t>(tag.size());
  }
  ASSERT_EQ(offsets.size(), 4U);
  std::vector<uint64_t> decode_times;
  for (const size_t offset : offsets) {
    ASSERT_GE(offset, 4U);
    ASSERT_LE(offset + 16, fixture.size());
    ASSERT_EQ(fixture[offset - 1], 20);
    ASSERT_EQ(fixture[offset + 4], 1);
    uint64_t value = 0;
    for (size_t byte = 0; byte < 8; ++byte) {
      value = (value << 8) | fixture[offset + 8 + byte];
    }
    decode_times.push_back(value);
  }
  ASSERT_EQ(decode_times, (std::vector<uint64_t>{0, 0, 12800, 44488}));

  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  transport->SetSerialTimeline(true);
  ASSERT_TRUE(
      transport
          ->SetScript(TimedFixtureScript(fixture, offsets, decode_times, 0))
          .ok());
  config.transport = transport;
  const auto runner = config.runner;
  auto control = std::make_shared<penumbra::test::RunnerAdapter>(runner);
  penumbra::test::FakePort port(control);
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  std::unique_ptr<PlaybackStateMachine> machine;
  runner->PostTask([&] {
    machine = std::make_unique<PlaybackStateMachine>(
        port, control, PlaybackStateMachine::Config{});
    machine->SetPreload(player::Preload::kAuto);
    machine->Load(
        [&]() -> std::unique_ptr<SampleSource> { return std::move(*created); });
  });
  environment.RunUntilIdle();
  runner->PostTask([&] { EXPECT_TRUE(machine->SelectVideoTrack("high")); });
  environment.RunUntilIdle();

  for (uint64_t sequence = 0; sequence < 11; ++sequence) {
    SCOPED_TRACE(sequence);
    if (sequence < 10) {
      ASSERT_TRUE(transport
                      ->SetScript(TimedFixtureScript(
                          fixture, offsets, decode_times, sequence + 1))
                      .ok());
    }
    if (sequence == 9) {
      runner->PostTask(
          [&] { EXPECT_TRUE(machine->ClearVideoTrackSelection()); });
      environment.RunUntilIdle();
    }
    if (sequence == 10) {
      runner->PostTask([&] {
        ASSERT_TRUE(
            port.LatestPlayer()->EmitState(penumbra::PlayerState::kReady).ok());
      });
      environment.RunUntilIdle();
      runner->PostTask([&] {
        const auto& samples = port.LatestPlayer()->Samples();
        ASSERT_EQ(samples.size(), 500U);
        const auto start = penumbra::ToMediaTime(samples.back().pts,
                                                 penumbra::Rounding::kNearest);
        const auto duration = penumbra::ToTimeDelta(
            samples.back().duration, penumbra::Rounding::kNearest);
        ASSERT_TRUE(start.has_value());
        ASSERT_TRUE(duration.has_value());
        EXPECT_EQ((*start + *duration).InMicroseconds(), 20'080'000);
        machine->Play([](const PlayResult&) {});
        ASSERT_TRUE(port.LatestPlayer()->Advance(absl::Seconds(19)).ok());
        const auto snapshot = port.LatestPlayer()->GetSnapshot();
        ASSERT_TRUE(snapshot.ok());
        EXPECT_EQ(snapshot->media_time, penumbra::MediaTime::FromSeconds(19));
      });
      environment.RunUntilIdle();
    }
    EXPECT_GT(transport->Pump(), 0U);
    environment.RunUntilIdle();
    ASSERT_FALSE(machine->GetError().has_value());
    ASSERT_NE(port.LatestPlayer(), nullptr);
    if (sequence == 0) {
      runner->PostTask([&] {
        port.LatestPlayer()->SetMediaTime(penumbra::MediaTime::Zero());
      });
      environment.RunUntilIdle();
    }
    if (sequence < 10) {
      runner->PostTask(
          [&] { static_cast<void>(port.LatestPlayer()->RequestData(1, 50)); });
      environment.RunUntilIdle();
      environment.FastForwardBy(
          absl::Milliseconds(PlaybackStateMachine::kMaxTimeUpdateIntervalMs));
      runner->PostTask(
          [&] { EXPECT_EQ(machine->SelectedVideoTrackId(), "high"); });
      environment.RunUntilIdle();
    }
  }
  runner->PostTask([&] {
    EXPECT_EQ(machine->SelectedVideoTrackId(), "low");
    machine.reset();
  });
  environment.RunUntilIdle();
}

TEST(AdaptiveSourceTest, InitialRequestEstablishesNonDefaultTicket) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  penumbra::test::HttpScript script;
  penumbra::HttpChunk chunk;
  chunk.data = penumbra::SharedBytes::Adopt(ReadFixture("fragmented_sidx.mp4"));
  ASSERT_FALSE(chunk.data.empty());
  script.chunks.push_back(std::move(chunk));
  ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&] { source->Open(sink); });
  environment.RunUntilIdle();
  transport->Pump();
  environment.RunUntilIdle();
  ASSERT_TRUE(sink->opened);

  runner->PostTask([&] { source->RequestSamples(0, 1, 1); });
  environment.RunUntilIdle();
  EXPECT_TRUE(sink->samples.empty());

  runner->PostTask([&] { source->RequestSamples(7, 1, 1); });
  environment.RunUntilIdle();
  ASSERT_EQ(sink->samples.size(), 1U);
  EXPECT_EQ(sink->sample_tickets, std::vector<penumbra::SeekTicket>{7});

  runner->PostTask([&] { source->RequestSamples(8, 1, 1); });
  environment.RunUntilIdle();
  EXPECT_EQ(sink->samples.size(), 1U);
  EXPECT_FALSE(sink->ended);

  runner->PostTask([&] { source->RequestSamples(7, 1, 1); });
  environment.RunUntilIdle();
  EXPECT_EQ(sink->samples.size(), 2U);
  EXPECT_EQ(sink->sample_tickets, (std::vector<penumbra::SeekTicket>{7, 7}));
}

TEST(AdaptiveSourceTest, RequestBeforeSamplesKeepsFetchWindowAtStartPosition) {
  for (const bool seek : {false, true}) {
    SCOPED_TRACE(seek);
    base::TestTaskEnvironment environment;
    AdaptiveSourceConfig config = MakeConfig(environment);
    manifest::Presentation presentation = *config.presentation;
    presentation.duration = penumbra::TimeDelta::FromSeconds(20);
    manifest::Period period = *presentation.periods.front();
    period.duration = presentation.duration;
    manifest::SwitchingSet set = *period.switching_sets.front();
    set.tracks.front() = MakeVideoTrack("m4s", 5);
    period.switching_sets.front() = manifest::Freeze(std::move(set));
    presentation.periods.front() = manifest::Freeze(std::move(period));
    config.presentation =
        std::make_shared<const manifest::Presentation>(std::move(presentation));
    config.buffer.forward_goal_ms = 8000;
    config.fetch.max_queued_segments_per_stream = 1;
    if (!seek) {
      config.initial_position = penumbra::MediaTime::FromSeconds(8);
    }
    auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
    penumbra::test::HttpScript script;
    penumbra::HttpChunk chunk;
    chunk.data =
        penumbra::SharedBytes::Adopt(ReadFixture("fragmented_sidx.mp4"));
    ASSERT_FALSE(chunk.data.empty());
    script.chunks.push_back(std::move(chunk));
    ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
    config.transport = transport;
    const auto runner = config.runner;
    auto created = AdaptiveSource::Create(std::move(config));
    ASSERT_TRUE(created.ok()) << created.status();
    auto source = std::move(*created);
    const auto sink = std::make_shared<RecordingSink>();
    runner->PostTask([&] {
      source->Open(sink);
      if (seek) {
        source->Seek(2, penumbra::MediaTime::FromSeconds(8));
      }
      source->RequestSamples(seek ? 2 : 1, 1, 1000);
    });
    environment.RunUntilIdle();
    transport->Pump();
    environment.RunUntilIdle();
    EXPECT_TRUE(std::ranges::any_of(transport->Requests(), [](const auto& req) {
      return req.url == "https://cdn.example/segment3.m4s";
    }));
    ASSERT_TRUE(sink->opened);
    ASSERT_FALSE(sink->samples.empty());
    const size_t first_count = sink->samples.size();
    transport->Pump();
    environment.RunUntilIdle();
    EXPECT_GT(sink->samples.size(), first_count);
    EXPECT_TRUE(std::ranges::all_of(sink->sample_tickets,
                                    [seek](penumbra::SeekTicket ticket) {
                                      return ticket == (seek ? 2U : 1U);
                                    }));
    EXPECT_FALSE(
        std::ranges::any_of(transport->Requests(), [](const auto& req) {
          return req.url == "https://cdn.example/segment4.m4s";
        }));
    EXPECT_FALSE(sink->error.has_value());
    const auto requests_before = transport->Requests().size();
    runner->PostTask([&] {
      source->Seek(3, penumbra::MediaTime::Zero());
      source->RequestSamples(3, 1, 1000);
    });
    environment.RunUntilIdle();
    transport->Pump();
    environment.RunUntilIdle();
    const auto requests = transport->Requests();
    ASSERT_LE(requests_before, requests.size());
    EXPECT_TRUE(std::any_of(
        requests.begin() + static_cast<std::ptrdiff_t>(requests_before),
        requests.end(), [](const auto& req) {
          return req.url == "https://cdn.example/segment1.m4s";
        }));
    EXPECT_FALSE(std::any_of(
        requests.begin() + static_cast<std::ptrdiff_t>(requests_before),
        requests.end(), [](const auto& req) {
          return req.url == "https://cdn.example/segment2.m4s";
        }));
    EXPECT_FALSE(sink->error.has_value());
    source->Close();
  }
}

struct WindowCase {
  int64_t segment_seconds;
  int64_t goal_seconds;
  int64_t segment_count;
  int64_t playhead_lag_seconds;
  int64_t slow_fill_frontier_seconds;
};

void ExpectFetchFrontierFollowsThePlayhead(const WindowCase& test) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  presentation.protocol = manifest::Protocol::kHls;
  presentation.duration = penumbra::TimeDelta::FromSeconds(
      test.segment_count * test.segment_seconds);
  manifest::Period period = *presentation.periods.front();
  period.duration = presentation.duration;
  manifest::SwitchingSet set = *period.switching_sets.front();
  set.tracks.front() =
      MakeVideoTrack("ts", test.segment_count, "video", test.segment_seconds);
  period.switching_sets.front() = manifest::Freeze(std::move(set));
  presentation.periods.front() = manifest::Freeze(std::move(period));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  config.buffer.forward_goal_ms = test.goal_seconds * 1000;

  auto transport = std::make_shared<SegmentBodyTransport>();
  for (int64_t segment = 0; segment < test.segment_count; ++segment) {
    umbra::demux::test::SyntheticSpec spec;
    spec.frames = static_cast<size_t>(test.segment_seconds * 25);
    spec.audio = false;
    spec.start =
        static_cast<uint64_t>(segment * test.segment_seconds) * uint64_t{90000};
    transport->bodies["https://cdn.example/segment" + std::to_string(segment) +
                      ".ts"] =
        umbra::demux::test::Flatten(
            umbra::demux::test::BuildSynthetic(spec).packets);
  }
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  transport->Pump();
  environment.RunUntilIdle();
  ASSERT_TRUE(sink->opened);

  penumbra::MediaTime delivered_end = penumbra::MediaTime::Zero();
  size_t counted = 0;
  const auto highest_requested_start = [&] {
    int64_t highest = 0;
    for (const std::string& url : transport->urls) {
      const std::string prefix = "https://cdn.example/segment";
      if (url.starts_with(prefix)) {
        highest =
            std::max<int64_t>(highest, std::stoll(url.substr(prefix.size())) *
                                           test.segment_seconds);
      }
    }
    return highest;
  };
  bool bounded = true;
  int rounds = 0;
  for (; rounds < 2000 && !sink->ended; ++rounds) {
    const size_t grant = rounds < 40 ? 2 : 25;
    runner->PostTask([&source, grant] { source->RequestSamples(1, 1, grant); });
    environment.RunUntilIdle();
    transport->Pump();
    environment.RunUntilIdle();
    for (; counted < sink->samples.size(); ++counted) {
      const penumbra::EncodedSample& sample = sink->samples[counted];
      const auto start =
          penumbra::ToMediaTime(sample.pts, penumbra::Rounding::kNearest);
      const auto duration =
          penumbra::ToTimeDelta(sample.duration, penumbra::Rounding::kNearest);
      ASSERT_TRUE(start.has_value());
      delivered_end =
          std::max(delivered_end,
                   *start + duration.value_or(penumbra::TimeDelta::Zero()));
    }
    sink->position = std::max(penumbra::MediaTime::Zero(),
                              delivered_end - penumbra::TimeDelta::FromSeconds(
                                                  test.playhead_lag_seconds));
    bounded = bounded && highest_requested_start() * 1'000'000 <
                             sink->position->InMicroseconds() +
                                 (test.goal_seconds * 1'000'000);
    if (rounds == 39) {
      EXPECT_LT(highest_requested_start(), test.slow_fill_frontier_seconds);
    }
  }
  EXPECT_TRUE(bounded);
  EXPECT_TRUE(sink->ended);
  EXPECT_EQ(highest_requested_start(),
            (test.segment_count - 1) * test.segment_seconds);
  EXPECT_FALSE(sink->error.has_value());
  runner->PostTask([&source] { source->Close(); });
  environment.RunUntilIdle();
}

TEST(AdaptiveSourceTest, FetchWindowFollowsThePlayheadNotDeliveredSamples) {
  ExpectFetchFrontierFollowsThePlayhead({.segment_seconds = 4,
                                         .goal_seconds = 8,
                                         .segment_count = 15,
                                         .playhead_lag_seconds = 6,
                                         .slow_fill_frontier_seconds = 12});
}

TEST(AdaptiveSourceTest, FetchFrontierStaysWithinTheGoalPlusOneSegment) {
  ExpectFetchFrontierFollowsThePlayhead({.segment_seconds = 2,
                                         .goal_seconds = 30,
                                         .segment_count = 60,
                                         .playhead_lag_seconds = 20,
                                         .slow_fill_frontier_seconds = 32});
}

struct SegmentSpan {
  int64_t start_seconds;
  int64_t seconds;
};

std::vector<SegmentSpan> UniformSpans(size_t count, int64_t seconds) {
  std::vector<SegmentSpan> spans;
  spans.reserve(count);
  for (size_t index = 0; index < count; ++index) {
    spans.push_back({.start_seconds = static_cast<int64_t>(index) * seconds,
                     .seconds = seconds});
  }
  return spans;
}

std::shared_ptr<const manifest::Track> MakeSpanTrack(
    const std::string& id, const std::string& name,
    const std::vector<SegmentSpan>& spans, int64_t bandwidth_bps) {
  manifest::ExplicitSegmentIndexParameters parameters;
  parameters.first_sequence_number = 0;
  int64_t sequence = 0;
  for (const SegmentSpan& span : spans) {
    manifest::Segment segment;
    segment.sequence_number = sequence;
    segment.start = penumbra::MediaTime::FromSeconds(span.start_seconds);
    segment.duration = penumbra::TimeDelta::FromSeconds(span.seconds);
    segment.uri =
        "https://cdn.example/" + name + std::to_string(sequence) + ".ts";
    parameters.segments.push_back(std::move(segment));
    ++sequence;
  }
  manifest::Track track = *MakeVideoTrack("ts", 1, id);
  track.bandwidth_bps = bandwidth_bps;
  auto index = manifest::ExplicitSegmentIndex::Create(std::move(parameters));
  EXPECT_TRUE(index.ok()) << index.status();
  track.segments = manifest::SegmentIndexProvider::Resolved(*index);
  return manifest::Freeze(std::move(track));
}

void UseHlsTracks(AdaptiveSourceConfig& config, int64_t duration_seconds,
                  std::vector<std::shared_ptr<const manifest::Track>> tracks) {
  manifest::Presentation presentation = *config.presentation;
  presentation.protocol = manifest::Protocol::kHls;
  presentation.duration = penumbra::TimeDelta::FromSeconds(duration_seconds);
  manifest::Period period = *presentation.periods.front();
  period.duration = presentation.duration;
  manifest::SwitchingSet set = *period.switching_sets.front();
  set.tracks = std::move(tracks);
  period.switching_sets.front() = manifest::Freeze(std::move(set));
  presentation.periods.front() = manifest::Freeze(std::move(period));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
}

void AddTsBodies(SegmentBodyTransport& transport, const std::string& name,
                 const std::vector<SegmentSpan>& spans, size_t video_bytes) {
  size_t sequence = 0;
  for (const SegmentSpan& span : spans) {
    umbra::demux::test::SyntheticSpec spec;
    spec.frames = static_cast<size_t>(span.seconds * 25);
    spec.audio = false;
    spec.video_bytes = video_bytes;
    spec.start = static_cast<uint64_t>(span.start_seconds) * uint64_t{90000};
    transport.bodies["https://cdn.example/" + name + std::to_string(sequence) +
                     ".ts"] =
        umbra::demux::test::Flatten(
            umbra::demux::test::BuildSynthetic(spec).packets);
    ++sequence;
  }
}

std::optional<penumbra::MediaTime> HighestSamplePts(const RecordingSink& sink) {
  std::optional<penumbra::MediaTime> highest;
  for (const penumbra::EncodedSample& sample : sink.samples) {
    const auto pts =
        penumbra::ToMediaTime(sample.pts, penumbra::Rounding::kNearest);
    if (pts.has_value() && (!highest.has_value() || *pts > *highest)) {
      highest = pts;
    }
  }
  return highest;
}

TEST(AdaptiveSourceTest,
     AGrantOutstandingAcrossTheLastWindowRequestStillAdvances) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  const std::vector<SegmentSpan> spans = UniformSpans(10, 2);
  UseHlsTracks(config, 20,
               {MakeSpanTrack("video", "segment", spans, 1'000'000)});
  config.buffer.forward_goal_ms = 4000;
  config.fetch.max_concurrent_requests = 1;
  auto transport = std::make_shared<SegmentBodyTransport>();
  AddTsBodies(*transport, "segment", spans, 1500);
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  sink->position = penumbra::MediaTime::Zero();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  transport->Pump();
  environment.RunUntilIdle();
  ASSERT_TRUE(sink->opened);
  ASSERT_EQ(transport->urls,
            (std::vector<std::string>{"https://cdn.example/segment0.ts",
                                      "https://cdn.example/segment1.ts"}));

  runner->PostTask([&source] {
    source->RequestSamples(1, 1, std::numeric_limits<size_t>::max());
  });
  environment.RunUntilIdle();
  ASSERT_FALSE(sink->samples.empty());
  EXPECT_LT(*HighestSamplePts(*sink),
            penumbra::MediaTime::FromMilliseconds(2060));

  transport->Pump();
  environment.RunUntilIdle();
  EXPECT_GE(*HighestSamplePts(*sink),
            penumbra::MediaTime::FromMilliseconds(2060));
  EXPECT_LT(*HighestSamplePts(*sink),
            penumbra::MediaTime::FromMilliseconds(4060));
  EXPECT_EQ(transport->urls.size(), 2U);

  for (int64_t second = 2; second <= 8; second += 2) {
    SCOPED_TRACE(second);
    sink->position = penumbra::MediaTime::FromSeconds(second);
    environment.FastForwardBy(absl::Milliseconds(300));
    transport->Pump();
    environment.RunUntilIdle();
    EXPECT_GE(*HighestSamplePts(*sink),
              penumbra::MediaTime::FromSeconds(second + 4));
  }
  EXPECT_FALSE(sink->error.has_value());
  runner->PostTask([&source] { source->Close(); });
  environment.RunUntilIdle();
}

TEST(AdaptiveSourceTest, BufferLevelStopsAtAHoleInTheBufferedMedia) {
  struct Case {
    int64_t playhead_seconds;
    size_t grant;
    bool restart;
    int64_t lowest_ms;
    int64_t highest_ms;
  };
  constexpr size_t all = std::numeric_limits<size_t>::max();
  for (const Case& test : {Case{.playhead_seconds = 0,
                                .grant = all,
                                .restart = false,
                                .lowest_ms = 4000,
                                .highest_ms = 4200},
                           Case{.playhead_seconds = 1,
                                .grant = all,
                                .restart = false,
                                .lowest_ms = 3000,
                                .highest_ms = 3200},
                           Case{.playhead_seconds = 5,
                                .grant = all,
                                .restart = false,
                                .lowest_ms = 0,
                                .highest_ms = 0},
                           Case{.playhead_seconds = 9,
                                .grant = all,
                                .restart = false,
                                .lowest_ms = 3000,
                                .highest_ms = 3200},
                           Case{.playhead_seconds = 5,
                                .grant = all,
                                .restart = true,
                                .lowest_ms = 0,
                                .highest_ms = 0},
                           Case{.playhead_seconds = 1,
                                .grant = all,
                                .restart = true,
                                .lowest_ms = 3000,
                                .highest_ms = 3200},
                           Case{.playhead_seconds = 9,
                                .grant = all,
                                .restart = true,
                                .lowest_ms = 1000,
                                .highest_ms = 3200},
                           Case{.playhead_seconds = 3,
                                .grant = 1,
                                .restart = true,
                                .lowest_ms = 0,
                                .highest_ms = 0}}) {
    SCOPED_TRACE(test.playhead_seconds);
    SCOPED_TRACE(test.grant);
    SCOPED_TRACE(test.restart);
    base::TestTaskEnvironment environment;
    AdaptiveSourceConfig config = MakeConfig(environment);
    const std::vector<SegmentSpan> spans = {
        {.start_seconds = 0, .seconds = 2},
        {.start_seconds = 2, .seconds = 2},
        {.start_seconds = 8, .seconds = 2},
        {.start_seconds = 10, .seconds = 2}};
    UseHlsTracks(config, 12,
                 {MakeSpanTrack("high", "high", spans, 1'000'000),
                  MakeSpanTrack("low", "low", spans, 100'000)});
    config.buffer.forward_goal_ms = 60'000;
    config.fetch.link_min_sample_bytes = 1;
    config.fetch.max_concurrent_requests = 1;
    config.fetch.max_queued_segments_per_stream = 1;
    auto sink = std::make_shared<RecordingSink>();
    auto policy = std::make_shared<ScriptedAbrPolicy>(sink.get());
    config.abr_policy = policy;
    auto transport = std::make_shared<SegmentBodyTransport>();
    AddTsBodies(*transport, "high", spans, 1500);
    AddTsBodies(*transport, "low", spans, 700);
    config.transport = transport;
    auto runner = config.runner;
    auto created = AdaptiveSource::Create(std::move(config));
    ASSERT_TRUE(created.ok()) << created.status();
    auto source = std::move(*created);
    sink->position = penumbra::MediaTime::FromSeconds(test.playhead_seconds);
    sink->on_open = [&source, &test] {
      source->RequestSamples(1, 1, test.grant);
    };
    runner->PostTask([&source, sink] { source->Open(sink); });
    environment.RunUntilIdle();
    for (int round = 0; round < 8; ++round) {
      transport->Pump();
      environment.RunUntilIdle();
    }
    ASSERT_TRUE(sink->opened);
    if (test.restart) {
      bool restarted = false;
      runner->PostTask([&] {
        const auto boundary = penumbra::MediaTime::FromSeconds(10);
        restarted = source->RestartTrack(
            1, 1, {.earliest = boundary, .latest = boundary});
      });
      environment.RunUntilIdle();
      ASSERT_TRUE(restarted);
      policy->snapshots.clear();
      transport->Pump();
      environment.RunUntilIdle();
      ASSERT_FALSE(policy->snapshots.empty());
    } else {
      ASSERT_GE(policy->snapshots.size(), 4U);
    }
    const int64_t highest =
        std::ranges::max_element(policy->snapshots, {},
                                 &abr::AbrSnapshot::buffer_ms)
            ->buffer_ms;
    EXPECT_GE(highest, test.lowest_ms);
    EXPECT_LE(highest, test.highest_ms);
    runner->PostTask([&source] { source->Close(); });
    environment.RunUntilIdle();
  }
}

TEST(AdaptiveSourceTest, PolicySeesTheDurationOfTheNextSegmentInTheIndex) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  const std::vector<SegmentSpan> spans = {{.start_seconds = 0, .seconds = 2},
                                          {.start_seconds = 2, .seconds = 2},
                                          {.start_seconds = 8, .seconds = 5},
                                          {.start_seconds = 13, .seconds = 1}};
  UseHlsTracks(config, 14,
               {MakeSpanTrack("high", "high", spans, 1'000'000),
                MakeSpanTrack("low", "low", spans, 100'000)});
  config.buffer.forward_goal_ms = 60'000;
  config.fetch.link_min_sample_bytes = 1;
  config.fetch.max_concurrent_requests = 1;
  config.fetch.max_queued_segments_per_stream = 1;
  auto sink = std::make_shared<RecordingSink>();
  sink->position = penumbra::MediaTime::Zero();
  auto policy = std::make_shared<ScriptedAbrPolicy>(sink.get());
  config.abr_policy = policy;
  auto transport = std::make_shared<SegmentBodyTransport>();
  AddTsBodies(*transport, "high", spans, 1500);
  AddTsBodies(*transport, "low", spans, 700);
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  sink->on_open = [&source] {
    source->RequestSamples(1, 1, std::numeric_limits<size_t>::max());
  };
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  for (int round = 0; round < 8; ++round) {
    transport->Pump();
    environment.RunUntilIdle();
  }
  std::vector<int64_t> durations;
  for (const abr::AbrSnapshot& snapshot : policy->snapshots) {
    if (durations.empty() || durations.back() != snapshot.segment_duration_ms) {
      durations.push_back(snapshot.segment_duration_ms);
    }
  }
  EXPECT_EQ(durations, (std::vector<int64_t>{2000, 5000, 1000, 4000}));
  runner->PostTask([&source] { source->Close(); });
  environment.RunUntilIdle();
}

TEST(AdaptiveSourceTest, PolicySeesTheSegmentBaseSegmentDuration) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT2S'>"
      "<BaseURL>https://cdn.example/video.mp4</BaseURL>"
      "<Period><AdaptationSet id='a' mimeType='video/mp4'>"
      "<Representation id='high' bandwidth='1000000' width='640' height='360'>"
      "<SegmentBase indexRange='0-1276'/></Representation>"
      "<Representation id='low' bandwidth='100000' width='320' height='180'>"
      "<SegmentBase indexRange='0-1276'/></Representation>"
      "</AdaptationSet></Period></MPD>";
  auto presentation = manifest::ParseDashMpd(xml);
  ASSERT_TRUE(presentation.ok()) << presentation.status();
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(*presentation));
  config.buffer.forward_goal_ms = 1000;
  config.fetch.link_min_sample_bytes = 1;
  config.fetch.max_concurrent_requests = 1;
  config.fetch.max_queued_segments_per_stream = 1;
  auto sink = std::make_shared<RecordingSink>();
  sink->position = penumbra::MediaTime::Zero();
  auto policy = std::make_shared<ScriptedAbrPolicy>(sink.get());
  config.abr_policy = policy;
  const std::vector<uint8_t> fixture = ReadFixture("fragmented_sidx.mp4");
  ASSERT_GE(fixture.size(), 1277U);
  auto transport = std::make_shared<RangedBodyTransport>(fixture);
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  runner->PostTask([&source] {
    source->RequestSamples(1, 1, std::numeric_limits<size_t>::max());
  });
  environment.RunUntilIdle();
  for (int round = 0; round < 4; ++round) {
    transport->Pump();
    environment.RunUntilIdle();
  }
  ASSERT_FALSE(policy->snapshots.empty());
  EXPECT_EQ(policy->snapshots.front().segment_duration_ms, 1000);
  runner->PostTask([&source] { source->Close(); });
  environment.RunUntilIdle();
}

struct DownSwitchRun {
  std::vector<penumbra::EncodedSample> samples;
  bool ended = false;
  bool failed = false;
};

DownSwitchRun RunDownSwitch(bool abandon) {
  constexpr int64_t kSegmentCount = 40;
  constexpr int64_t kSegmentSeconds = 2;
  constexpr int64_t kGoalSeconds = 10;
  constexpr int64_t kDecisionSeconds = 20;
  DownSwitchRun run;
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  const std::vector<SegmentSpan> spans =
      UniformSpans(kSegmentCount, kSegmentSeconds);
  UseHlsTracks(config, kSegmentCount * kSegmentSeconds,
               {MakeSpanTrack("high", "high", spans, 1'000'000),
                MakeSpanTrack("low", "low", spans, 100'000)});
  config.buffer.forward_goal_ms = kGoalSeconds * 1000;
  config.fetch.link_min_sample_bytes = 1;
  auto sink = std::make_shared<RecordingSink>();
  auto policy = std::make_shared<ScriptedAbrPolicy>(sink.get());
  policy->abandon = abandon;
  config.abr_policy = policy;
  auto transport = std::make_shared<SegmentBodyTransport>();
  AddTsBodies(*transport, "high", spans, 1500);
  AddTsBodies(*transport, "low", spans, 700);
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  EXPECT_TRUE(created.ok()) << created.status();
  if (!created.ok()) {
    return run;
  }
  auto source = std::move(*created);
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  transport->Pump();
  environment.RunUntilIdle();
  penumbra::MediaTime delivered_end = penumbra::MediaTime::Zero();
  size_t counted = 0;
  for (int rounds = 0; rounds < 2000 && !sink->ended; ++rounds) {
    runner->PostTask([&source] { source->RequestSamples(1, 1, 25); });
    environment.RunUntilIdle();
    transport->Pump();
    environment.RunUntilIdle();
    for (; counted < sink->samples.size(); ++counted) {
      const auto start = penumbra::ToMediaTime(sink->samples[counted].pts,
                                               penumbra::Rounding::kNearest);
      if (start.has_value()) {
        delivered_end = std::max(delivered_end, *start);
      }
    }
    sink->position = std::max(
        penumbra::MediaTime::Zero(),
        delivered_end - penumbra::TimeDelta::FromSeconds(kGoalSeconds));
    if (*sink->position >= penumbra::MediaTime::FromSeconds(kDecisionSeconds)) {
      policy->choice = 2;
    }
  }
  run.ended = sink->ended;
  run.failed = sink->error.has_value();
  run.samples = sink->samples;
  runner->PostTask([&source] { source->Close(); });
  environment.RunUntilIdle();
  return run;
}

TEST(AdaptiveSourceTest, AnAbandoningDownSwitchKeepsTheTimelineWhole) {
  const DownSwitchRun kept = RunDownSwitch(false);
  const DownSwitchRun abandoned = RunDownSwitch(true);
  ASSERT_TRUE(kept.ended);
  ASSERT_TRUE(abandoned.ended);
  EXPECT_FALSE(kept.failed);
  EXPECT_FALSE(abandoned.failed);
  ASSERT_EQ(abandoned.samples.size(), kept.samples.size());
  for (size_t index = 0; index < kept.samples.size(); ++index) {
    SCOPED_TRACE(index);
    EXPECT_EQ(abandoned.samples[index].pts.value,
              kept.samples[index].pts.value);
  }
  const auto is_low = [](const penumbra::EncodedSample& sample) {
    return sample.data.size() < 1100;
  };
  const auto first_low = std::ranges::find_if(abandoned.samples, is_low);
  ASSERT_NE(first_low, abandoned.samples.end());
  EXPECT_TRUE(std::ranges::all_of(
      std::ranges::subrange(first_low, abandoned.samples.end()), is_low));
  const auto kept_first_low = std::ranges::find_if(kept.samples, is_low);
  EXPECT_LE(first_low - abandoned.samples.begin(),
            kept_first_low - kept.samples.begin());
}

TEST(AdaptiveSourceTest, AutomaticDownSwitchReachesTheSinkWithinTheGoal) {
  constexpr int64_t kSegmentCount = 40;
  constexpr int64_t kSegmentSeconds = 2;
  constexpr int64_t kGoalSeconds = 10;
  constexpr int64_t kDecisionSeconds = 20;
  constexpr size_t kHighBytes = 1500;
  constexpr size_t kLowBytes = 700;
  constexpr auto kTsPresentationDelay =
      penumbra::TimeDelta::FromMilliseconds(80);
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  const std::vector<SegmentSpan> spans =
      UniformSpans(kSegmentCount, kSegmentSeconds);
  UseHlsTracks(config, kSegmentCount * kSegmentSeconds,
               {MakeSpanTrack("high", "high", spans, 1'000'000),
                MakeSpanTrack("low", "low", spans, 100'000)});
  config.buffer.forward_goal_ms = kGoalSeconds * 1000;
  config.fetch.link_min_sample_bytes = 1;
  auto sink = std::make_shared<RecordingSink>();
  auto policy = std::make_shared<ScriptedAbrPolicy>(sink.get());
  config.abr_policy = policy;

  auto transport = std::make_shared<SegmentBodyTransport>();
  AddTsBodies(*transport, "high", spans, kHighBytes);
  AddTsBodies(*transport, "low", spans, kLowBytes);
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  transport->Pump();
  environment.RunUntilIdle();
  ASSERT_TRUE(sink->opened);

  penumbra::MediaTime delivered_end = penumbra::MediaTime::Zero();
  size_t counted = 0;
  for (int rounds = 0; rounds < 2000 && !sink->ended; ++rounds) {
    runner->PostTask([&source] { source->RequestSamples(1, 1, 25); });
    environment.RunUntilIdle();
    transport->Pump();
    environment.RunUntilIdle();
    for (; counted < sink->samples.size(); ++counted) {
      const penumbra::EncodedSample& sample = sink->samples[counted];
      const auto start =
          penumbra::ToMediaTime(sample.pts, penumbra::Rounding::kNearest);
      ASSERT_TRUE(start.has_value());
      delivered_end = std::max(delivered_end, *start);
    }
    sink->position = std::max(
        penumbra::MediaTime::Zero(),
        delivered_end - penumbra::TimeDelta::FromSeconds(kGoalSeconds));
    if (*sink->position >= penumbra::MediaTime::FromSeconds(kDecisionSeconds)) {
      policy->choice = 2;
    }
  }
  EXPECT_TRUE(sink->ended);
  EXPECT_FALSE(sink->error.has_value());
  ASSERT_TRUE(policy->decided_at.has_value());

  const auto is_low = [](const penumbra::EncodedSample& sample) {
    return sample.data.size() < (kHighBytes + kLowBytes) / 2;
  };
  const auto first_low = std::ranges::find_if(sink->samples, is_low);
  ASSERT_NE(first_low, sink->samples.end());
  EXPECT_TRUE(std::ranges::none_of(
      std::ranges::subrange(sink->samples.begin(), first_low), is_low));
  EXPECT_TRUE(std::ranges::all_of(
      std::ranges::subrange(first_low, sink->samples.end()), is_low));
  const auto first_low_pts =
      penumbra::ToMediaTime(first_low->pts, penumbra::Rounding::kNearest);
  ASSERT_TRUE(first_low_pts.has_value());
  EXPECT_GE(*first_low_pts, *policy->decided_at);
  EXPECT_LE(*first_low_pts - kTsPresentationDelay,
            *policy->decided_at + penumbra::TimeDelta::FromSeconds(
                                      kGoalSeconds + kSegmentSeconds));
  runner->PostTask([&source] { source->Close(); });
  environment.RunUntilIdle();
}

TEST(AdaptiveSourceTest, DashWithoutBaseUrlResolvesAgainstManifest) {
  constexpr auto kMpd =
      "<MPD type='static' mediaPresentationDuration='PT4S'>"
      "<Period id='p' duration='PT4S'><AdaptationSet id='v' "
      "mimeType='video/mp4'><Representation id='r' bandwidth='1000'>"
      "<SegmentTemplate initialization='init.mp4' media='$Number$.m4s' "
      "duration='4'/></Representation></AdaptationSet></Period></MPD>";
  for (const bool failover : {false, true}) {
    SCOPED_TRACE(failover);
    auto parsed = manifest::ParseDashMpd(kMpd);
    ASSERT_TRUE(parsed.ok()) << parsed.status();
    base::TestTaskEnvironment environment;
    AdaptiveSourceConfig config = MakeConfig(environment);
    config.presentation =
        std::make_shared<const manifest::Presentation>(std::move(*parsed));
    config.manifest_url = "https://cdn.example/path/manifest.mpd";
    config.recovery.failover_enabled = failover;
    auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
    ASSERT_TRUE(transport->SetScript(penumbra::test::HttpScript{}).ok());
    config.transport = transport;
    auto runner = config.runner;
    auto created = AdaptiveSource::Create(std::move(config));
    ASSERT_TRUE(created.ok()) << created.status();
    auto source = std::move(*created);
    auto sink = std::make_shared<RecordingSink>();
    runner->PostTask([&source, sink] { source->Open(sink); });
    environment.RunUntilIdle();
    const auto requests = transport->Requests();
    ASSERT_EQ(requests.size(), 2U);
    EXPECT_EQ(requests[0].url, "https://cdn.example/path/init.mp4");
    EXPECT_EQ(requests[1].url, "https://cdn.example/path/1.m4s");
    EXPECT_FALSE(sink->error.has_value());
  }
}

TEST(AdaptiveSourceTest, FetchesAndDemuxesDashSegmentListInitialisation) {
  const std::vector<uint8_t> fixture = ReadFixture("fragmented_sidx.mp4");
  const std::array<uint8_t, 4> moof = {'m', 'o', 'o', 'f'};
  const auto box = std::ranges::search(fixture, moof).begin();
  ASSERT_NE(box, fixture.end());
  ASSERT_GE(std::distance(fixture.begin(), box), 4);
  const auto media_begin = box - 4;

  for (const bool has_base_url : {false, true}) {
    SCOPED_TRACE(has_base_url);
    const std::string xml =
        "<MPD type='static' mediaPresentationDuration='PT4S'>" +
        std::string(has_base_url ? "<BaseURL>../assets/</BaseURL>" : "") +
        "<Period id='p' duration='PT4S'><AdaptationSet id='v' "
        "mimeType='video/mp4'><Representation id='r' bandwidth='1000'>"
        "<SegmentList duration='4'><Initialization sourceURL='init.mp4'/>"
        "<SegmentURL media='segment.m4s'/></SegmentList>"
        "</Representation></AdaptationSet></Period></MPD>";
    constexpr auto kManifestUrl = "https://cdn.example/path/manifest.mpd";
    auto parsed = manifest::ParseDashMpd(xml, kManifestUrl);
    ASSERT_TRUE(parsed.ok()) << parsed.status();
    base::TestTaskEnvironment environment;
    AdaptiveSourceConfig config = MakeConfig(environment);
    config.presentation =
        std::make_shared<const manifest::Presentation>(std::move(*parsed));
    config.manifest_url = kManifestUrl;
    auto transport = std::make_shared<RefreshTransport>();
    penumbra::test::HttpScript init_script;
    penumbra::HttpChunk init_chunk;
    init_chunk.data = penumbra::SharedBytes::Adopt(
        std::vector<uint8_t>(fixture.begin(), media_begin));
    init_script.chunks.push_back(std::move(init_chunk));
    ASSERT_TRUE(transport->init->SetScript(std::move(init_script)).ok());
    penumbra::test::HttpScript media_script;
    penumbra::HttpChunk media_chunk;
    media_chunk.data = penumbra::SharedBytes::Adopt(
        std::vector<uint8_t>(media_begin, fixture.end()));
    media_script.chunks.push_back(std::move(media_chunk));
    ASSERT_TRUE(transport->media->SetScript(std::move(media_script)).ok());
    config.transport = transport;
    const auto runner = config.runner;
    auto created = AdaptiveSource::Create(std::move(config));
    ASSERT_TRUE(created.ok()) << created.status();
    auto source = std::move(*created);
    auto sink = std::make_shared<RecordingSink>();
    runner->PostTask([&] { source->Open(sink); });
    environment.RunUntilIdle();

    const auto init_requests = transport->init->Requests();
    const auto media_requests = transport->media->Requests();
    ASSERT_EQ(init_requests.size(), 1U);
    ASSERT_EQ(media_requests.size(), 1U);
    const std::string base = has_base_url ? "https://cdn.example/assets/"
                                          : "https://cdn.example/path/";
    EXPECT_EQ(init_requests.front().url, base + "init.mp4");
    EXPECT_EQ(init_requests.front().request_class,
              penumbra::RequestClass::kInit);
    EXPECT_EQ(media_requests.front().url, base + "segment.m4s");
    EXPECT_EQ(media_requests.front().request_class,
              penumbra::RequestClass::kMedia);
    for (int i = 0; i < 3; ++i) {
      transport->init->Pump();
      transport->media->Pump();
      environment.RunUntilIdle();
    }
    ASSERT_FALSE(sink->error.has_value());
    ASSERT_TRUE(sink->opened);
    ASSERT_EQ(sink->description.streams.size(), 1U);
    EXPECT_EQ(sink->description.streams.front().info.type(),
              penumbra::StreamType::kVideo);
    runner->PostTask([&] {
      source->RequestSamples(1, 1, std::numeric_limits<size_t>::max());
    });
    environment.RunUntilIdle();
    EXPECT_FALSE(sink->samples.empty());
    EXPECT_FALSE(sink->error.has_value());
  }
}

TEST(AdaptiveSourceTest, FetchesAndDemuxesRangeOnlyDashSegmentList) {
  const std::vector<uint8_t> fixture = ReadFixture("fragmented_sidx.mp4");
  const std::array<uint8_t, 4> moof = {'m', 'o', 'o', 'f'};
  const auto box = std::ranges::search(fixture, moof).begin();
  ASSERT_NE(box, fixture.end());
  ASSERT_GE(std::distance(fixture.begin(), box), 4);
  const auto media_begin = box - 4;
  const auto offset =
      static_cast<std::size_t>(std::distance(fixture.begin(), media_begin));
  const std::string xml =
      "<MPD type='static' mediaPresentationDuration='PT4S'>"
      "<BaseURL>https://cdn.example/video.mp4?token=1</BaseURL>"
      "<Period id='p' duration='PT4S'><AdaptationSet id='v' "
      "mimeType='video/mp4'><Representation id='r' bandwidth='1000'>"
      "<SegmentList duration='4'><Initialization sourceURL='init.mp4'/>"
      "<SegmentURL mediaRange='" +
      std::to_string(offset) + "-" + std::to_string(fixture.size() - 1) +
      "'/></SegmentList></Representation></AdaptationSet></Period></MPD>";
  auto parsed = manifest::ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(*parsed));
  auto transport = std::make_shared<RefreshTransport>();
  penumbra::test::HttpScript init_script;
  penumbra::HttpChunk init_chunk;
  init_chunk.data = penumbra::SharedBytes::Adopt(
      std::vector<uint8_t>(fixture.begin(), media_begin));
  init_script.chunks.push_back(std::move(init_chunk));
  ASSERT_TRUE(transport->init->SetScript(std::move(init_script)).ok());
  penumbra::test::HttpScript media_script;
  media_script.status = 206;
  penumbra::HttpChunk media_chunk;
  media_chunk.data = penumbra::SharedBytes::Adopt(
      std::vector<uint8_t>(media_begin, fixture.end()));
  media_script.chunks.push_back(std::move(media_chunk));
  ASSERT_TRUE(transport->media->SetScript(std::move(media_script)).ok());
  config.transport = transport;
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&] { source->Open(sink); });
  environment.RunUntilIdle();
  const auto requests = transport->media->Requests();
  ASSERT_EQ(requests.size(), 1U);
  EXPECT_EQ(requests.front().url, "https://cdn.example/video.mp4?token=1");
  ASSERT_TRUE(requests.front().range.has_value());
  EXPECT_EQ(requests.front().range->offset, offset);
  EXPECT_EQ(requests.front().range->length, fixture.size() - offset);
  for (int i = 0; i < 3; ++i) {
    transport->init->Pump();
    transport->media->Pump();
    environment.RunUntilIdle();
  }
  ASSERT_FALSE(sink->error.has_value());
  ASSERT_TRUE(sink->opened);
  runner->PostTask([&] {
    source->RequestSamples(1, 1, std::numeric_limits<size_t>::max());
  });
  environment.RunUntilIdle();
  EXPECT_FALSE(sink->samples.empty());
  EXPECT_FALSE(sink->error.has_value());
}

TEST(AdaptiveSourceTest, RelativeDashBaseUrlResolvesFetchedSegments) {
  constexpr auto kMpd =
      "<MPD type='static' mediaPresentationDuration='PT4S'>"
      "<BaseURL>../assets/</BaseURL>"
      "<Period id='p' duration='PT4S'><AdaptationSet id='v' "
      "mimeType='video/mp4'><Representation id='r' bandwidth='1000'>"
      "<SegmentTemplate initialization='init.mp4' media='$Number$.m4s' "
      "duration='4'/></Representation></AdaptationSet></Period></MPD>";
  constexpr auto kManifestUrl = "https://cdn.example/path/manifest.mpd";
  auto parsed = manifest::ParseDashMpd(kMpd, kManifestUrl);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(*parsed));
  config.manifest_url = kManifestUrl;
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  ASSERT_TRUE(transport->SetScript(penumbra::test::HttpScript{}).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  const auto requests = transport->Requests();
  ASSERT_EQ(requests.size(), 2U);
  EXPECT_EQ(requests[0].url, "https://cdn.example/assets/init.mp4");
  EXPECT_EQ(requests[1].url, "https://cdn.example/assets/1.m4s");
  EXPECT_FALSE(sink->error.has_value());
}

TEST(AdaptiveSourceTest, CloseDuringDemuxCallbacksIsSafe) {
  for (const bool close_on_open : {true, false}) {
    SCOPED_TRACE(close_on_open);
    base::TestTaskEnvironment environment;
    AdaptiveSourceConfig config = MakeConfig(environment);
    auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
    penumbra::test::HttpScript script;
    penumbra::HttpChunk chunk;
    chunk.data =
        penumbra::SharedBytes::Adopt(ReadFixture("fragmented_sidx.mp4"));
    ASSERT_FALSE(chunk.data.empty());
    script.chunks.push_back(std::move(chunk));
    ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
    config.transport = transport;
    const auto runner = config.runner;
    auto created = AdaptiveSource::Create(std::move(config));
    ASSERT_TRUE(created.ok()) << created.status();
    auto source = std::move(*created);
    auto sink = std::make_shared<ClosingSink>();
    sink->close_on_open = close_on_open;
    sink->close = [&source] { source->Close(); };
    runner->PostTask([&] {
      source->Open(sink);
      source->RequestSamples(1, 1, std::numeric_limits<size_t>::max());
    });
    environment.RunUntilIdle();
    transport->Pump();
    environment.RunUntilIdle();
    EXPECT_TRUE(sink->opened);
    EXPECT_EQ(sink->samples.empty(), close_on_open);
    EXPECT_TRUE(source->SelectedVideoTrackId().empty());
  }
}

TEST(AdaptiveSourceTest, RejectedAudioClosesSourceDuringDemux) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  manifest::Period period = *presentation.periods.front();
  manifest::SwitchingSet audio;
  audio.id = manifest::SwitchingSetId("audio");
  audio.type = penumbra::StreamType::kAudio;
  audio.tracks.push_back(MakeAudioTrack("audio"));
  period.switching_sets = {manifest::Freeze(std::move(audio))};
  presentation.periods = {manifest::Freeze(std::move(period))};
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  penumbra::test::HttpScript script;
  penumbra::HttpChunk chunk;
  chunk.data = penumbra::SharedBytes::Adopt(ReadFixture("audio_priming.m4a"));
  ASSERT_FALSE(chunk.data.empty());
  script.chunks.push_back(std::move(chunk));
  ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
  config.transport = transport;
  const auto runner = config.runner;
  auto control = std::make_shared<penumbra::test::RunnerAdapter>(runner);
  penumbra::test::FakePort port(control);
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  std::unique_ptr<PlaybackStateMachine> machine;
  runner->PostTask([&] {
    machine = std::make_unique<PlaybackStateMachine>(
        port, control, PlaybackStateMachine::Config{});
    machine->SetPreload(player::Preload::kAuto);
    machine->Load(
        [&]() -> std::unique_ptr<SampleSource> { return std::move(*created); });
  });
  environment.RunUntilIdle();
  transport->Pump();
  environment.RunUntilIdle();
  EXPECT_TRUE(machine->GetError().has_value());
  EXPECT_EQ(port.LatestPlayer(), nullptr);
  runner->PostTask([&] { machine.reset(); });
  environment.RunUntilIdle();
}

TEST(AdaptiveSourceTest, InfersDashInitializationFromIndexResponse) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT2S'>"
      "<BaseURL>https://cdn.example/video.mp4</BaseURL>"
      "<Period><AdaptationSet id='a' mimeType='video/mp4'>"
      "<Representation id='video' bandwidth='1000000'>"
      "<SegmentBase indexRange='0-1276'/></Representation>"
      "</AdaptationSet></Period></MPD>";
  auto presentation = manifest::ParseDashMpd(xml);
  ASSERT_TRUE(presentation.ok()) << presentation.status();
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(*presentation));
  const std::vector<uint8_t> fixture = ReadFixture("fragmented_sidx.mp4");
  ASSERT_GE(fixture.size(), 1277U);
  penumbra::test::HttpScript script;
  script.status = 206;
  script.chunks.push_back({.data = penumbra::SharedBytes::Copy(
                               std::span<const uint8_t>(fixture).first(1277)),
                           .arrival_time = absl::ZeroDuration()});
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&] { source->Open(sink); });
  environment.RunUntilIdle();
  auto requests = transport->Requests();
  ASSERT_EQ(requests.size(), 1U);
  ASSERT_TRUE(requests[0].range.has_value());
  EXPECT_EQ(requests[0].range->offset, 0U);
  EXPECT_EQ(requests[0].range->length, 1277U);
  transport->Pump();
  environment.RunUntilIdle();
  EXPECT_TRUE(sink->opened);
  EXPECT_FALSE(sink->error.has_value());
  requests = transport->Requests();
  EXPECT_EQ(std::ranges::count_if(requests,
                                  [](const auto& request) {
                                    return request.request_class ==
                                           penumbra::RequestClass::kInit;
                                  }),
            0);
  EXPECT_TRUE(std::ranges::any_of(requests, [](const auto& request) {
    return request.request_class == penumbra::RequestClass::kMedia;
  }));
}

TEST(AdaptiveSourceTest, CombinesDisjointDashInitializationAndIndex) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT2S'>"
      "<BaseURL>https://cdn.example/video.mp4</BaseURL>"
      "<Period><AdaptationSet id='a' mimeType='video/mp4'>"
      "<Representation id='video' bandwidth='1000000'>"
      "<SegmentBase indexRange='1221-1284' indexRangeExact='true'>"
      "<Initialization range='0-1212'/></SegmentBase>"
      "</Representation></AdaptationSet></Period></MPD>";
  auto presentation = manifest::ParseDashMpd(xml);
  ASSERT_TRUE(presentation.ok()) << presentation.status();
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(*presentation));
  auto fixture = ReadFixture("fragmented_sidx.mp4");
  ASSERT_GE(fixture.size(), 1277U);
  fixture.insert(fixture.begin() + 1213, {0, 0, 0, 8, 'f', 'r', 'e', 'e'});
  penumbra::test::HttpScript script;
  script.status = 206;
  script.chunks.push_back({.data = penumbra::SharedBytes::Copy(
                               std::span<const uint8_t>(fixture).first(1285)),
                           .arrival_time = absl::ZeroDuration()});
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&] { source->Open(sink); });
  environment.RunUntilIdle();
  auto requests = transport->Requests();
  ASSERT_EQ(requests.size(), 1U);
  ASSERT_TRUE(requests[0].range.has_value());
  EXPECT_EQ(requests[0].range->offset, 0U);
  EXPECT_EQ(requests[0].range->length, 1285U);
  transport->Pump();
  environment.RunUntilIdle();
  EXPECT_TRUE(sink->opened);
  EXPECT_FALSE(sink->error.has_value());
  requests = transport->Requests();
  EXPECT_EQ(std::ranges::count_if(requests,
                                  [](const auto& request) {
                                    return request.request_class ==
                                           penumbra::RequestClass::kInit;
                                  }),
            0);
  EXPECT_TRUE(std::ranges::any_of(requests, [](const auto& request) {
    return request.request_class == penumbra::RequestClass::kMedia &&
           request.range.has_value() && request.range->offset == 1349 &&
           request.range->length == 13217;
  }));
}

TEST(AdaptiveSourceTest, ResolvesDashSegmentBaseWithoutCustomResolver) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  constexpr std::string_view xml =
      "<MPD type='static' mediaPresentationDuration='PT2S'>"
      "<BaseURL>https://cdn.example/video.mp4</BaseURL>"
      "<Period id='p' duration='PT2S'>"
      "<AdaptationSet id='a' mimeType='video/mp4' startWithSAP='1'>"
      "<Representation id='video' bandwidth='1000000'>"
      "<SegmentBase indexRange='1213-1276' indexRangeExact='true'>"
      "<Initialization range='0-1212'/></SegmentBase>"
      "</Representation></AdaptationSet></Period></MPD>";
  auto presentation = manifest::ParseDashMpd(xml);
  ASSERT_TRUE(presentation.ok()) << presentation.status();
  manifest::Period first_period = *presentation->periods.front();
  manifest::SwitchingSet first_video = *first_period.switching_sets.front();
  manifest::Track first_track = *first_video.tracks.front();
  auto first_location = *first_track.segments.Location();
  first_location.uri = "video.mp4";
  ASSERT_TRUE(first_location.init_section.has_value());
  first_location.init_section->uri = "video.mp4";
  first_track.segments =
      manifest::SegmentIndexProvider::Deferred(std::move(first_location));
  first_video.tracks.front() = manifest::Freeze(std::move(first_track));
  first_period.switching_sets.front() =
      manifest::Freeze(std::move(first_video));
  presentation->periods.front() = manifest::Freeze(std::move(first_period));
  presentation->duration = penumbra::TimeDelta::FromSeconds(4);
  manifest::Period second = *presentation->periods.front();
  second.id = manifest::PeriodId("second");
  second.start = penumbra::MediaTime::FromSeconds(2);
  manifest::SwitchingSet second_video = *second.switching_sets.front();
  second_video.tracks.front() = manifest::Freeze(*second_video.tracks.front());
  second.switching_sets.front() = manifest::Freeze(std::move(second_video));
  presentation->periods.push_back(manifest::Freeze(std::move(second)));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(*presentation));
  const auto original = config.presentation;

  const std::vector<uint8_t> fixture = ReadFixture("fragmented_sidx.mp4");
  ASSERT_GE(fixture.size(), 1277U);
  penumbra::test::HttpScript script;
  script.status = 206;
  script.request_start = absl::Milliseconds(0);
  script.response_start = absl::Milliseconds(1);
  script.completion = absl::Milliseconds(2);
  script.chunks.push_back(
      {.data = penumbra::SharedBytes::Adopt(
           std::vector<uint8_t>(fixture.begin(), fixture.begin() + 1277)),
       .arrival_time = absl::Milliseconds(2)});
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  const auto target = penumbra::MediaTime::FromMilliseconds(800);
  EXPECT_EQ(
      source->ResolveSeek(target, SeekMode::kFast, FastSeekSnap::kPrevious)
          .decode_time,
      target);
  auto requests = transport->Requests();
  ASSERT_EQ(requests.size(), 1U);
  ASSERT_TRUE(requests[0].range.has_value());
  EXPECT_EQ(requests[0].range->offset, 0U);
  EXPECT_EQ(requests[0].range->length, 1277U);
  transport->Pump();
  environment.RunUntilIdle();
  EXPECT_EQ(
      source->ResolveSeek(target, SeekMode::kFast, FastSeekSnap::kPrevious)
          .decode_time,
      penumbra::MediaTime::Zero());
  EXPECT_EQ(source->ResolveSeek(target, SeekMode::kFast, FastSeekSnap::kNearest)
                .decode_time,
            penumbra::MediaTime::FromSeconds(1));
  const auto seek_position =
      source->ResolveSeek(target, SeekMode::kFast, FastSeekSnap::kNearest)
          .decode_time;
  runner->PostTask([&] { source->Seek(2, seek_position); });
  environment.RunUntilIdle();
  EXPECT_TRUE(
      std::ranges::any_of(transport->Requests(), [](const auto& request) {
        return request.request_class == penumbra::RequestClass::kMedia &&
               request.range.has_value() && request.range->offset == 14558 &&
               request.range->length == 13416;
      }));
  const auto second_target = penumbra::MediaTime::FromMilliseconds(2800);
  EXPECT_EQ(
      source
          ->ResolveSeek(second_target, SeekMode::kFast, FastSeekSnap::kPrevious)
          .decode_time,
      second_target);
  runner->PostTask(
      [&] { EXPECT_TRUE(source->UpdatePresentation(original).ok()); });
  environment.RunUntilIdle();
  EXPECT_EQ(
      source->ResolveSeek(target, SeekMode::kFast, FastSeekSnap::kPrevious)
          .decode_time,
      penumbra::MediaTime::Zero());
  manifest::Presentation changed = *original;
  manifest::Period first = *changed.periods.front();
  manifest::SwitchingSet video = *first.switching_sets.front();
  manifest::Track track = *video.tracks.front();
  auto* dash = std::get_if<manifest::DashTrackExtension>(&track.extension);
  ASSERT_NE(dash, nullptr);
  dash->base_urls = {"https://other.example/"};
  video.tracks.front() = manifest::Freeze(track);
  first.switching_sets.front() = manifest::Freeze(video);
  changed.periods.front() = manifest::Freeze(first);
  runner->PostTask([&] {
    EXPECT_TRUE(source
                    ->UpdatePresentation(
                        std::make_shared<const manifest::Presentation>(changed))
                    .ok());
  });
  environment.RunUntilIdle();
  EXPECT_EQ(
      source->ResolveSeek(target, SeekMode::kFast, FastSeekSnap::kPrevious)
          .decode_time,
      target);
  EXPECT_TRUE(
      std::ranges::any_of(transport->Requests(), [](const auto& request) {
        return request.url == "https://other.example/video.mp4";
      }));
  track = *original->periods.front()->switching_sets.front()->tracks.front();
  auto location = *track.segments.Location();
  location.uri = "different.mp4";
  track.segments =
      manifest::SegmentIndexProvider::Deferred(std::move(location));
  video.tracks.front() = manifest::Freeze(std::move(track));
  first.switching_sets.front() = manifest::Freeze(std::move(video));
  changed.periods.front() = manifest::Freeze(std::move(first));
  runner->PostTask([&] {
    EXPECT_TRUE(source
                    ->UpdatePresentation(
                        std::make_shared<const manifest::Presentation>(changed))
                    .ok());
  });
  environment.RunUntilIdle();
  EXPECT_EQ(
      source->ResolveSeek(target, SeekMode::kFast, FastSeekSnap::kPrevious)
          .decode_time,
      target);
  runner->PostTask(
      [&] { EXPECT_TRUE(source->UpdatePresentation(original).ok()); });
  environment.RunUntilIdle();
  EXPECT_EQ(
      source->ResolveSeek(target, SeekMode::kFast, FastSeekSnap::kPrevious)
          .decode_time,
      target);
  requests = transport->Requests();
  const auto init = std::ranges::find_if(requests, [](const auto& request) {
    return request.request_class == penumbra::RequestClass::kInit;
  });
  EXPECT_EQ(init, requests.end());
  const auto media = std::ranges::find_if(requests, [](const auto& request) {
    return request.request_class == penumbra::RequestClass::kMedia;
  });
  ASSERT_NE(media, requests.end());
  ASSERT_TRUE(media->range.has_value());
  EXPECT_EQ(media->range->offset, 1341U);
  EXPECT_EQ(media->range->length, 13217U);
  EXPECT_FALSE(sink->error.has_value());
  runner->PostTask([&source] { source->Close(); });
  environment.RunUntilIdle();
}

TEST(AdaptiveSourceTest, AppliesCmcdOptionsToSegmentRequests) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  config.fetch.max_media_requests_per_stream = 4;
  config.cmcd = CmcdOptions{.enabled = true, .query = true, .content_id = {}};
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  ASSERT_TRUE(transport->SetScript(penumbra::test::HttpScript{}).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();

  const auto requests = transport->Requests();
  ASSERT_GE(requests.size(), 2U);
  const auto session = requests[0].url.find("sid%3D%22");
  ASSERT_NE(session, std::string::npos);
  const auto id = requests[0].url.substr(session + 9, 32);
  EXPECT_EQ(id.size(), 32U);
  EXPECT_EQ(id.find_first_not_of("0123456789abcdef"), std::string::npos);
  EXPECT_NE(requests[0].url.find("br%3D1000%2Cd%3D4000%2Cot%3Dv%2Csf%3Dd"),
            std::string::npos);
  EXPECT_NE(requests[0].url.find("%2Cst%3Dv"), std::string::npos);
  EXPECT_NE(requests[1].url.find("sid%3D%22" + id + "%22"), std::string::npos);
  EXPECT_TRUE(requests[0].headers.empty());
}

TEST(AdaptiveSourceTest, CmcdDescribesContentStartupAndTopBitrate) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  config.cmcd =
      CmcdOptions{.enabled = true, .query = true, .content_id = "episode-1"};
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  ASSERT_TRUE(transport->SetScript(penumbra::test::HttpScript{}).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();

  const auto requests = transport->Requests();
  ASSERT_FALSE(requests.empty());
  for (const auto& request : requests) {
    EXPECT_NE(request.url.find("cid%3D%22episode-1%22"), std::string::npos)
        << request.url;
    EXPECT_NE(request.url.find("%2Csu"), std::string::npos) << request.url;
  }
  EXPECT_NE(requests[0].url.find("bl%3D0%2Cbr%3D1000"), std::string::npos)
      << requests[0].url;
  EXPECT_NE(requests[0].url.find("%2Ctb%3D1"), std::string::npos)
      << requests[0].url;
  EXPECT_EQ(requests[0].url.find("mtp"), std::string::npos);
}

std::vector<penumbra::HttpRequest> RunBufferedCmcdLoad(
    const std::shared_ptr<RecordingSink>& sink) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  config.buffer.forward_goal_ms = 20000;
  config.fetch.max_media_requests_per_stream = 4;
  config.cmcd = CmcdOptions{.enabled = true, .query = true, .content_id = {}};
  {
    manifest::Presentation presentation = *config.presentation;
    manifest::SwitchingSet set;
    set.id = manifest::SwitchingSetId("video");
    set.type = penumbra::StreamType::kVideo;
    set.tracks.push_back(MakeVideoTrack("m4s", 12));
    manifest::Period period;
    period.id = manifest::PeriodId("period");
    period.start = penumbra::MediaTime::Zero();
    period.duration = penumbra::TimeDelta::FromSeconds(48);
    period.switching_sets.push_back(manifest::Freeze(std::move(set)));
    presentation.duration = penumbra::TimeDelta::FromSeconds(48);
    presentation.periods.clear();
    presentation.periods.push_back(manifest::Freeze(std::move(period)));
    config.presentation =
        std::make_shared<const manifest::Presentation>(std::move(presentation));
  }
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  const std::vector<uint8_t> fixture = ReadFixture("fragmented_sidx.mp4");
  EXPECT_FALSE(fixture.empty());
  penumbra::test::HttpScript script;
  script.request_start = absl::Milliseconds(0);
  script.response_start = absl::Milliseconds(1);
  script.completion = absl::Milliseconds(2);
  penumbra::HttpChunk chunk;
  chunk.data = penumbra::SharedBytes::Adopt(fixture);
  chunk.arrival_time = absl::Milliseconds(2);
  script.chunks.push_back(std::move(chunk));
  EXPECT_TRUE(transport->SetScript(std::move(script)).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  EXPECT_TRUE(created.ok()) << created.status();
  if (!created.ok()) {
    return {};
  }
  auto source = std::move(*created);
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  transport->Pump();
  environment.RunUntilIdle();
  sink->position = penumbra::MediaTime::FromSeconds(1);
  runner->PostTask([&source] {
    source->RequestSamples(1, 1, std::numeric_limits<size_t>::max());
  });
  environment.RunUntilIdle();
  transport->Pump();
  environment.RunUntilIdle();

  return transport->Requests();
}

TEST(AdaptiveSourceTest, CmcdReportsBufferAndEndsStartupOnceBuffered) {
  const auto sink = std::make_shared<RecordingSink>();
  const auto requests = RunBufferedCmcdLoad(sink);
  ASSERT_GE(requests.size(), 6U);
  for (std::size_t i = 0; i < 4; ++i) {
    SCOPED_TRACE(requests[i].url);
    EXPECT_NE(requests[i].url.find("bl%3D0%2C"), std::string::npos);
    EXPECT_NE(requests[i].url.find("%2Csu%2C"), std::string::npos);
    EXPECT_EQ(requests[i].url.find("mtp%3D"), std::string::npos);
  }
  for (std::size_t i = 4; i < requests.size(); ++i) {
    SCOPED_TRACE(requests[i].url);
    EXPECT_NE(requests[i].url.find(i == 4 ? "bl%3D2100%2C" : "bl%3D1100%2C"),
              std::string::npos);
    EXPECT_NE(requests[i].url.find("mtp%3D"), std::string::npos);
    EXPECT_EQ(requests[i].url.find("%2Csu"), std::string::npos);
  }
}

TEST(AdaptiveSourceTest, CmcdReportsPlaybackRateAndDeadlineOnceTicketed) {
  struct Case {
    std::optional<double> rate;
    std::string pr;
    std::string dl;
  };
  const std::vector<Case> cases = {{2.0, "pr%3D2%2C", "dl%3D500%2C"},
                                   {0.5, "pr%3D0.5%2C", "dl%3D2200%2C"},
                                   {0.0, "pr%3D0%2C", ""},
                                   {1.0, "", "dl%3D1100%2C"},
                                   {std::nullopt, "", ""}};
  for (const Case& test : cases) {
    SCOPED_TRACE(test.pr + test.dl);
    const auto sink = std::make_shared<RecordingSink>();
    sink->rate = test.rate;
    const auto requests = RunBufferedCmcdLoad(sink);
    ASSERT_GE(requests.size(), 6U);
    for (std::size_t i = 0; i + 1 < requests.size(); ++i) {
      EXPECT_EQ(requests[i].url.find("pr%3D"), std::string::npos);
      EXPECT_EQ(requests[i].url.find("dl%3D"), std::string::npos);
    }
    const std::string& last = requests.back().url;
    SCOPED_TRACE(last);
    EXPECT_EQ(last.find("pr%3D") != std::string::npos, !test.pr.empty());
    EXPECT_TRUE(test.pr.empty() || last.find(test.pr) != std::string::npos);
    EXPECT_EQ(last.find("dl%3D") != std::string::npos, !test.dl.empty());
    EXPECT_TRUE(test.dl.empty() || last.find(test.dl) != std::string::npos);
  }
}

TEST(AdaptiveSourceTest, CmcdReportsBufferStarvationOnTheNextRequestOnly) {
  const auto sink = std::make_shared<RecordingSink>();
  sink->starved = true;
  const auto requests = RunBufferedCmcdLoad(sink);
  ASSERT_GE(requests.size(), 6U);
  std::size_t reported = 0;
  for (const auto& request : requests) {
    if (request.url.find("bs%2C") != std::string::npos) {
      ++reported;
    }
  }
  EXPECT_EQ(reported, 1U);
  EXPECT_NE(requests.back().url.find("bs%2C"), std::string::npos)
      << requests.back().url;
  EXPECT_FALSE(sink->starved);
}

TEST(AdaptiveSourceTest, InvalidCmcdContentIdFailsTheLoadBeforeAnyRequest) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  config.cmcd = CmcdOptions{
      .enabled = true, .query = false, .content_id = std::string(65, 'x')};
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  ASSERT_TRUE(transport->SetScript(penumbra::test::HttpScript{}).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  EXPECT_TRUE(transport->Requests().empty());
  EXPECT_TRUE(sink->error.has_value());
}

TEST(AdaptiveSourceTest, SnapshotStillConfiguresCmcdForDirectCallers) {
  base::TestTaskEnvironment environment;
  settings::Store store(settings::GetRegistry(), settings::Platform::kLinux);
  ASSERT_TRUE(store
                  .Set(settings::Layer::kIntegrator,
                       settings::kNetworkCmcdEnabled, true)
                  .ok());
  ASSERT_TRUE(store
                  .Set(settings::Layer::kIntegrator, settings::kNetworkCmcdMode,
                       settings::NetworkCmcdMode::kQuery)
                  .ok());
  AdaptiveSourceConfig config = MakeConfig(environment);
  config.settings = store.TakeSnapshot();
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  ASSERT_TRUE(transport->SetScript(penumbra::test::HttpScript{}).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  const auto requests = transport->Requests();
  ASSERT_FALSE(requests.empty());
  EXPECT_NE(requests.front().url.find("CMCD="), std::string::npos);
}

TEST(AdaptiveSourceTest, CmcdOptionsDoNotOverrideRecoveryConfiguration) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  config.cmcd = CmcdOptions{.enabled = true, .query = false, .content_id = {}};
  config.recovery.backoff.max_attempts = -1;
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  ASSERT_TRUE(transport->SetScript(penumbra::test::HttpScript{}).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  EXPECT_TRUE(transport->Requests().empty());
}

TEST(AdaptiveSourceTest, HlsPackedAudioExtensionsDeliverTimestampedSamples) {
  struct AudioCase {
    std::string uri;
    std::vector<uint8_t> frame;
    penumbra::CodecId codec;
    int64_t duration;
  };
  const std::vector<AudioCase> cases = {
      {.uri = "https://cdn.example/segment.AAC?token=1",
       .frame = AdtsFrame(),
       .codec = penumbra::CodecId::kAac,
       .duration = 1024},
      {.uri = "https://cdn.example/segment.mp3",
       .frame = Mp3Frame(),
       .codec = penumbra::CodecId::kMp3,
       .duration = 1152},
      {.uri = "https://cdn.example/segment.ac3",
       .frame = Ac3Frame(),
       .codec = penumbra::CodecId::kAc3,
       .duration = 1536},
      {.uri = "https://cdn.example/segment.ec3",
       .frame = Eac3Frame(),
       .codec = penumbra::CodecId::kEac3,
       .duration = 256},
  };
  for (const AudioCase& audio_case : cases) {
    SCOPED_TRACE(audio_case.uri);
    base::TestTaskEnvironment environment;
    AdaptiveSourceConfig config =
        MakeHlsAudioConfig(environment, audio_case.uri);
    std::vector<uint8_t> bytes = PackedTimestampTag(900000);
    Append(bytes, audio_case.frame);
    Append(bytes, audio_case.frame);
    auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
    penumbra::test::HttpScript script;
    script.request_start = absl::Milliseconds(0);
    script.response_start = absl::Milliseconds(1);
    script.completion = absl::Milliseconds(2);
    penumbra::HttpChunk chunk;
    chunk.data = penumbra::SharedBytes::Adopt(std::move(bytes));
    chunk.arrival_time = absl::Milliseconds(2);
    script.chunks.push_back(std::move(chunk));
    ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
    config.transport = transport;
    const auto runner = config.runner;
    auto created = AdaptiveSource::Create(std::move(config));
    ASSERT_TRUE(created.ok()) << created.status();
    auto source = std::move(*created);
    auto sink = std::make_shared<RecordingSink>();
    runner->PostTask([&source, sink] { source->Open(sink); });
    environment.RunUntilIdle();
    transport->Pump();
    environment.RunUntilIdle();

    ASSERT_TRUE(sink->opened);
    ASSERT_EQ(sink->description.streams.size(), 1U);
    EXPECT_EQ(sink->description.streams.front().info.codec, audio_case.codec);
    runner->PostTask([&source] {
      source->RequestSamples(1, 2, std::numeric_limits<size_t>::max());
    });
    environment.RunUntilIdle();
    ASSERT_EQ(sink->samples.size(), 2U);
    EXPECT_EQ(sink->samples.front().track_id, 2U);
    EXPECT_EQ(sink->samples.front().pts.value, 0);
    EXPECT_EQ(sink->samples.front().dts.value, 0);
    EXPECT_EQ(sink->samples.front().duration.value, audio_case.duration);
    EXPECT_EQ(sink->samples.front().data.size(), audio_case.frame.size());
    EXPECT_FALSE(sink->error.has_value());
  }
}

TEST(AdaptiveSourceTest, HlsPackedAudioProbesUnknownExtensionAfterId3) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeHlsAudioConfig(
      environment, "https://cdn.example/segment.bin?token=1");
  std::vector<uint8_t> bytes = PackedTimestampTag(900000);
  Append(bytes, AdtsFrame());
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  penumbra::test::HttpScript script;
  script.request_start = absl::Milliseconds(0);
  script.response_start = absl::Milliseconds(1);
  script.completion = absl::Milliseconds(2);
  penumbra::HttpChunk chunk;
  chunk.data = penumbra::SharedBytes::Adopt(std::move(bytes));
  chunk.arrival_time = absl::Milliseconds(2);
  script.chunks.push_back(std::move(chunk));
  ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
  config.transport = transport;
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  transport->Pump();
  environment.RunUntilIdle();

  ASSERT_TRUE(sink->opened);
  ASSERT_EQ(sink->description.streams.size(), 1U);
  EXPECT_EQ(sink->description.streams.front().info.codec,
            penumbra::CodecId::kAac);
  runner->PostTask([&source] {
    source->RequestSamples(1, 2, std::numeric_limits<size_t>::max());
  });
  environment.RunUntilIdle();
  ASSERT_EQ(sink->samples.size(), 1U);
  EXPECT_EQ(sink->samples.front().pts.value, 0);
  EXPECT_EQ(sink->samples.front().duration.value, 1024);
  EXPECT_FALSE(sink->error.has_value());
}

struct PackedAudioPlayback {
  base::TestTaskEnvironment environment;
  std::shared_ptr<SegmentBodyTransport> transport =
      std::make_shared<SegmentBodyTransport>();
  std::shared_ptr<base::SequencedTaskRunner> runner;
  std::unique_ptr<AdaptiveSource> source;
  std::shared_ptr<RecordingSink> sink = std::make_shared<RecordingSink>();

  void Start(const std::string& manifest_url, const std::string& body) {
    AdaptiveSourceConfig config = MakeConfig(environment);
    manifest::HlsParserOptions options;
    options.base_uri = manifest_url;
    auto parsed = manifest::ParseHlsPlaylist(body, options);
    ASSERT_TRUE(parsed.ok()) << parsed.status();
    config.presentation =
        std::make_shared<const manifest::Presentation>(std::move(*parsed));
    config.manifest_url = manifest_url;
    config.transport = transport;
    runner = config.runner;
    auto created = AdaptiveSource::Create(std::move(config));
    ASSERT_TRUE(created.ok()) << created.status();
    source = std::move(*created);
    runner->PostTask([this] { source->Open(sink); });
    environment.RunUntilIdle();
    Settle();
  }

  void StartMaster(const std::string& master_url, const std::string& master,
                   const std::string& media_url, const std::string& media,
                   std::shared_ptr<penumbra::EvidenceRecorder> evidence) {
    manifest::HlsParserOptions options;
    options.base_uri = master_url;
    auto parsed = manifest::ParseHlsPlaylist(master, options);
    ASSERT_TRUE(parsed.ok()) << parsed.status();
    manifest::HlsParserOptions media_options;
    media_options.base_uri = media_url;
    auto playlist = manifest::ParseHlsMediaPlaylist(media, media_options);
    ASSERT_TRUE(playlist.ok()) << playlist.status();
    manifest::Presentation presentation = std::move(*parsed);
    presentation.type = manifest::PresentationType::kStatic;
    presentation.live.reset();
    presentation.duration = playlist->index->End() - playlist->index->Start();
    manifest::Period period = *presentation.periods.front();
    period.duration = presentation.duration;
    for (auto& immutable_set : period.switching_sets) {
      manifest::SwitchingSet set = *immutable_set;
      for (auto& immutable_track : set.tracks) {
        manifest::Track track = *immutable_track;
        track.segments =
            manifest::SegmentIndexProvider::Resolved(playlist->index);
        immutable_track = manifest::Freeze(std::move(track));
      }
      immutable_set = manifest::Freeze(std::move(set));
    }
    presentation.periods.clear();
    presentation.periods.push_back(manifest::Freeze(std::move(period)));
    AdaptiveSourceConfig config = MakeConfig(environment);
    config.presentation =
        std::make_shared<const manifest::Presentation>(std::move(presentation));
    config.manifest_url = master_url;
    config.transport = transport;
    config.evidence = std::move(evidence);
    runner = config.runner;
    auto created = AdaptiveSource::Create(std::move(config));
    ASSERT_TRUE(created.ok()) << created.status();
    source = std::move(*created);
    runner->PostTask([this] { source->Open(sink); });
    environment.RunUntilIdle();
    Settle();
  }

  void Settle() {
    for (int round = 0; round < 6; ++round) {
      transport->Pump();
      environment.RunUntilIdle();
    }
  }

  void Request(uint32_t track_id) {
    for (int round = 0; round < 6; ++round) {
      runner->PostTask([this, track_id] {
        source->RequestSamples(1, track_id, std::numeric_limits<size_t>::max());
      });
      environment.RunUntilIdle();
      Settle();
    }
  }

  void Close() {
    runner->PostTask([this] { source->Close(); });
    environment.RunUntilIdle();
  }
};

constexpr std::string_view kPackedAudioPlaylist =
    "#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:4\n"
    "#EXT-X-MEDIA-SEQUENCE:0\n#EXT-X-PLAYLIST-TYPE:VOD\n"
    "#EXTINF:4,\nseg0.aac\n#EXTINF:4,\nseg1.aac\n#EXT-X-ENDLIST\n";

void ExpectPackedAudioOnly(const PackedAudioPlayback& playback) {
  ASSERT_TRUE(playback.sink->opened);
  ASSERT_EQ(playback.sink->description.streams.size(), 1U);
  EXPECT_EQ(playback.sink->description.streams.front().info.type(),
            penumbra::StreamType::kAudio);
  EXPECT_EQ(playback.sink->description.streams.front().info.codec,
            penumbra::CodecId::kAac);
  ASSERT_EQ(playback.sink->samples.size(), 4U);
  for (const penumbra::EncodedSample& sample : playback.sink->samples) {
    EXPECT_EQ(sample.track_id, 2U);
  }
  EXPECT_EQ(
      playback.sink->samples[1].pts.value - playback.sink->samples[0].pts.value,
      1024);
  EXPECT_EQ(
      playback.sink->samples[2].pts.value - playback.sink->samples[0].pts.value,
      44100);
  ASSERT_FALSE(playback.sink->ended_tracks.empty());
  EXPECT_EQ(playback.sink->ended_tracks.front(), 2U);
  EXPECT_EQ(std::ranges::find(playback.sink->ended_tracks, 1U),
            playback.sink->ended_tracks.end());
  EXPECT_FALSE(playback.sink->error.has_value());
}

TEST(AdaptiveSourceTest, HlsStandalonePackedAudioPlaylistPlaysAcrossRollover) {
  const uint64_t wrap = uint64_t{1} << 33;
  PackedAudioPlayback playback;
  playback.transport->bodies["https://cdn.example/audio.m3u8"] =
      std::vector<uint8_t>(kPackedAudioPlaylist.begin(),
                           kPackedAudioPlaylist.end());
  playback.transport->bodies["https://cdn.example/seg0.aac"] =
      PackedAdtsSegment(wrap - 45000, 2);
  playback.transport->bodies["https://cdn.example/seg1.aac"] =
      PackedAdtsSegment(45000, 2);
  playback.Start("https://cdn.example/audio.m3u8",
                 std::string(kPackedAudioPlaylist));
  playback.Request(2);
  ExpectPackedAudioOnly(playback);
  playback.Close();
}

TEST(AdaptiveSourceTest, HlsPackedAudioRenditionStaysAlignedWithTsVideo) {
  constexpr std::string_view master =
      "#EXTM3U\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aud\",NAME=\"en\",LANGUAGE=\"en\","
      "DEFAULT=YES,AUTOSELECT=YES,URI=\"audio.m3u8\"\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=300000,RESOLUTION=96x64,"
      "CODECS=\"avc1.42c00a,mp4a.40.2\",AUDIO=\"aud\"\nvideo.m3u8\n";
  constexpr std::string_view video_playlist =
      "#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:1\n"
      "#EXT-X-MEDIA-SEQUENCE:0\n#EXT-X-PLAYLIST-TYPE:VOD\n"
      "#EXTINF:0.64,\nv0.ts\n#EXTINF:0.64,\nv1.ts\n#EXT-X-ENDLIST\n";
  constexpr std::string_view audio_playlist =
      "#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:1\n"
      "#EXT-X-MEDIA-SEQUENCE:0\n#EXT-X-PLAYLIST-TYPE:VOD\n"
      "#EXTINF:0.64,\na0.aac\n#EXTINF:0.64,\na1.aac\n#EXT-X-ENDLIST\n";
  constexpr uint64_t kVideoStart = 900'000;
  constexpr uint64_t kAudioSkewTicks = 1'800;
  constexpr uint64_t kSegmentTicks = 57'600;
  constexpr size_t kSegments = 2;
  PackedAudioPlayback playback;
  for (size_t segment = 0; segment < kSegments; ++segment) {
    const std::string index = std::to_string(segment);
    auto video = ReadFixture("hls_packed_video_" + index + ".ts");
    const auto audio = ReadFixture("hls_packed_audio_" + index + ".aac");
    ASSERT_FALSE(video.empty());
    ASSERT_FALSE(audio.empty());
    auto packed = PackedTimestampTag(kVideoStart + (segment * kSegmentTicks) +
                                     kAudioSkewTicks);
    Append(packed, audio);
    playback.transport->bodies["https://cdn.example/v" + index + ".ts"] =
        std::move(video);
    playback.transport->bodies["https://cdn.example/a" + index + ".aac"] =
        std::move(packed);
  }
  playback.transport->bodies["https://cdn.example/video.m3u8"] =
      std::vector<uint8_t>(video_playlist.begin(), video_playlist.end());
  playback.transport->bodies["https://cdn.example/audio.m3u8"] =
      std::vector<uint8_t>(audio_playlist.begin(), audio_playlist.end());
  playback.Start("https://cdn.example/master.m3u8", std::string(master));
  ASSERT_TRUE(playback.sink->opened);
  ASSERT_FALSE(playback.sink->error.has_value());
  playback.Request(1);
  playback.Request(2);

  std::vector<int64_t> video_us;
  std::vector<int64_t> audio_us;
  for (const penumbra::EncodedSample& sample : playback.sink->samples) {
    const auto time =
        penumbra::ToMediaTime(sample.pts, penumbra::Rounding::kNearest);
    ASSERT_TRUE(time.has_value());
    if (sample.track_id == 1) {
      video_us.push_back(time->InMicroseconds());
    } else if (sample.track_id == 2) {
      audio_us.push_back(time->InMicroseconds());
    }
  }
  constexpr size_t kVideoFramesPerSegment = 16;
  constexpr size_t kAudioFramesPerSegment = 30;
  constexpr int64_t kSkewUs = 20'000;
  ASSERT_EQ(video_us.size(), kSegments * kVideoFramesPerSegment);
  ASSERT_EQ(audio_us.size(), kSegments * kAudioFramesPerSegment);
  for (size_t index = 0; index < video_us.size(); ++index) {
    SCOPED_TRACE(index);
    EXPECT_EQ(video_us[index], static_cast<int64_t>(index) * 40'000);
  }
  for (size_t index = 0; index < audio_us.size(); ++index) {
    SCOPED_TRACE(index);
    const int64_t elapsed_us =
        (static_cast<int64_t>(index) * 1'024 * 1'000'000 + 24'000) / 48'000;
    const int64_t timestamp_error = audio_us[index] - (kSkewUs + elapsed_us);
    EXPECT_GE(timestamp_error, -1);
    EXPECT_LE(timestamp_error, 1);
  }
  for (size_t segment = 0; segment < kSegments; ++segment) {
    SCOPED_TRACE(segment);
    const int64_t video_start = video_us[segment * kVideoFramesPerSegment];
    const int64_t audio_start = audio_us[segment * kAudioFramesPerSegment];
    EXPECT_EQ(audio_start - video_start, kSkewUs);
  }
  EXPECT_NE(std::ranges::find(playback.sink->ended_tracks, 1U),
            playback.sink->ended_tracks.end());
  EXPECT_NE(std::ranges::find(playback.sink->ended_tracks, 2U),
            playback.sink->ended_tracks.end());
  EXPECT_FALSE(playback.sink->error.has_value());
  playback.Close();
}

TEST(AdaptiveSourceTest, HlsPackedAudioRenditionSeeksToItsPlaylistTime) {
  constexpr std::string_view master =
      "#EXTM3U\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aud\",NAME=\"en\",LANGUAGE=\"en\","
      "DEFAULT=YES,AUTOSELECT=YES,URI=\"audio.m3u8\"\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=300000,RESOLUTION=160x90,"
      "CODECS=\"avc1.42c00a,mp4a.40.2\",AUDIO=\"aud\"\nvideo.m3u8\n";
  constexpr std::string_view video_playlist =
      "#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:4\n"
      "#EXT-X-MEDIA-SEQUENCE:0\n#EXT-X-PLAYLIST-TYPE:VOD\n"
      "#EXTINF:4,\nv0.ts\n#EXTINF:4,\nv1.ts\n#EXTINF:4,\nv2.ts\n"
      "#EXT-X-ENDLIST\n";
  constexpr std::string_view audio_playlist =
      "#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:4\n"
      "#EXT-X-MEDIA-SEQUENCE:0\n#EXT-X-PLAYLIST-TYPE:VOD\n"
      "#EXTINF:4,\na0.aac\n#EXTINF:4,\na1.aac\n#EXTINF:4,\na2.aac\n"
      "#EXT-X-ENDLIST\n";
  constexpr uint64_t kVideoStart = 900000;
  constexpr uint64_t kSegmentTicks = uint64_t{4} * 90000;
  PackedAudioPlayback playback;
  for (uint64_t segment = 0; segment < 3; ++segment) {
    umbra::demux::test::SyntheticSpec spec;
    spec.frames = 100;
    spec.audio = false;
    spec.start = kVideoStart + (segment * kSegmentTicks);
    playback.transport
        ->bodies["https://cdn.example/v" + std::to_string(segment) + ".ts"] =
        umbra::demux::test::Flatten(
            umbra::demux::test::BuildSynthetic(spec).packets);
    playback.transport
        ->bodies["https://cdn.example/a" + std::to_string(segment) + ".aac"] =
        PackedAdtsSegment(spec.start, 2);
  }
  playback.transport->bodies["https://cdn.example/video.m3u8"] =
      std::vector<uint8_t>(video_playlist.begin(), video_playlist.end());
  playback.transport->bodies["https://cdn.example/audio.m3u8"] =
      std::vector<uint8_t>(audio_playlist.begin(), audio_playlist.end());
  playback.Start("https://cdn.example/master.m3u8", std::string(master));
  ASSERT_TRUE(playback.sink->opened);
  ASSERT_FALSE(playback.sink->error.has_value());

  playback.sink->samples.clear();
  playback.transport->urls.clear();
  playback.runner->PostTask([&playback] {
    playback.source->Seek(1, penumbra::MediaTime::FromSeconds(8));
  });
  playback.environment.RunUntilIdle();
  playback.Settle();
  playback.Request(1);
  playback.Request(2);

  const auto requested = [&playback](const std::string& url) {
    return std::find(playback.transport->urls.begin(),
                     playback.transport->urls.end(),
                     url) != playback.transport->urls.end();
  };
  EXPECT_TRUE(requested("https://cdn.example/a2.aac"));
  EXPECT_FALSE(requested("https://cdn.example/a0.aac"));
  EXPECT_FALSE(requested("https://cdn.example/a1.aac"));
  std::vector<int64_t> video_us;
  std::vector<int64_t> audio_us;
  for (const penumbra::EncodedSample& sample : playback.sink->samples) {
    const penumbra::Timestamp& stamp =
        sample.dts.is_known() ? sample.dts : sample.pts;
    const auto time =
        penumbra::ToMediaTime(stamp, penumbra::Rounding::kNearest);
    ASSERT_TRUE(time.has_value());
    if (sample.track_id == 1) {
      video_us.push_back(time->InMicroseconds());
    } else if (sample.track_id == 2) {
      audio_us.push_back(time->InMicroseconds());
    }
  }
  ASSERT_FALSE(video_us.empty());
  ASSERT_FALSE(audio_us.empty());
  EXPECT_EQ(video_us.front(), 8'000'000);
  EXPECT_EQ(audio_us.front(), 8'000'000);
  EXPECT_FALSE(playback.sink->error.has_value());
  playback.Close();
}

TEST(AdaptiveSourceTest, HlsSeekBeyondTheEndOfTheAudioRenditionEndsAudio) {
  constexpr std::string_view master =
      "#EXTM3U\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aud\",NAME=\"en\",LANGUAGE=\"en\","
      "DEFAULT=YES,AUTOSELECT=YES,URI=\"audio.m3u8\"\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=300000,RESOLUTION=160x90,"
      "CODECS=\"avc1.42c00a,mp4a.40.2\",AUDIO=\"aud\"\nvideo.m3u8\n";
  constexpr std::string_view video_playlist =
      "#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:4\n"
      "#EXT-X-MEDIA-SEQUENCE:0\n#EXT-X-PLAYLIST-TYPE:VOD\n"
      "#EXTINF:4,\nv0.ts\n#EXTINF:4,\nv1.ts\n#EXTINF:4,\nv2.ts\n"
      "#EXT-X-ENDLIST\n";
  constexpr std::string_view audio_playlist =
      "#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:4\n"
      "#EXT-X-MEDIA-SEQUENCE:0\n#EXT-X-PLAYLIST-TYPE:VOD\n"
      "#EXTINF:4,\na0.aac\n#EXTINF:3,\na1.aac\n#EXT-X-ENDLIST\n";
  constexpr uint64_t kVideoStart = 900000;
  constexpr uint64_t kSegmentTicks = uint64_t{4} * 90000;
  PackedAudioPlayback playback;
  for (uint64_t segment = 0; segment < 3; ++segment) {
    umbra::demux::test::SyntheticSpec spec;
    spec.frames = 100;
    spec.audio = false;
    spec.start = kVideoStart + (segment * kSegmentTicks);
    playback.transport
        ->bodies["https://cdn.example/v" + std::to_string(segment) + ".ts"] =
        umbra::demux::test::Flatten(
            umbra::demux::test::BuildSynthetic(spec).packets);
    playback.transport
        ->bodies["https://cdn.example/a" + std::to_string(segment) + ".aac"] =
        PackedAdtsSegment(spec.start, 2);
  }
  playback.transport->bodies["https://cdn.example/video.m3u8"] =
      std::vector<uint8_t>(video_playlist.begin(), video_playlist.end());
  playback.transport->bodies["https://cdn.example/audio.m3u8"] =
      std::vector<uint8_t>(audio_playlist.begin(), audio_playlist.end());
  playback.Start("https://cdn.example/master.m3u8", std::string(master));
  ASSERT_TRUE(playback.sink->opened);
  ASSERT_FALSE(playback.sink->error.has_value());

  playback.sink->samples.clear();
  playback.sink->ended_tracks.clear();
  playback.transport->urls.clear();
  playback.runner->PostTask([&playback] {
    playback.source->Seek(1, penumbra::MediaTime::FromSeconds(9));
  });
  playback.environment.RunUntilIdle();
  playback.Settle();
  playback.Request(1);
  playback.Request(2);

  EXPECT_EQ(std::ranges::count(playback.sink->ended_tracks, 1U), 1);
  EXPECT_EQ(std::ranges::count(playback.sink->ended_tracks, 2U), 1);
  EXPECT_EQ(std::ranges::count(playback.sink->sample_track_ids, 1U), 100);
  EXPECT_EQ(std::ranges::count(playback.sink->sample_track_ids, 2U), 0);
  EXPECT_FALSE(std::ranges::any_of(
      playback.transport->urls,
      [](const std::string& url) { return url.ends_with(".aac"); }));
  EXPECT_FALSE(playback.sink->error.has_value());
  playback.Close();
}

TEST(AdaptiveSourceTest, HlsAudioOnlyVariantOfAMasterPlaylistPlays) {
  constexpr std::string_view master =
      "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=10000000,RESOLUTION=1920x1080,"
      "CODECS=\"avc1.42001e,mp4a.40.2\"\nvideo.m3u8\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=64000,CODECS=\"mp4a.40.2\"\n"
      "audio.m3u8\n";
  const uint64_t wrap = uint64_t{1} << 33;
  PackedAudioPlayback playback;
  playback.transport->bodies["https://cdn.example/audio.m3u8"] =
      std::vector<uint8_t>(kPackedAudioPlaylist.begin(),
                           kPackedAudioPlaylist.end());
  playback.transport->bodies["https://cdn.example/seg0.aac"] =
      PackedAdtsSegment(wrap - 45000, 2);
  playback.transport->bodies["https://cdn.example/seg1.aac"] =
      PackedAdtsSegment(45000, 2);
  auto evidence = std::make_shared<EvidenceCollector>();
  playback.StartMaster("https://cdn.example/master.m3u8", std::string(master),
                       "https://cdn.example/audio.m3u8",
                       std::string(kPackedAudioPlaylist), evidence);
  playback.Request(2);
  ExpectPackedAudioOnly(playback);
  const auto& description = playback.sink->description;
  EXPECT_TRUE(description.audio_tracks.empty());
  ASSERT_EQ(description.video_tracks.size(), 2U);
  EXPECT_TRUE(description.video_tracks.at(1).selected);
  const auto records = evidence->Renditions();
  ASSERT_EQ(records.size(), 1U);
  const auto& record = records.front();
  EXPECT_EQ(record.ticket, 1U);
  EXPECT_EQ(record.track_id, 2U);
  EXPECT_EQ(record.count, 1);
  EXPECT_EQ(record.value, 64000);
  ASSERT_FALSE(playback.sink->samples.empty());
  EXPECT_EQ(record.media_time_us, SamplePtsUs(playback.sink->samples.front()));
  playback.Close();
}

TEST(AdaptiveSourceTest, HlsPackedEac3DependentFramesArriveAsOneAccessUnit) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config =
      MakeHlsAudioConfig(environment, "https://cdn.example/segment.ec3");
  std::vector<uint8_t> bytes = PackedTimestampTag(0);
  for (int unit = 0; unit < 2; ++unit) {
    Append(bytes, Eac3Frame());
    Append(bytes, {0x0b, 0x77, 0x40, 0x03, 0x00, 0x58, 0x00, 0x00});
  }
  auto transport = std::make_shared<SegmentBodyTransport>();
  transport->bodies["https://cdn.example/segment.ec3"] = std::move(bytes);
  config.transport = transport;
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  for (int round = 0; round < 4; ++round) {
    transport->Pump();
    environment.RunUntilIdle();
  }
  ASSERT_TRUE(sink->opened);
  runner->PostTask([&source] {
    source->RequestSamples(1, 2, std::numeric_limits<size_t>::max());
  });
  environment.RunUntilIdle();
  ASSERT_EQ(sink->samples.size(), 2U);
  EXPECT_EQ(sink->samples[0].data.size(), 16U);
  EXPECT_EQ(sink->samples[1].pts.value - sink->samples[0].pts.value, 256);
  EXPECT_FALSE(sink->error.has_value());
  runner->PostTask([&source] { source->Close(); });
  environment.RunUntilIdle();
}

TEST(AdaptiveSourceTest, AudioSelectionLeavesTheVideoRenditionSelected) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  manifest::Period period = *presentation.periods.front();
  manifest::SwitchingSet english;
  english.id = manifest::SwitchingSetId("audio-en");
  english.type = penumbra::StreamType::kAudio;
  english.language = "en";
  english.label = "English";
  english.roles = {manifest::Role::kMain};
  english.tracks.push_back(MakeAudioTrack("audio-en"));
  manifest::SwitchingSet spanish;
  spanish.id = manifest::SwitchingSetId("audio-es");
  spanish.type = penumbra::StreamType::kAudio;
  spanish.language = "es";
  spanish.label = "Spanish";
  spanish.roles = {manifest::Role::kAlternate};
  spanish.tracks.push_back(MakeAudioTrack("audio-es"));
  period.switching_sets.push_back(manifest::Freeze(std::move(english)));
  period.switching_sets.push_back(manifest::Freeze(std::move(spanish)));
  presentation.periods.front() = manifest::Freeze(std::move(period));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  const auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  ASSERT_EQ(source->SelectedAudioTrackId(), "audio-en");
  ASSERT_EQ(source->SelectedVideoTrackId(), "video");
  runner->PostTask(
      [&source] { EXPECT_TRUE(source->SelectAudioTrack("audio-es")); });
  environment.RunUntilIdle();
  EXPECT_EQ(source->SelectedAudioTrackId(), "audio-es");
  EXPECT_EQ(source->SelectedVideoTrackId(), "video");
}

TEST(AdaptiveSourceTest, DashSeekSelectsPeriodTracksAndPreservesAudioRole) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  presentation.duration = penumbra::TimeDelta::FromSeconds(16);
  manifest::Period first;
  first.id = manifest::PeriodId("first");
  first.start = penumbra::MediaTime::Zero();
  first.duration = penumbra::TimeDelta::FromSeconds(4);
  manifest::SwitchingSet first_video;
  first_video.id = manifest::SwitchingSetId("video");
  first_video.type = penumbra::StreamType::kVideo;
  first_video.tracks.push_back(
      MakeTrackAt("video-first", penumbra::StreamType::kVideo, 0,
                  "https://cdn.example/first-video.m4s"));
  manifest::SwitchingSet first_english;
  first_english.id = manifest::SwitchingSetId("english");
  first_english.type = penumbra::StreamType::kAudio;
  first_english.language = "en";
  first_english.roles = {manifest::Role::kMain};
  first_english.tracks.push_back(
      MakeTrackAt("audio-en-first", penumbra::StreamType::kAudio, 0,
                  "https://cdn.example/first-english.m4s"));
  manifest::SwitchingSet first_spanish;
  first_spanish.id = manifest::SwitchingSetId("spanish");
  first_spanish.type = penumbra::StreamType::kAudio;
  first_spanish.language = "es";
  first_spanish.roles = {manifest::Role::kAlternate};
  first_spanish.tracks.push_back(
      MakeTrackAt("audio-es-first", penumbra::StreamType::kAudio, 0,
                  "https://cdn.example/first-spanish.m4s"));
  first.switching_sets.push_back(manifest::Freeze(std::move(first_video)));
  first.switching_sets.push_back(manifest::Freeze(std::move(first_english)));
  first.switching_sets.push_back(manifest::Freeze(std::move(first_spanish)));

  manifest::Period second;
  second.id = manifest::PeriodId("second");
  second.start = penumbra::MediaTime::FromSeconds(4);
  second.duration = penumbra::TimeDelta::FromSeconds(4);
  manifest::SwitchingSet second_video;
  second_video.id = manifest::SwitchingSetId("video");
  second_video.type = penumbra::StreamType::kVideo;
  second_video.tracks.push_back(
      MakeTrackAt("video-second", penumbra::StreamType::kVideo, 4,
                  "https://cdn.example/second-video.m4s"));
  manifest::SwitchingSet second_english;
  second_english.id = manifest::SwitchingSetId("english");
  second_english.type = penumbra::StreamType::kAudio;
  second_english.language = "en";
  second_english.roles = {manifest::Role::kMain};
  second_english.tracks.push_back(
      MakeTrackAt("audio-en-second", penumbra::StreamType::kAudio, 4,
                  "https://cdn.example/second-english.m4s"));
  manifest::SwitchingSet second_spanish;
  second_spanish.id = manifest::SwitchingSetId("spanish");
  second_spanish.type = penumbra::StreamType::kAudio;
  second_spanish.language = "ES";
  second_spanish.roles = {manifest::Role::kAlternate};
  second_spanish.tracks.push_back(
      MakeTrackAt("audio-es-second", penumbra::StreamType::kAudio, 4,
                  "https://cdn.example/second-spanish.m4s"));
  second.switching_sets.push_back(manifest::Freeze(std::move(second_video)));
  second.switching_sets.push_back(manifest::Freeze(std::move(second_english)));
  second.switching_sets.push_back(manifest::Freeze(std::move(second_spanish)));
  manifest::Period third;
  third.id = manifest::PeriodId("third");
  third.start = penumbra::MediaTime::FromSeconds(8);
  third.duration = penumbra::TimeDelta::FromSeconds(4);
  manifest::SwitchingSet third_video;
  third_video.id = manifest::SwitchingSetId("video");
  third_video.type = penumbra::StreamType::kVideo;
  third_video.tracks.push_back(
      MakeTrackAt("video-third", penumbra::StreamType::kVideo, 8,
                  "https://cdn.example/third-video.m4s"));
  third.switching_sets.push_back(manifest::Freeze(std::move(third_video)));
  manifest::SwitchingSet third_english;
  third_english.id = manifest::SwitchingSetId("english-third");
  third_english.type = penumbra::StreamType::kAudio;
  third_english.language = "en";
  third_english.roles = {manifest::Role::kMain};
  third_english.tracks.push_back(
      MakeTrackAt("audio-en-third", penumbra::StreamType::kAudio, 8,
                  "https://cdn.example/third-english.m4s"));
  manifest::SwitchingSet third_spanish;
  third_spanish.id = manifest::SwitchingSetId("spanish-third");
  third_spanish.type = penumbra::StreamType::kAudio;
  third_spanish.language = "ES";
  third_spanish.roles = {manifest::Role::kMain};
  third_spanish.tracks.push_back(
      MakeTrackAt("audio-es-third", penumbra::StreamType::kAudio, 8,
                  "https://cdn.example/third-spanish.m4s"));
  third.switching_sets.push_back(manifest::Freeze(std::move(third_english)));
  third.switching_sets.push_back(manifest::Freeze(std::move(third_spanish)));
  manifest::Period fourth;
  fourth.id = manifest::PeriodId("fourth");
  fourth.start = penumbra::MediaTime::FromSeconds(12);
  fourth.duration = penumbra::TimeDelta::FromSeconds(4);
  manifest::SwitchingSet fourth_video;
  fourth_video.id = manifest::SwitchingSetId("video");
  fourth_video.type = penumbra::StreamType::kVideo;
  fourth_video.tracks.push_back(
      MakeTrackAt("video-fourth", penumbra::StreamType::kVideo, 12,
                  "https://cdn.example/fourth-video.m4s"));
  fourth.switching_sets.push_back(manifest::Freeze(std::move(fourth_video)));
  presentation.periods = {
      manifest::Freeze(std::move(first)), manifest::Freeze(std::move(second)),
      manifest::Freeze(std::move(third)), manifest::Freeze(std::move(fourth))};
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  config.initial_audio_track = manifest::TrackId("audio-es-first");
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  penumbra::test::HttpScript script;
  script.request_start = absl::Seconds(10);
  script.response_start = absl::Seconds(11);
  script.completion = absl::Seconds(12);
  ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
  config.transport = transport;

  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  const auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  ASSERT_EQ(source->SelectedVideoTrackId(), "video-first");
  ASSERT_EQ(source->SelectedAudioTrackId(), "audio-es-first");

  runner->PostTask(
      [&source] { source->Seek(1, penumbra::MediaTime::FromSeconds(4)); });
  environment.RunUntilIdle();
  EXPECT_EQ(source->SelectedVideoTrackId(), "video-second");
  EXPECT_EQ(source->SelectedAudioTrackId(), "audio-es-second");

  runner->PostTask(
      [&source] { source->Seek(2, penumbra::MediaTime::FromSeconds(8)); });
  environment.RunUntilIdle();
  EXPECT_EQ(source->SelectedVideoTrackId(), "video-third");
  EXPECT_EQ(source->SelectedAudioTrackId(), "audio-es-third");
  runner->PostTask(
      [&source] { source->Seek(3, penumbra::MediaTime::FromSeconds(12)); });
  environment.RunUntilIdle();
  EXPECT_EQ(source->SelectedVideoTrackId(), "video-fourth");
  EXPECT_TRUE(source->SelectedAudioTrackId().empty());
  runner->PostTask(
      [&source] { source->Seek(4, penumbra::MediaTime::FromSeconds(4)); });
  environment.RunUntilIdle();
  EXPECT_EQ(source->SelectedAudioTrackId(), "audio-es-second");

  runner->PostTask([&source] { source->Seek(5, penumbra::MediaTime::Zero()); });
  environment.RunUntilIdle();
  EXPECT_EQ(source->SelectedVideoTrackId(), "video-first");
  EXPECT_EQ(source->SelectedAudioTrackId(), "audio-es-first");
  source->Close();
}

TEST(AdaptiveSourceTest, DashSeekAudioFallbackPrefersMatchingSetIdentity) {
  struct Case {
    manifest::Role first_role;
    const char* second_id;
    const char* second_language;
    const char* expected;
  };
  const std::vector<Case> cases = {
      {manifest::Role::kMain, "preferred", "ES", "audio-second"},
      {manifest::Role::kAlternate, "preferred", "es", "audio-first"},
      {manifest::Role::kMain, "preferred", "en", "audio-first"},
      {manifest::Role::kMain, "different", "es", "audio-first"},
  };
  for (const auto& test : cases) {
    SCOPED_TRACE(test.expected);
    base::TestTaskEnvironment environment;
    AdaptiveSourceConfig config = MakeConfig(environment);
    manifest::Presentation presentation = *config.presentation;
    presentation.duration = penumbra::TimeDelta::FromSeconds(8);
    auto make_set = [](const char* id, const char* language,
                       manifest::Role role, const char* track_id, int start) {
      manifest::SwitchingSet set;
      set.id = manifest::SwitchingSetId(id);
      set.type = penumbra::StreamType::kAudio;
      set.language = language;
      set.roles = {role};
      set.tracks.push_back(
          MakeTrackAt(track_id, penumbra::StreamType::kAudio, start,
                      std::string("https://cdn.example/") + track_id + ".m4s"));
      return manifest::Freeze(std::move(set));
    };
    manifest::Period first;
    first.id = manifest::PeriodId("first");
    first.start = penumbra::MediaTime::Zero();
    first.duration = penumbra::TimeDelta::FromSeconds(4);
    first.switching_sets.push_back(make_set(
        "preferred", "es", manifest::Role::kAlternate, "audio-origin", 0));
    manifest::Period second;
    second.id = manifest::PeriodId("second");
    second.start = penumbra::MediaTime::FromSeconds(4);
    second.duration = penumbra::TimeDelta::FromSeconds(4);
    second.switching_sets.push_back(
        make_set("other", "es", test.first_role, "audio-first", 4));
    second.switching_sets.push_back(
        make_set(test.second_id, test.second_language, manifest::Role::kMain,
                 "audio-second", 4));
    presentation.periods = {manifest::Freeze(std::move(first)),
                            manifest::Freeze(std::move(second))};
    config.presentation =
        std::make_shared<const manifest::Presentation>(std::move(presentation));
    config.initial_audio_track = manifest::TrackId("audio-origin");
    auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
    penumbra::test::HttpScript script;
    script.request_start = absl::Seconds(10);
    script.response_start = absl::Seconds(11);
    script.completion = absl::Seconds(12);
    ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
    config.transport = transport;
    const auto runner = config.runner;
    auto created = AdaptiveSource::Create(std::move(config));
    ASSERT_TRUE(created.ok()) << created.status();
    auto source = std::move(*created);
    const auto sink = std::make_shared<RecordingSink>();
    runner->PostTask([&source, sink] { source->Open(sink); });
    environment.RunUntilIdle();
    ASSERT_EQ(source->SelectedAudioTrackId(), "audio-origin");
    runner->PostTask(
        [&source] { source->Seek(1, penumbra::MediaTime::FromSeconds(4)); });
    environment.RunUntilIdle();
    EXPECT_EQ(source->SelectedAudioTrackId(), test.expected);
    source->Close();
  }
}

TEST(AdaptiveSourceTest, DashSeekPreservesAudioRolesWithAdditionalRoles) {
  using manifest::Role;
  struct Case {
    std::vector<Role> origin_roles;
    std::vector<Role> first_roles;
    std::vector<Role> second_roles;
    const char* second_language;
    const char* expected;
  };
  const std::vector<Case> cases = {
      {{Role::kAlternate},
       {Role::kAlternate, Role::kDub},
       {Role::kMain},
       "es",
       "audio-first"},
      {{Role::kAlternate},
       {Role::kAlternate, Role::kDub},
       {Role::kAlternate},
       "es",
       "audio-second"},
      {{Role::kAlternate},
       {Role::kAlternate, Role::kDub},
       {Role::kAlternate, Role::kCommentary},
       "es",
       "audio-second"},
      {{Role::kAlternate},
       {Role::kAlternate, Role::kDub},
       {Role::kAlternate, Role::kCommentary},
       "en",
       "audio-first"},
      {{Role::kAlternate},
       {Role::kMain},
       {Role::kAlternate},
       "es",
       "audio-second"},
      {{Role::kAlternate, Role::kDub},
       {Role::kDub, Role::kAlternate, Role::kMain},
       {Role::kAlternate, Role::kCommentary},
       "es",
       "audio-first"},
      {{Role::kAlternate, Role::kAlternate},
       {Role::kAlternate, Role::kDub},
       {Role::kAlternate},
       "es",
       "audio-second"},
      {{Role::kAlternate},
       {Role::kAlternate, Role::kAlternate},
       {Role::kAlternate, Role::kDub},
       "es",
       "audio-first"},
  };
  for (const auto& test : cases) {
    SCOPED_TRACE(test.expected);
    base::TestTaskEnvironment environment;
    AdaptiveSourceConfig config = MakeTwoPeriodVideoConfig(environment);
    manifest::Presentation presentation = *config.presentation;
    auto make_set = [](const char* id, const char* language,
                       std::vector<Role> roles, const char* track_id,
                       int start) {
      manifest::SwitchingSet set;
      set.id = manifest::SwitchingSetId(id);
      set.type = penumbra::StreamType::kAudio;
      set.language = language;
      set.roles = std::move(roles);
      set.tracks.push_back(
          MakeTrackAt(track_id, penumbra::StreamType::kAudio, start,
                      std::string("https://cdn.example/") + track_id + ".m4s"));
      return manifest::Freeze(std::move(set));
    };
    manifest::Period first = *presentation.periods.front();
    first.switching_sets.push_back(
        make_set("preferred", "es", test.origin_roles, "audio-origin", 0));
    manifest::Period second = *presentation.periods.back();
    second.switching_sets.push_back(
        make_set("other", "ES", test.first_roles, "audio-first", 4));
    second.switching_sets.push_back(make_set("preferred", test.second_language,
                                             test.second_roles, "audio-second",
                                             4));
    presentation.periods = {manifest::Freeze(std::move(first)),
                            manifest::Freeze(std::move(second))};
    config.presentation =
        std::make_shared<const manifest::Presentation>(std::move(presentation));
    config.initial_audio_track = manifest::TrackId("audio-origin");
    const auto runner = config.runner;
    auto created = AdaptiveSource::Create(std::move(config));
    ASSERT_TRUE(created.ok()) << created.status();
    auto source = std::move(*created);
    auto sink = std::make_shared<RecordingSink>();
    runner->PostTask([&] { source->Open(sink); });
    environment.RunUntilIdle();
    ASSERT_EQ(source->SelectedAudioTrackId(), "audio-origin");
    runner->PostTask(
        [&] { source->Seek(1, penumbra::MediaTime::FromSeconds(4)); });
    environment.RunUntilIdle();
    EXPECT_EQ(source->SelectedAudioTrackId(), test.expected);
    source->Close();
  }
}

TEST(AdaptiveSourceTest, DashSeekRefreshesSameIdTrackFromTargetPeriod) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  presentation.duration = penumbra::TimeDelta::FromSeconds(8);
  manifest::Period first;
  first.id = manifest::PeriodId("first");
  first.start = penumbra::MediaTime::Zero();
  first.duration = penumbra::TimeDelta::FromSeconds(4);
  manifest::SwitchingSet first_video;
  first_video.id = manifest::SwitchingSetId("video");
  first_video.type = penumbra::StreamType::kVideo;
  first_video.tracks.push_back(MakeTrackAt(
      "dash/same-adaptation/representation", penumbra::StreamType::kVideo, 0,
      "https://cdn.example/first-period.m4s"));
  first.switching_sets.push_back(manifest::Freeze(std::move(first_video)));

  manifest::Period second;
  second.id = manifest::PeriodId("second");
  second.start = penumbra::MediaTime::FromSeconds(4);
  second.duration = penumbra::TimeDelta::FromSeconds(4);
  manifest::SwitchingSet second_video;
  second_video.id = manifest::SwitchingSetId("video");
  second_video.type = penumbra::StreamType::kVideo;
  second_video.tracks.push_back(MakeTrackAt(
      "dash/same-adaptation/representation", penumbra::StreamType::kVideo, 4,
      "https://cdn.example/second-period.m4s"));
  second.switching_sets.push_back(manifest::Freeze(std::move(second_video)));
  presentation.periods = {manifest::Freeze(std::move(first)),
                          manifest::Freeze(std::move(second))};
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  penumbra::test::HttpScript script;
  script.request_start = absl::Seconds(10);
  script.response_start = absl::Seconds(11);
  script.completion = absl::Seconds(12);
  ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
  config.transport = transport;

  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  const auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  ASSERT_EQ(source->SelectedVideoTrackId(),
            "dash/same-adaptation/representation");
  ASSERT_TRUE(std::ranges::any_of(transport->Requests(), [](const auto& req) {
    return req.url == "https://cdn.example/first-period.m4s";
  }));
  const size_t initial_request_count = transport->Requests().size();

  runner->PostTask(
      [&source] { source->Seek(1, penumbra::MediaTime::FromSeconds(4)); });
  environment.RunUntilIdle();
  const std::vector<penumbra::HttpRequest> requests = transport->Requests();
  ASSERT_GT(requests.size(), initial_request_count);
  EXPECT_TRUE(std::ranges::any_of(
      requests.begin() + static_cast<std::ptrdiff_t>(initial_request_count),
      requests.end(), [](const auto& req) {
        return req.url == "https://cdn.example/second-period.m4s";
      }));
  EXPECT_FALSE(std::ranges::any_of(
      requests.begin() + static_cast<std::ptrdiff_t>(initial_request_count),
      requests.end(), [](const auto& req) {
        return req.url == "https://cdn.example/first-period.m4s";
      }));
  source->Close();
}

void RequestNestedCachedSeeks(AdaptiveSource& source, int reentrant_mode) {
  if (reentrant_mode == 5) {
    source.Close();
    return;
  }
  source.Seek(6, penumbra::MediaTime::Zero());
  EXPECT_EQ(source.SelectedVideoTrackId(), "second");
  source.RequestSamples(6, 1, std::numeric_limits<size_t>::max());
  if (reentrant_mode == 4) {
    source.Close();
    return;
  }
  if (reentrant_mode == 2) {
    source.Seek(7, penumbra::MediaTime::FromSeconds(4));
    source.Seek(8, penumbra::MediaTime::Zero());
    source.RequestSamples(8, 1, std::numeric_limits<size_t>::max());
  }
}

void ReplaceVideoIndex(manifest::Presentation& presentation,
                       size_t period_index,
                       manifest::ExplicitSegmentIndexParameters parameters) {
  manifest::Period period = *presentation.periods.at(period_index);
  manifest::SwitchingSet set = *period.switching_sets.front();
  manifest::Track track = *set.tracks.front();
  auto index = manifest::ExplicitSegmentIndex::Create(std::move(parameters));
  ASSERT_TRUE(index.ok()) << index.status();
  track.segments = manifest::SegmentIndexProvider::Resolved(*index);
  set.tracks.front() = manifest::Freeze(std::move(track));
  period.switching_sets.front() = manifest::Freeze(std::move(set));
  presentation.periods.at(period_index) = manifest::Freeze(std::move(period));
}

std::shared_ptr<const manifest::Presentation> ExtendedSecondPeriod(
    const manifest::Presentation& model,
    const std::string& last_uri = "https://media.example/retained-update.m4s",
    const std::string& extra_uri = "") {
  manifest::Presentation refreshed = model;
  refreshed.type = manifest::PresentationType::kStatic;
  refreshed.duration =
      penumbra::TimeDelta::FromSeconds(extra_uri.empty() ? 12 : 16);
  refreshed.live.reset();
  manifest::Period second = *refreshed.periods.back();
  second.duration =
      penumbra::TimeDelta::FromSeconds(extra_uri.empty() ? 8 : 12);
  refreshed.periods.back() = manifest::Freeze(std::move(second));
  const auto* index = refreshed.periods.back()
                          ->switching_sets.front()
                          ->tracks.front()
                          ->segments.Index();
  manifest::ExplicitSegmentIndexParameters parameters;
  parameters.init_sections = index->InitSections();
  parameters.segments.push_back(index->At(0));
  manifest::Segment segment = index->At(0);
  segment.sequence_number = 1;
  segment.start = penumbra::MediaTime::FromSeconds(8);
  segment.uri = last_uri;
  parameters.segments.push_back(segment);
  if (!extra_uri.empty()) {
    segment.sequence_number = 2;
    segment.start = penumbra::MediaTime::FromSeconds(12);
    segment.uri = extra_uri;
    parameters.segments.push_back(std::move(segment));
  }
  ReplaceVideoIndex(refreshed, 1, std::move(parameters));
  return std::make_shared<const manifest::Presentation>(std::move(refreshed));
}

void VerifySupersededPresentationUpdate(
    AdaptiveSource& source, const std::shared_ptr<RecordingSink>& sink,
    const std::shared_ptr<RoutedTransport>& transport,
    base::TestTaskEnvironment& environment,
    const std::shared_ptr<base::SequencedTaskRunner>& runner,
    const manifest::Presentation& model, penumbra::MediaTime first_pts,
    bool queue_newer) {
  const bool live = model.type == manifest::PresentationType::kDynamic;
  auto refreshed = ExtendedSecondPeriod(model);
  manifest::Presentation empty = model;
  ReplaceVideoIndex(empty, 0, {});
  ReplaceVideoIndex(empty, 1, {});
  if (!live) {
    runner->PostTask([&] {
      EXPECT_TRUE(source
                      .UpdatePresentation(
                          std::make_shared<const manifest::Presentation>(empty))
                      .ok());
      source.Seek(10, penumbra::MediaTime::Zero());
    });
    environment.RunUntilIdle();
  } else {
    manifest::Presentation ended = *refreshed;
    ReplaceVideoIndex(ended, 0, {});
    refreshed =
        std::make_shared<const manifest::Presentation>(std::move(ended));
  }
  const std::string newest_uri = "https://media.example/newest-update.m4s";
  const auto newest = ExtendedSecondPeriod(
      *refreshed, "https://media.example/retained-update.m4s", newest_uri);
  bool invoked = false;
  bool inside_update = false;
  const auto callback = [&] {
    if (invoked) {
      return;
    }
    invoked = true;
    EXPECT_TRUE(inside_update);
    source.Seek(11, penumbra::MediaTime::FromSeconds(4));
    source.RequestSamples(11, 1, std::numeric_limits<size_t>::max());
    if (queue_newer) {
      EXPECT_TRUE(source.UpdatePresentation(newest).ok());
    }
  };
  if (live) {
    sink->on_duration_changed = callback;
  } else {
    sink->on_open = callback;
  }
  sink->samples.clear();
  sink->sample_tickets.clear();
  runner->PostTask([&] {
    inside_update = true;
    EXPECT_TRUE(source.UpdatePresentation(refreshed).ok());
    inside_update = false;
  });
  environment.RunUntilIdle();
  EXPECT_TRUE(invoked);
  EXPECT_EQ(source.SelectedVideoTrackId(), "second");
  for (int i = 0; i < 5; ++i) {
    transport->primary->Pump();
    transport->alternative->Pump();
    environment.RunUntilIdle();
  }
  ASSERT_FALSE(sink->error.has_value());
  ASSERT_FALSE(sink->samples.empty());
  EXPECT_TRUE(std::ranges::all_of(
      sink->sample_tickets,
      [](penumbra::SeekTicket ticket) { return ticket == 11; }));
  const auto pts = penumbra::ToMediaTime(sink->samples.front().pts,
                                         penumbra::Rounding::kNearest);
  ASSERT_TRUE(pts.has_value());
  EXPECT_EQ(*pts, first_pts + penumbra::TimeDelta::FromSeconds(4));
  const std::string expected_uri = "https://media.example/retained-update.m4s";
  EXPECT_TRUE(std::ranges::any_of(
      transport->urls,
      [&expected_uri](const auto& uri) { return uri == expected_uri; }));
  EXPECT_EQ(std::ranges::any_of(
                transport->urls,
                [&newest_uri](const auto& uri) { return uri == newest_uri; }),
            queue_newer);
  EXPECT_EQ(transport->primary->Requests().size(), 1U);
  runner->PostTask([&] {
    EXPECT_TRUE(
        source.UpdatePresentation(queue_newer ? newest : refreshed).ok());
  });
  environment.RunUntilIdle();
  EXPECT_FALSE(sink->error.has_value());
  sink->on_open = nullptr;
  sink->on_end = nullptr;
}

void VerifyReentrantPresentationUpdate(
    AdaptiveSource& source, const std::shared_ptr<RecordingSink>& sink,
    base::TestTaskEnvironment& environment,
    const std::shared_ptr<base::SequencedTaskRunner>& runner,
    const manifest::Presentation& model) {
  const auto refreshed = ExtendedSecondPeriod(model);
  bool invoked = false;
  sink->on_open = [&] {
    if (!invoked) {
      invoked = true;
      EXPECT_TRUE(source.UpdatePresentation(refreshed).ok());
    }
  };
  runner->PostTask(
      [&] { source.Seek(5, penumbra::MediaTime::FromSeconds(4)); });
  environment.RunUntilIdle();
  ASSERT_TRUE(invoked);
  runner->PostTask(
      [&] { EXPECT_TRUE(source.UpdatePresentation(refreshed).ok()); });
  environment.RunUntilIdle();
  EXPECT_FALSE(sink->error.has_value());
  sink->on_open = nullptr;
}

void RunDashCachedInitialisationSeek(int reentrant_mode) {
  const std::vector<uint8_t> fixture = ReadFixture("fragmented_sidx.mp4");
  const std::array<uint8_t, 4> moof = {'m', 'o', 'o', 'f'};
  const auto box = std::ranges::search(fixture, moof).begin();
  ASSERT_NE(box, fixture.end());
  ASSERT_GE(std::distance(fixture.begin(), box), 4);
  const auto media_begin = box - 4;

  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeTwoPeriodVideoConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  for (size_t i = 0; i < presentation.periods.size(); ++i) {
    manifest::Period period = *presentation.periods[i];
    manifest::SwitchingSet set = *period.switching_sets.front();
    manifest::Track track = *set.tracks.front();
    track.id = manifest::TrackId(i == 0 ? "first" : "second");
    track.timeline = {.media_origin = penumbra::MediaTime::Zero(),
                      .presentation_origin = penumbra::MediaTime::FromSeconds(
                          static_cast<int64_t>(i) * 4)};
    manifest::ExplicitSegmentIndexParameters parameters;
    parameters.init_sections.push_back(
        {.uri = "https://primary.example/init.mp4",
         .byte_range = std::nullopt,
         .key_index = std::nullopt});
    manifest::Segment segment;
    segment.start = period.start;
    segment.duration = period.duration;
    segment.init_index = 0;
    segment.uri = i == 0 ? "https://media.example/first.m4s"
                         : "https://media.example/second.m4s";
    parameters.segments.push_back(std::move(segment));
    auto index = manifest::ExplicitSegmentIndex::Create(std::move(parameters));
    ASSERT_TRUE(index.ok()) << index.status();
    track.segments = manifest::SegmentIndexProvider::Resolved(*index);
    set.tracks.front() = manifest::Freeze(std::move(track));
    period.switching_sets.front() = manifest::Freeze(std::move(set));
    presentation.periods[i] = manifest::Freeze(std::move(period));
  }
  if (reentrant_mode == 7) {
    presentation.type = manifest::PresentationType::kDynamic;
    presentation.duration = penumbra::TimeDelta::Unknown();
    manifest::LiveInfo live;
    live.availability_start_time = absl::UnixEpoch();
    live.suggested_presentation_delay = penumbra::TimeDelta::FromSeconds(8);
    live.target_segment_duration = penumbra::TimeDelta::FromSeconds(4);
    presentation.live = live;
    config.wall_clock = [] { return absl::UnixEpoch() + absl::Seconds(10); };
  }
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  const auto model = config.presentation;
  auto transport = std::make_shared<RoutedTransport>();
  transport->primary = std::make_shared<penumbra::test::FakeHttpTransport>();
  transport->alternative =
      std::make_shared<penumbra::test::FakeHttpTransport>();
  penumbra::test::HttpScript init_script;
  penumbra::HttpChunk init_chunk;
  init_chunk.data = penumbra::SharedBytes::Adopt(
      std::vector<uint8_t>(fixture.begin(), media_begin));
  init_script.chunks.push_back(std::move(init_chunk));
  ASSERT_TRUE(transport->primary->SetScript(std::move(init_script)).ok());
  penumbra::test::HttpScript media_script;
  penumbra::HttpChunk media_chunk;
  media_chunk.data = penumbra::SharedBytes::Adopt(
      std::vector<uint8_t>(media_begin, fixture.end()));
  media_script.chunks.push_back(std::move(media_chunk));
  ASSERT_TRUE(transport->alternative->SetScript(std::move(media_script)).ok());
  config.transport = transport;
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&] { source->Open(sink); });
  environment.RunUntilIdle();
  for (int i = 0; i < 3; ++i) {
    transport->primary->Pump();
    transport->alternative->Pump();
    environment.RunUntilIdle();
  }
  ASSERT_TRUE(sink->opened);
  ASSERT_EQ(sink->opened_count, 1U);
  ASSERT_EQ(transport->primary->Requests().size(), 1U);
  runner->PostTask([&] {
    source->RequestSamples(1, 1, std::numeric_limits<size_t>::max());
  });
  environment.RunUntilIdle();
  ASSERT_FALSE(sink->samples.empty());
  const auto first_pts = penumbra::ToMediaTime(sink->samples.front().pts,
                                               penumbra::Rounding::kNearest);
  ASSERT_TRUE(first_pts.has_value());

  for (const auto& [ticket, seconds] :
       std::array<std::pair<penumbra::SeekTicket, int64_t>, 3>{
           {{2, 4}, {3, 0}, {4, 0}}}) {
    SCOPED_TRACE(ticket);
    sink->samples.clear();
    const size_t previous_opens = sink->opened_count;
    runner->PostTask([&] {
      source->Seek(ticket, penumbra::MediaTime::FromSeconds(seconds));
      EXPECT_EQ(sink->opened_count, previous_opens + 1);
      ASSERT_EQ(sink->description.video_tracks.size(), 1U);
      EXPECT_EQ(sink->description.video_tracks.front().id,
                seconds == 0 ? "first" : "second");
      EXPECT_TRUE(sink->description.video_tracks.front().selected);
      source->RequestSamples(ticket, 1, std::numeric_limits<size_t>::max());
    });
    environment.RunUntilIdle();
    for (int i = 0; i < 3; ++i) {
      transport->primary->Pump();
      transport->alternative->Pump();
      environment.RunUntilIdle();
    }
    ASSERT_FALSE(sink->error.has_value());
    ASSERT_FALSE(sink->samples.empty());
    const auto pts = penumbra::ToMediaTime(sink->samples.front().pts,
                                           penumbra::Rounding::kNearest);
    ASSERT_TRUE(pts.has_value());
    EXPECT_EQ(*pts, *first_pts + penumbra::TimeDelta::FromSeconds(seconds));
    EXPECT_EQ(transport->primary->Requests().size(), 1U);
  }
  if (reentrant_mode == -1) {
    VerifyReentrantPresentationUpdate(*source, sink, environment, runner,
                                      *model);
    source->Close();
    return;
  }
  if (reentrant_mode >= 6) {
    VerifySupersededPresentationUpdate(*source, sink, transport, environment,
                                       runner, *model, *first_pts,
                                       reentrant_mode == 8);
    source->Close();
    return;
  }
  if (reentrant_mode != 0) {
    bool invoked = false;
    sink->samples.clear();
    sink->sample_tickets.clear();
    const std::array<penumbra::SeekTicket, 6> final_tickets = {0, 6, 8,
                                                               7, 7, 7};
    const penumbra::SeekTicket final_ticket =
        final_tickets.at(static_cast<size_t>(reentrant_mode));
    sink->on_open = [&] {
      if (invoked) {
        return;
      }
      invoked = true;
      RequestNestedCachedSeeks(*source, reentrant_mode);
    };
    runner->PostTask([&] {
      source->Seek(5, penumbra::MediaTime::FromSeconds(4));
      if (reentrant_mode == 3) {
        source->Seek(7, penumbra::MediaTime::FromSeconds(4));
        source->RequestSamples(7, 1, std::numeric_limits<size_t>::max());
      }
    });
    environment.RunUntilIdle();
    EXPECT_TRUE(invoked);
    if (reentrant_mode >= 4) {
      const size_t requests_after_close = transport->urls.size();
      EXPECT_TRUE(source->SelectedVideoTrackId().empty());
      source->Seek(9, penumbra::MediaTime::Zero());
      source->RequestSamples(9, 1, std::numeric_limits<size_t>::max());
      EXPECT_FALSE(source->OnPlaylistFailover(fetch::StreamKind::kVideo));
      transport->primary->Pump();
      transport->alternative->Pump();
      environment.RunUntilIdle();
      EXPECT_TRUE(source->SelectedVideoTrackId().empty());
      EXPECT_EQ(transport->urls.size(), requests_after_close);
      EXPECT_EQ(transport->primary->Requests().size(), 1U);
      EXPECT_TRUE(sink->samples.empty());
      EXPECT_FALSE(sink->error.has_value());
      return;
    }
    const std::string expected_track = reentrant_mode == 3 ? "second" : "first";
    EXPECT_EQ(source->SelectedVideoTrackId(), expected_track);
    ASSERT_EQ(sink->description.video_tracks.size(), 1U);
    EXPECT_EQ(sink->description.video_tracks.front().id, expected_track);
    for (int i = 0; i < 3; ++i) {
      transport->primary->Pump();
      transport->alternative->Pump();
      environment.RunUntilIdle();
    }
    ASSERT_FALSE(sink->error.has_value());
    ASSERT_FALSE(sink->samples.empty());
    ASSERT_FALSE(sink->sample_tickets.empty());
    EXPECT_TRUE(std::ranges::all_of(sink->sample_tickets,
                                    [final_ticket](penumbra::SeekTicket value) {
                                      return value == final_ticket;
                                    }));
    const auto pts = penumbra::ToMediaTime(sink->samples.front().pts,
                                           penumbra::Rounding::kNearest);
    ASSERT_TRUE(pts.has_value());
    EXPECT_EQ(*pts, *first_pts + penumbra::TimeDelta::FromSeconds(
                                     reentrant_mode == 3 ? 4 : 0));
    EXPECT_EQ(transport->primary->Requests().size(), 1U);
  }
  source->Close();
}

TEST(AdaptiveSourceTest, DashCachedInitialisationSurvivesSeekRoundTrip) {
  RunDashCachedInitialisationSeek(0);
}

TEST(AdaptiveSourceTest, CachedInitReentrantSeekPreservesDestination) {
  RunDashCachedInitialisationSeek(1);
}

TEST(AdaptiveSourceTest, CachedInitReentrantSeeksKeepLatestTicketAndGrant) {
  RunDashCachedInitialisationSeek(2);
}

TEST(AdaptiveSourceTest, LaterSeekSupersedesDeferredCachedInitSeek) {
  RunDashCachedInitialisationSeek(3);
}

TEST(AdaptiveSourceTest, CloseCancelsDeferredCachedInitSeek) {
  RunDashCachedInitialisationSeek(4);
}

TEST(AdaptiveSourceTest, CloseDuringCachedInitDoesNotResumeSelection) {
  RunDashCachedInitialisationSeek(5);
}

TEST(AdaptiveSourceTest, CachedInitSeekSupersedesAndRetriesPresentationUpdate) {
  RunDashCachedInitialisationSeek(6);
}

TEST(AdaptiveSourceTest, LiveUpdateSupersededBySynchronousSeekIsRetained) {
  RunDashCachedInitialisationSeek(7);
}

TEST(AdaptiveSourceTest, SupersededUpdateKeepsNewestPendingSnapshot) {
  RunDashCachedInitialisationSeek(8);
}

TEST(AdaptiveSourceTest, CachedInitSeekRetainsReentrantPresentationUpdate) {
  RunDashCachedInitialisationSeek(-1);
}

void RunSeekAcrossPeriodsWithInit(bool second_init_differs) {
  const std::vector<uint8_t> fixture = ReadFixture("fragmented_sidx.mp4");
  const std::array<uint8_t, 4> moof = {'m', 'o', 'o', 'f'};
  const auto box = std::ranges::search(fixture, moof).begin();
  ASSERT_NE(box, fixture.end());
  const auto media_begin = box - 4;
  std::vector<uint8_t> first_init(fixture.begin(), media_begin);
  std::vector<uint8_t> second_init = first_init;
  const std::array<uint8_t, 4> mdhd = {'m', 'd', 'h', 'd'};
  const auto header = std::ranges::search(second_init, mdhd).begin();
  ASSERT_NE(header, second_init.end());
  const auto language = header + 4 + 4 + 4 + 4 + 4 + 4;
  ASSERT_EQ(*(header + 4), 0);
  ASSERT_LT(language + 2, second_init.end());
  if (second_init_differs) {
    constexpr uint16_t kFrench =
        ((('f' - 0x60) << 10) | (('r' - 0x60) << 5) | ('a' - 0x60));
    *language = static_cast<uint8_t>(kFrench >> 8);
    *(language + 1) = static_cast<uint8_t>(kFrench & 0xFF);
  }

  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeTwoPeriodVideoConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  for (size_t i = 0; i < presentation.periods.size(); ++i) {
    manifest::Period period = *presentation.periods[i];
    manifest::SwitchingSet set = *period.switching_sets.front();
    manifest::Track track = *set.tracks.front();
    track.id = manifest::TrackId(i == 0 ? "first" : "second");
    track.timeline = {.media_origin = penumbra::MediaTime::Zero(),
                      .presentation_origin = penumbra::MediaTime::FromSeconds(
                          static_cast<int64_t>(i) * 4)};
    manifest::ExplicitSegmentIndexParameters parameters;
    parameters.init_sections.push_back(
        {.uri = i == 0 ? "https://primary.example/init.mp4"
                       : "https://steering.example/init.mp4",
         .byte_range = std::nullopt,
         .key_index = std::nullopt});
    manifest::Segment segment;
    segment.start = period.start;
    segment.duration = period.duration;
    segment.init_index = 0;
    segment.uri = i == 0 ? "https://media.example/first.m4s"
                         : "https://media.example/second.m4s";
    parameters.segments.push_back(std::move(segment));
    auto index = manifest::ExplicitSegmentIndex::Create(std::move(parameters));
    ASSERT_TRUE(index.ok()) << index.status();
    track.segments = manifest::SegmentIndexProvider::Resolved(*index);
    set.tracks.front() = manifest::Freeze(std::move(track));
    period.switching_sets.front() = manifest::Freeze(std::move(set));
    presentation.periods[i] = manifest::Freeze(std::move(period));
  }
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  auto transport = std::make_shared<RoutedTransport>();
  transport->primary = std::make_shared<penumbra::test::FakeHttpTransport>();
  transport->alternative =
      std::make_shared<penumbra::test::FakeHttpTransport>();
  transport->steering = std::make_shared<penumbra::test::FakeHttpTransport>();
  const auto script_for = [](std::vector<uint8_t> bytes) {
    penumbra::test::HttpScript script;
    penumbra::HttpChunk chunk;
    chunk.data = penumbra::SharedBytes::Adopt(std::move(bytes));
    script.chunks.push_back(std::move(chunk));
    return script;
  };
  ASSERT_TRUE(
      transport->primary->SetScript(script_for(std::move(first_init))).ok());
  ASSERT_TRUE(
      transport->steering->SetScript(script_for(std::move(second_init))).ok());
  ASSERT_TRUE(transport->alternative
                  ->SetScript(script_for(
                      std::vector<uint8_t>(media_begin, fixture.end())))
                  .ok());
  config.transport = transport;
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  const auto settle = [&] {
    for (int i = 0; i < 3; ++i) {
      transport->primary->Pump();
      transport->steering->Pump();
      transport->alternative->Pump();
      environment.RunUntilIdle();
    }
  };
  runner->PostTask([&] { source->Open(sink); });
  environment.RunUntilIdle();
  settle();
  ASSERT_TRUE(sink->opened);
  runner->PostTask([&] {
    source->RequestSamples(1, 1, std::numeric_limits<size_t>::max());
  });
  environment.RunUntilIdle();
  ASSERT_FALSE(sink->samples.empty());
  const std::shared_ptr<const penumbra::StreamInfo> opening =
      sink->samples.front().config_change;
  ASSERT_NE(opening, nullptr);

  const std::array<std::pair<penumbra::SeekTicket, int64_t>, 3> seeks = {
      {{2, 0}, {3, 4}, {4, 0}}};
  for (const auto& [ticket, seconds] : seeks) {
    SCOPED_TRACE(ticket);
    sink->samples.clear();
    runner->PostTask([&] {
      source->Seek(ticket, penumbra::MediaTime::FromSeconds(seconds));
      source->RequestSamples(ticket, 1, std::numeric_limits<size_t>::max());
    });
    environment.RunUntilIdle();
    settle();
    ASSERT_FALSE(sink->error.has_value());
    ASSERT_FALSE(sink->samples.empty());
    for (const penumbra::EncodedSample& sample : sink->samples) {
      ASSERT_NE(sample.config_change, nullptr);
    }
    const auto& stated = sink->samples.front().config_change;
    EXPECT_EQ(stated->track_id, 1U);
    const bool first_period = seconds == 0;
    EXPECT_EQ(SameStreamConfiguration(*stated, *opening),
              first_period || !second_init_differs);
    if (second_init_differs && first_period) {
      EXPECT_EQ(stated->language, "und");
    }
  }
  source->Close();
}

TEST(AdaptiveSourceTest, SamplesAfterASeekStateAnUnchangedConfiguration) {
  RunSeekAcrossPeriodsWithInit(false);
}

TEST(AdaptiveSourceTest, SamplesAfterASeekStateTheConfigurationSoughtTo) {
  RunSeekAcrossPeriodsWithInit(true);
}

void ScriptRefreshMedia(RefreshTransport& transport) {
  const auto fixture = ReadFixture("fragmented_sidx.mp4");
  const std::array<uint8_t, 4> moof = {'m', 'o', 'o', 'f'};
  const auto box = std::ranges::search(fixture, moof).begin();
  ASSERT_NE(box, fixture.end());
  ASSERT_GE(std::distance(fixture.begin(), box), 4);
  const auto media_begin = box - 4;
  penumbra::test::HttpScript init_script;
  init_script.chunks.push_back(
      {.data = penumbra::SharedBytes::Adopt(
           std::vector<uint8_t>(fixture.begin(), media_begin)),
       .arrival_time = absl::ZeroDuration()});
  ASSERT_TRUE(transport.init->SetScript(std::move(init_script)).ok());
  penumbra::test::HttpScript media_script;
  media_script.chunks.push_back(
      {.data = penumbra::SharedBytes::Adopt(
           std::vector<uint8_t>(media_begin, fixture.end())),
       .arrival_time = absl::ZeroDuration()});
  ASSERT_TRUE(transport.media->SetScript(std::move(media_script)).ok());
}

std::string CmcdLiveMpd() {
  return R"(
    <MPD xmlns="urn:mpeg:dash:schema:mpd:2011" type="dynamic"
         availabilityStartTime="1970-01-01T00:00:00Z"
         minimumUpdatePeriod="PT1S" suggestedPresentationDelay="PT4S">
      <Period id="p" start="PT0S" duration="PT12S">
        <AdaptationSet id="v" contentType="video" mimeType="video/mp4">
          <Representation id="r" bandwidth="1000000" codecs="avc1.42E01E">
            <SegmentTemplate timescale="1" duration="4"
                initialization="init.mp4" media="$Number$.m4s"/>
          </Representation>
        </AdaptationSet>
      </Period>
    </MPD>)";
}

TEST(AdaptiveSourceTest, DashRefreshHonorsSnapshotMpdSizeLimit) {
  for (const auto& [size, use_snapshot] :
       {std::pair{std::size_t{65536}, true},
        std::pair{std::size_t{65537}, true},
        std::pair{std::size_t{65536}, false},
        std::pair{std::size_t{65537}, false}}) {
    auto parsed = manifest::ParseDashMpd(CmcdLiveMpd());
    ASSERT_TRUE(parsed.ok()) << parsed.status();
    base::TestTaskEnvironment environment;
    auto config = MakeConfig(environment);
    config.presentation =
        std::make_shared<const manifest::Presentation>(std::move(*parsed));
    config.wall_clock = [] { return absl::UnixEpoch() + absl::Seconds(10); };
    settings::Store store(settings::GetRegistry(), settings::Platform::kLinux);
    ASSERT_TRUE(store
                    .Set(settings::Layer::kIntegrator,
                         settings::kDashMpdMaxBytes, std::uint64_t{65536})
                    .ok());
    if (use_snapshot) {
      config.settings = store.TakeSnapshot();
    } else {
      config.max_mpd_bytes = 65536;
    }
    auto transport = std::make_shared<RefreshTransport>();
    ScriptRefreshMedia(*transport);
    std::string xml = CmcdLiveMpd();
    xml.replace(xml.find("dynamic"), 7, "static");
    xml.insert(xml.find(">\n"), " mediaPresentationDuration=\"PT12S\"");
    ASSERT_LT(xml.size(), size);
    xml.append(size - xml.size(), ' ');
    penumbra::test::HttpScript script;
    script.chunks.push_back({.data = penumbra::SharedBytes::Adopt(
                                 std::vector<uint8_t>(xml.begin(), xml.end())),
                             .arrival_time = absl::ZeroDuration()});
    ASSERT_TRUE(transport->manifest->SetScript(std::move(script)).ok());
    config.transport = transport;
    auto runner = config.runner;
    auto created = AdaptiveSource::Create(std::move(config));
    ASSERT_TRUE(created.ok()) << created.status();
    auto source = std::move(*created);
    auto sink = std::make_shared<RecordingSink>();
    runner->PostTask([&] { source->Open(sink); });
    environment.RunUntilIdle();
    environment.FastForwardBy(absl::Seconds(1));
    ASSERT_EQ(transport->manifest->Requests().size(), 1U);
    transport->manifest->Pump();
    environment.RunUntilIdle();
    EXPECT_EQ(sink->changed_duration.has_value(), size == 65536);
    EXPECT_FALSE(sink->error.has_value());
    runner->PostTask([&] { source->Close(); });
    environment.RunUntilIdle();
  }
}

TEST(AdaptiveSourceTest, PublishesLiveDashPresentationsAsTheyGrow) {
  const std::string xml = R"(
    <MPD type="dynamic" availabilityStartTime="1970-01-01T00:00:00Z"
         publishTime="1970-01-01T00:00:08Z" minimumUpdatePeriod="PT3S">
      <Period id="p" start="PT0S">
        <AdaptationSet id="v" contentType="video" mimeType="video/mp4">
          <Representation id="r" bandwidth="1000000" codecs="avc1.42E01E">
            <SegmentTemplate timescale="1" duration="2"
                initialization="init.mp4" media="$Number$.m4s"/>
          </Representation>
        </AdaptationSet>
      </Period>
    </MPD>)";
  std::string refreshed = xml;
  refreshed.replace(refreshed.find("00:00:08"), 8, "00:00:14");
  auto parsed = manifest::ParseDashMpd(xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  absl::Time now = absl::UnixEpoch() + absl::Seconds(10);
  base::TestTaskEnvironment environment;
  auto config = MakeConfig(environment);
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(*parsed));
  config.wall_clock = [&now] { return now; };
  std::vector<std::size_t> segments;
  std::vector<std::string> urls;
  config.on_dash_presentation =
      [&segments, &urls](
          const std::shared_ptr<const manifest::Presentation>& presentation,
          const std::string& url) {
        segments.push_back(presentation->periods.front()
                               ->switching_sets.front()
                               ->tracks.front()
                               ->segments.Index()
                               ->size());
        urls.push_back(url);
      };
  auto transport = std::make_shared<RefreshTransport>();
  ScriptRefreshMedia(*transport);
  penumbra::test::HttpScript script;
  script.chunks.push_back(
      {.data = penumbra::SharedBytes::Adopt(
           std::vector<uint8_t>(refreshed.begin(), refreshed.end())),
       .arrival_time = absl::ZeroDuration()});
  ASSERT_TRUE(transport->manifest->SetScript(std::move(script)).ok());
  config.transport = transport;
  const std::string manifest_url = config.manifest_url;
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&] { source->Open(sink); });
  environment.RunUntilIdle();
  for (int i = 0; i < 3; ++i) {
    transport->init->Pump();
    transport->media->Pump();
    environment.RunUntilIdle();
  }
  ASSERT_EQ(segments, (std::vector<std::size_t>{5U}));
  EXPECT_EQ(urls.front(), manifest_url);

  now += absl::Seconds(2);
  environment.FastForwardBy(absl::Seconds(2));
  ASSERT_EQ(segments.size(), 2U);
  EXPECT_EQ(segments.back(), 6U);

  now += absl::Seconds(2);
  environment.FastForwardBy(absl::Seconds(1));
  ASSERT_EQ(transport->manifest->Requests().size(), 1U);
  transport->manifest->Pump();
  environment.RunUntilIdle();
  ASSERT_EQ(segments.size(), 3U);
  EXPECT_EQ(segments.back(), 7U);
  EXPECT_FALSE(sink->error.has_value());
  runner->PostTask([&] { source->Close(); });
  environment.RunUntilIdle();
}

TEST(AdaptiveSourceTest, EarlyAvailableSegmentsAreFoundWhenTheyOpen) {
  for (const bool early : {true, false}) {
    SCOPED_TRACE(early);
    const std::string xml = std::string(R"(
    <MPD type="dynamic" availabilityStartTime="1970-01-01T00:00:00Z"
         publishTime="1970-01-01T00:00:08Z">
      <Period id="p" start="PT0S">
        <AdaptationSet id="v" contentType="video" mimeType="video/mp4">
          <Representation id="r" bandwidth="1000000" codecs="avc1.42E01E">
            <SegmentTemplate timescale="1" duration="2" )") +
                            (early ? R"(availabilityTimeOffset="1.5")" : "") +
                            R"(
                initialization="init.mp4" media="$Number$.m4s"/>
          </Representation>
        </AdaptationSet>
      </Period>
    </MPD>)";
    auto parsed = manifest::ParseDashMpd(xml);
    ASSERT_TRUE(parsed.ok()) << parsed.status();
    absl::Time now = absl::UnixEpoch() + absl::Milliseconds(10'200);
    base::TestTaskEnvironment environment;
    auto config = MakeConfig(environment);
    config.presentation =
        std::make_shared<const manifest::Presentation>(std::move(*parsed));
    config.wall_clock = [&now] { return now; };
    std::vector<std::size_t> segments;
    config.on_dash_presentation =
        [&segments](
            const std::shared_ptr<const manifest::Presentation>& presentation,
            const std::string&) {
          segments.push_back(presentation->periods.front()
                                 ->switching_sets.front()
                                 ->tracks.front()
                                 ->segments.Index()
                                 ->size());
        };
    auto transport = std::make_shared<RefreshTransport>();
    ScriptRefreshMedia(*transport);
    config.transport = transport;
    const auto runner = config.runner;
    auto created = AdaptiveSource::Create(std::move(config));
    ASSERT_TRUE(created.ok()) << created.status();
    auto source = std::move(*created);
    auto sink = std::make_shared<RecordingSink>();
    runner->PostTask([&] { source->Open(sink); });
    environment.RunUntilIdle();
    for (int i = 0; i < 3; ++i) {
      transport->init->Pump();
      transport->media->Pump();
      environment.RunUntilIdle();
    }
    ASSERT_EQ(segments.size(), 1U);
    const std::size_t opened = segments.front();
    const std::size_t published = sink->live_timelines.size();

    now += absl::Milliseconds(350);
    environment.FastForwardBy(absl::Milliseconds(350));
    if (early) {
      ASSERT_EQ(segments.size(), 2U);
      EXPECT_EQ(segments.back(), opened + 1);
      ASSERT_EQ(sink->live_timelines.size(), published + 1);
      ASSERT_TRUE(sink->live_timelines.back().has_value());
      EXPECT_EQ(sink->live_timelines.back()->edge,
                penumbra::MediaTime::FromSeconds(12));
      EXPECT_EQ(sink->live_timelines.back()->clock_position,
                penumbra::MediaTime::FromMilliseconds(10'550));
      now += absl::Seconds(2);
      environment.FastForwardBy(absl::Seconds(2));
      ASSERT_EQ(segments.size(), 3U);
      EXPECT_EQ(segments.back(), opened + 2);
      ASSERT_GT(sink->live_timelines.size(), published + 1);
      ASSERT_TRUE(sink->live_timelines.back().has_value());
      EXPECT_EQ(sink->live_timelines.back()->edge,
                penumbra::MediaTime::FromSeconds(14));
      EXPECT_EQ(sink->live_timelines.back()->clock_position,
                penumbra::MediaTime::FromMilliseconds(12'550));
    } else {
      EXPECT_EQ(segments.size(), 1U);
      EXPECT_EQ(sink->live_timelines.size(), published);
    }
    EXPECT_FALSE(sink->error.has_value());
    runner->PostTask([&] { source->Close(); });
    environment.RunUntilIdle();
  }
}

TEST(AdaptiveSourceTest, FutureDashPeriodStartsAfterManifestRefresh) {
  const std::string initial_xml = R"(
    <MPD type="dynamic" availabilityStartTime="1970-01-01T00:00:00Z"
         publishTime="1970-01-01T00:00:08Z" minimumUpdatePeriod="PT1S">
      <Period id="p" start="PT10S">
        <AdaptationSet id="v" contentType="video" mimeType="video/mp4">
          <Representation id="r" bandwidth="1000000" codecs="avc1.42E01E">
            <SegmentTemplate timescale="1" duration="2"
                initialization="init.mp4" media="$Number$.m4s"/>
          </Representation>
        </AdaptationSet>
      </Period>
    </MPD>)";
  std::string refreshed_xml = initial_xml;
  refreshed_xml.replace(refreshed_xml.find("00:00:08"), 8, "00:00:12");
  auto parsed = manifest::ParseDashMpd(initial_xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  absl::Time now = absl::UnixEpoch() + absl::Seconds(9);
  base::TestTaskEnvironment environment;
  auto config = MakeConfig(environment);
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(*parsed));
  config.dash_start_delay_ms = 0;
  config.wall_clock = [&now] { return now; };
  auto transport = std::make_shared<RefreshTransport>();
  ScriptRefreshMedia(*transport);
  penumbra::test::HttpScript refresh_script;
  refresh_script.chunks.push_back(
      {.data = penumbra::SharedBytes::Adopt(
           std::vector<uint8_t>(refreshed_xml.begin(), refreshed_xml.end())),
       .arrival_time = absl::ZeroDuration()});
  ASSERT_TRUE(transport->manifest->SetScript(std::move(refresh_script)).ok());
  config.transport = transport;
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&] { source->Open(sink); });
  environment.RunUntilIdle();
  ASSERT_FALSE(sink->error.has_value());
  EXPECT_TRUE(transport->media->Requests().empty());
  EXPECT_FALSE(sink->ended);
  now = absl::UnixEpoch() + absl::Seconds(12);
  environment.FastForwardBy(absl::Seconds(1));
  ASSERT_EQ(transport->manifest->Requests().size(), 1U);
  transport->manifest->Pump();
  environment.RunUntilIdle();
  for (int i = 0; i < 3; ++i) {
    transport->init->Pump();
    transport->media->Pump();
    environment.RunUntilIdle();
  }
  EXPECT_FALSE(sink->error.has_value());
  EXPECT_TRUE(sink->opened);
  EXPECT_FALSE(transport->media->Requests().empty());
  runner->PostTask([&] { source->Close(); });
  environment.RunUntilIdle();
}

class LiveSimTransport final : public penumbra::HttpTransport {
 public:
  LiveSimTransport(std::string mpd, std::vector<uint8_t> init,
                   std::vector<uint8_t> media, std::int64_t segment_seconds)
      : mpd_(std::move(mpd)),
        init_(std::move(init)),
        media_(std::move(media)),
        segment_seconds_(segment_seconds) {}

  absl::StatusOr<std::unique_ptr<penumbra::HttpRequestHandle>> Start(
      penumbra::HttpRequest request,
      std::shared_ptr<penumbra::HttpTransportCallbacks> callbacks) override {
    penumbra::test::HttpScript script;
    std::string body;
    std::vector<uint8_t> bytes;
    if (request.url.starts_with("https://time.example/") &&
        !request.url.ends_with(".mpd") && !request.url.ends_with(".mp4") &&
        !request.url.ends_with(".m4s")) {
      body = absl::FormatTime("%Y-%m-%dT%H:%M:%E3SZ", true_now,
                              absl::UTCTimeZone());
      bytes.assign(body.begin(), body.end());
      time_urls.push_back(request.url);
      ++time_requests;
    } else if (request.url.ends_with(".mpd")) {
      bytes.assign(mpd_.begin(), mpd_.end());
      script.final_url = mpd_final_url;
      ++manifest_requests;
    } else if (request.url.ends_with("init.mp4")) {
      bytes = init_;
    } else if (request.url.ends_with(".m4s")) {
      const std::size_t slash = request.url.rfind('/');
      const std::int64_t number = std::stoll(
          request.url.substr(slash + 1, request.url.size() - slash - 5));
      media_numbers.push_back(number);
      const bool failing = !failing_path.empty() &&
                           request.url.find(failing_path) != std::string::npos;
      const std::int64_t now_seconds = absl::ToUnixSeconds(true_now);
      const bool available = (number + 1) * segment_seconds_ <= now_seconds;
      const bool expired =
          number * segment_seconds_ < now_seconds - kTimeShiftSeconds;
      if (!available) {
        ++unavailable_requests;
      }
      if (failing) {
        script.status = 503;
      } else if (!available || expired) {
        script.status = 404;
      } else {
        bytes = media_;
      }
    }
    urls.push_back(request.url);
    if (!bytes.empty()) {
      script.chunks.push_back(
          {.data = penumbra::SharedBytes::Adopt(std::move(bytes)),
           .arrival_time = absl::ZeroDuration()});
    }
    if (absl::Status status = inner.SetScript(std::move(script));
        !status.ok()) {
      return status;
    }
    return inner.Start(std::move(request), std::move(callbacks));
  }

  absl::Status Stop() override { return inner.Stop(); }

  static constexpr std::int64_t kTimeShiftSeconds = 60;

  penumbra::test::FakeHttpTransport inner;
  absl::Time true_now;
  std::vector<std::int64_t> media_numbers;
  std::vector<std::string> time_urls;
  std::vector<std::string> urls;
  std::string mpd_final_url;
  std::string failing_path;
  int unavailable_requests = 0;
  int manifest_requests = 0;
  int time_requests = 0;

 private:
  std::string mpd_;
  std::vector<uint8_t> init_;
  std::vector<uint8_t> media_;
  std::int64_t segment_seconds_;
};

std::string LivesimTestpicMpd() {
  return R"(
    <MPD xmlns="urn:mpeg:dash:schema:mpd:2011" type="dynamic"
         availabilityStartTime="1970-01-01T00:00:00Z"
         publishTime="1970-01-01T00:00:00Z" minimumUpdatePeriod="PT2S"
         minBufferTime="PT2S" timeShiftBufferDepth="PT1M"
         maxSegmentDuration="PT2.006S">
      <Period id="P0" start="PT0S">
        <AdaptationSet id="1" contentType="video" mimeType="video/mp4"
                       segmentAlignment="true" startWithSAP="1">
          <SegmentTemplate media="$RepresentationID$/$Number$.m4s"
              initialization="$RepresentationID$/init.mp4" duration="2"
              startNumber="0"/>
          <Representation id="V300" bandwidth="300000" width="640"
                          height="360" codecs="avc1.64001e"/>
        </AdaptationSet>
      </Period>
      <UTCTiming schemeIdUri="urn:mpeg:dash:utc:http-xsdate:2014"
                 value="https://time.example/?iso"/>
    </MPD>)";
}

TEST(AdaptiveSourceTest, ARefreshedMpdResolvesUtcTimingAgainstItsOwnUrl) {
  std::string mpd = LivesimTestpicMpd();
  const std::string_view absolute = "https://time.example/?iso";
  mpd.replace(mpd.find(absolute), absolute.size(), "time");
  mpd.insert(mpd.find("<Period"),
             "<Location>https://time.example/b/live.mpd</Location>");
  auto parsed = manifest::ParseDashMpd(mpd, "https://time.example/a/live.mpd");
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  base::TestTaskEnvironment environment;
  auto config = MakeConfig(environment);
  config.manifest_url = "https://time.example/a/live.mpd";
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(*parsed));
  auto transport = std::make_shared<LiveSimTransport>(
      mpd, std::vector<uint8_t>{}, std::vector<uint8_t>{}, 2);
  transport->true_now = absl::FromUnixSeconds(1'700'000'001);
  config.wall_clock = [&transport] { return transport->true_now; };
  config.transport = transport;
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&] { source->Open(sink); });
  for (int step = 0; step < 4; ++step) {
    for (int pump = 0; pump < 4; ++pump) {
      transport->inner.Pump();
      environment.RunUntilIdle();
    }
    transport->true_now += absl::Seconds(2);
    environment.FastForwardBy(absl::Seconds(2));
  }
  ASSERT_GE(transport->time_urls.size(), 2U);
  EXPECT_EQ(transport->time_urls.front(), "https://time.example/a/time");
  EXPECT_EQ(transport->time_urls[1], "https://time.example/b/time");
  EXPECT_EQ(transport->time_urls.back(), "https://time.example/b/time");
  runner->PostTask([&] { source->Close(); });
  environment.RunUntilIdle();
}

TEST(AdaptiveSourceTest, LivesimTestpicNeverRequestsUnavailableSegments) {
  const auto fixture = ReadFixture("fragmented_sidx.mp4");
  const std::array<uint8_t, 4> moof = {'m', 'o', 'o', 'f'};
  const auto box = std::ranges::search(fixture, moof).begin();
  ASSERT_NE(box, fixture.end());
  const auto media_begin = box - 4;
  for (const int skew_seconds : {-30, 0, 30}) {
    SCOPED_TRACE(skew_seconds);
    auto parsed = manifest::ParseDashMpd(LivesimTestpicMpd());
    ASSERT_TRUE(parsed.ok()) << parsed.status();
    base::TestTaskEnvironment environment;
    auto config = MakeConfig(environment);
    config.presentation =
        std::make_shared<const manifest::Presentation>(std::move(*parsed));
    auto transport = std::make_shared<LiveSimTransport>(
        LivesimTestpicMpd(), std::vector<uint8_t>(fixture.begin(), media_begin),
        std::vector<uint8_t>(media_begin, fixture.end()), 2);
    transport->true_now = absl::FromUnixSeconds(1'700'000'001);
    const absl::Duration skew = absl::Seconds(skew_seconds);
    config.wall_clock = [&transport, skew] {
      return transport->true_now + skew;
    };
    config.dash_start_delay_ms = 4000;
    config.transport = transport;
    const auto runner = config.runner;
    auto created = AdaptiveSource::Create(std::move(config));
    ASSERT_TRUE(created.ok()) << created.status();
    auto source = std::move(*created);
    auto sink = std::make_shared<RecordingSink>();
    runner->PostTask([&] { source->Open(sink); });
    for (int step = 0; step < 40; ++step) {
      for (int pump = 0; pump < 4; ++pump) {
        transport->inner.Pump();
        environment.RunUntilIdle();
      }
      transport->true_now += absl::Seconds(2);
      environment.FastForwardBy(absl::Seconds(2));
    }
    EXPECT_FALSE(sink->error.has_value());
    EXPECT_EQ(transport->unavailable_requests, 0);
    EXPECT_GE(transport->manifest_requests, 30);
    EXPECT_GE(transport->time_requests, 30);
    ASSERT_GE(transport->media_numbers.size(), 10U);
    EXPECT_EQ(transport->media_numbers.front(), 849'999'998);
    for (std::size_t i = 1; i < transport->media_numbers.size(); ++i) {
      EXPECT_EQ(transport->media_numbers[i],
                transport->media_numbers[i - 1] + 1);
    }
    runner->PostTask([&] { source->Close(); });
    environment.RunUntilIdle();
  }
}

std::string LivesimMultiPeriodMpd() {
  std::string xml =
      "<MPD type='dynamic' availabilityStartTime='1970-01-01T00:00:00Z' "
      "publishTime='2023-11-14T22:14:04Z' minimumUpdatePeriod='PT2S' "
      "timeShiftBufferDepth='PT1M' maxSegmentDuration='PT2S'>";
  for (const std::int64_t start : {1'699'999'980, 1'700'000'040}) {
    xml += absl::StrCat(
        "<Period id='P", start, "' start='PT", start,
        "S'><AdaptationSet contentType='video' mimeType='video/mp4'>"
        "<SegmentTemplate media='$RepresentationID$/$Number$.m4s' "
        "initialization='$RepresentationID$/init.mp4' duration='2' "
        "startNumber='",
        start / 2, "' presentationTimeOffset='", start,
        "'/><Representation id='V300' bandwidth='300000' "
        "codecs='avc1.64001e'/></AdaptationSet></Period>");
  }
  return xml +
         "<UTCTiming schemeIdUri='urn:mpeg:dash:utc:http-xsdate:2014' "
         "value='https://time.example/?iso'/></MPD>";
}

TEST(AdaptiveSourceTest, LiveMultiPeriodDashPlaysAcrossThePeriodBoundary) {
  const auto fixture = ReadFixture("fragmented_sidx.mp4");
  const std::array<uint8_t, 4> moof = {'m', 'o', 'o', 'f'};
  const auto box = std::ranges::search(fixture, moof).begin();
  ASSERT_NE(box, fixture.end());
  const auto media_begin = box - 4;
  constexpr std::int64_t kBoundary = 1'700'000'040;
  for (const int joined_after : {2, 4, 8, 30}) {
    SCOPED_TRACE(joined_after);
    auto parsed = manifest::ParseDashMpd(LivesimMultiPeriodMpd());
    ASSERT_TRUE(parsed.ok()) << parsed.status();
    base::TestTaskEnvironment environment;
    auto config = MakeConfig(environment);
    config.presentation =
        std::make_shared<const manifest::Presentation>(std::move(*parsed));
    auto transport = std::make_shared<LiveSimTransport>(
        LivesimMultiPeriodMpd(),
        std::vector<uint8_t>(fixture.begin(), media_begin),
        std::vector<uint8_t>(media_begin, fixture.end()), 2);
    transport->true_now = absl::FromUnixSeconds(kBoundary + joined_after);
    config.wall_clock = [&transport] { return transport->true_now; };
    config.dash_start_delay_ms = 6000;
    config.transport = transport;
    const auto runner = config.runner;
    auto created = AdaptiveSource::Create(std::move(config));
    ASSERT_TRUE(created.ok()) << created.status();
    auto source = std::move(*created);
    auto sink = std::make_shared<RecordingSink>();
    runner->PostTask([&] { source->Open(sink); });
    for (int step = 0; step < 8; ++step) {
      for (int pump = 0; pump < 4; ++pump) {
        transport->inner.Pump();
        environment.RunUntilIdle();
      }
      transport->true_now += absl::Seconds(2);
      environment.FastForwardBy(absl::Seconds(2));
    }
    ASSERT_FALSE(sink->error.has_value());
    ASSERT_TRUE(sink->description.live.has_value());
    EXPECT_EQ(sink->description.live->edge,
              penumbra::MediaTime::FromSeconds(kBoundary + joined_after));
    ASSERT_TRUE(sink->description.start_position.has_value());
    EXPECT_EQ(*sink->description.start_position,
              penumbra::MediaTime::FromSeconds(kBoundary + joined_after - 6));
    penumbra::MediaTime previous_edge = sink->description.live->edge;
    ASSERT_FALSE(sink->live_timelines.empty());
    for (const std::optional<LiveTimeline>& timeline : sink->live_timelines) {
      ASSERT_TRUE(timeline.has_value());
      EXPECT_GE(timeline->edge, previous_edge);
      previous_edge = timeline->edge;
    }
    EXPECT_GE(previous_edge,
              penumbra::MediaTime::FromSeconds(kBoundary + joined_after + 12));
    EXPECT_EQ(transport->unavailable_requests, 0);
    ASSERT_FALSE(transport->media_numbers.empty());
    EXPECT_EQ(transport->media_numbers.front(),
              (kBoundary + joined_after - 6) / 2);
    EXPECT_GE(transport->media_numbers.back(),
              (kBoundary + joined_after + 8) / 2);
    for (std::size_t i = 1; i < transport->media_numbers.size(); ++i) {
      EXPECT_EQ(transport->media_numbers[i],
                transport->media_numbers[i - 1] + 1);
    }
    runner->PostTask([&] { source->Close(); });
    environment.RunUntilIdle();
  }
}

struct LiveBaseUrlRun {
  std::vector<std::string> segment_urls;
  int manifest_requests = 0;
  bool failed = false;
};

LiveBaseUrlRun RunLiveWithBaseUrls(std::string_view base_urls,
                                   const std::string& failing_path) {
  const std::string manifest_url = "https://origin.example/live/stream.mpd";
  std::string mpd = LivesimTestpicMpd();
  mpd.insert(mpd.find("<Period"), base_urls);
  const auto fixture = ReadFixture("fragmented_sidx.mp4");
  const std::array<uint8_t, 4> moof = {'m', 'o', 'o', 'f'};
  const auto box = std::ranges::search(fixture, moof).begin();
  EXPECT_NE(box, fixture.end());
  const auto media_begin = box - 4;
  auto parsed = manifest::ParseDashMpd(mpd, manifest_url);
  EXPECT_TRUE(parsed.ok()) << parsed.status();
  if (!parsed.ok()) {
    return {.segment_urls = {}, .manifest_requests = 0, .failed = true};
  }
  base::TestTaskEnvironment environment;
  auto config = MakeConfig(environment);
  config.manifest_url = manifest_url;
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(*parsed));
  config.recovery.backoff.max_attempts = 0;
  auto transport = std::make_shared<LiveSimTransport>(
      mpd, std::vector<uint8_t>(fixture.begin(), media_begin),
      std::vector<uint8_t>(media_begin, fixture.end()), 2);
  transport->true_now = absl::FromUnixSeconds(1'700'000'001);
  transport->mpd_final_url = "https://edge.example/moved/stream.mpd";
  transport->failing_path = failing_path;
  config.wall_clock = [&transport] { return transport->true_now; };
  config.transport = transport;
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  EXPECT_TRUE(created.ok()) << created.status();
  if (!created.ok()) {
    return {.segment_urls = {}, .manifest_requests = 0, .failed = true};
  }
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&] { source->Open(sink); });
  for (int step = 0; step < 8; ++step) {
    for (int pump = 0; pump < 4; ++pump) {
      transport->inner.Pump();
      environment.RunUntilIdle();
    }
    transport->true_now += absl::Seconds(2);
    environment.FastForwardBy(absl::Seconds(2));
  }
  LiveBaseUrlRun run{.segment_urls = {},
                     .manifest_requests = transport->manifest_requests,
                     .failed = sink->error.has_value()};
  for (const std::string& url : transport->urls) {
    if (url.ends_with(".m4s") || url.ends_with("init.mp4")) {
      run.segment_urls.push_back(url);
    }
  }
  runner->PostTask([&] { source->Close(); });
  environment.RunUntilIdle();
  return run;
}

std::vector<std::string> Prefixes(const std::vector<std::string>& urls) {
  std::vector<std::string> prefixes;
  for (const std::string& url : urls) {
    std::string prefix = url.substr(0, url.find("V300/"));
    if (std::ranges::find(prefixes, prefix) == prefixes.end()) {
      prefixes.push_back(std::move(prefix));
    }
  }
  return prefixes;
}

TEST(AdaptiveSourceTest, LiveDashRelativeBaseUrlFollowsTheFetchedManifest) {
  const LiveBaseUrlRun run =
      RunLiveWithBaseUrls("<BaseURL>media/</BaseURL>", "");
  EXPECT_FALSE(run.failed);
  EXPECT_GE(run.manifest_requests, 2);
  EXPECT_EQ(Prefixes(run.segment_urls),
            (std::vector<std::string>{"https://origin.example/live/media/",
                                      "https://edge.example/moved/media/"}));
  ASSERT_FALSE(run.segment_urls.empty());
  EXPECT_TRUE(
      run.segment_urls.back().starts_with("https://edge.example/moved/media/"));
}

TEST(AdaptiveSourceTest, LiveDashKeepsTheFailedBaseUrlOutAcrossARefresh) {
  const LiveBaseUrlRun run = RunLiveWithBaseUrls(
      "<BaseURL>first/</BaseURL><BaseURL>second/</BaseURL>", "/first/");
  EXPECT_FALSE(run.failed);
  EXPECT_GE(run.manifest_requests, 2);
  EXPECT_EQ(Prefixes(run.segment_urls),
            (std::vector<std::string>{"https://origin.example/live/first/",
                                      "https://origin.example/live/second/",
                                      "https://edge.example/moved/second/"}));
  ASSERT_FALSE(run.segment_urls.empty());
  EXPECT_TRUE(run.segment_urls.back().starts_with(
      "https://edge.example/moved/second/"));
}

TEST(AdaptiveSourceTest, LivesimTestpicPublishesTheSlidingTimeShiftWindow) {
  const auto fixture = ReadFixture("fragmented_sidx.mp4");
  const std::array<uint8_t, 4> moof = {'m', 'o', 'o', 'f'};
  const auto box = std::ranges::search(fixture, moof).begin();
  ASSERT_NE(box, fixture.end());
  const auto media_begin = box - 4;
  for (const int skew_seconds : {-30, 0, 30}) {
    SCOPED_TRACE(skew_seconds);
    auto parsed = manifest::ParseDashMpd(LivesimTestpicMpd());
    ASSERT_TRUE(parsed.ok()) << parsed.status();
    base::TestTaskEnvironment environment;
    auto config = MakeConfig(environment);
    config.presentation =
        std::make_shared<const manifest::Presentation>(std::move(*parsed));
    auto transport = std::make_shared<LiveSimTransport>(
        LivesimTestpicMpd(), std::vector<uint8_t>(fixture.begin(), media_begin),
        std::vector<uint8_t>(media_begin, fixture.end()), 2);
    transport->true_now = absl::FromUnixSeconds(1'700'000'001);
    const absl::Duration skew = absl::Seconds(skew_seconds);
    config.wall_clock = [&transport, skew] {
      return transport->true_now + skew;
    };
    config.transport = transport;
    const auto runner = config.runner;
    auto created = AdaptiveSource::Create(std::move(config));
    ASSERT_TRUE(created.ok()) << created.status();
    auto source = std::move(*created);
    auto sink = std::make_shared<RecordingSink>();
    runner->PostTask([&] { source->Open(sink); });
    for (int step = 0; step < 20; ++step) {
      for (int pump = 0; pump < 4; ++pump) {
        transport->inner.Pump();
        environment.RunUntilIdle();
      }
      transport->true_now += absl::Seconds(2);
      environment.FastForwardBy(absl::Seconds(2));
    }
    ASSERT_FALSE(sink->error.has_value());
    ASSERT_TRUE(sink->opened);
    EXPECT_EQ(transport->unavailable_requests, 0);
    EXPECT_FALSE(sink->description.seekable_range.has_value());
    ASSERT_TRUE(sink->description.live.has_value());
    const LiveTimeline opened = *sink->description.live;
    const penumbra::TimeDelta depth = penumbra::TimeDelta::FromSeconds(60);
    const penumbra::TimeDelta segment = penumbra::TimeDelta::FromSeconds(2);
    EXPECT_GE(opened.edge, penumbra::MediaTime::FromSeconds(1'700'000'000));
    EXPECT_EQ(opened.edge - opened.window_start, depth);
    EXPECT_EQ(opened.edge_step, penumbra::TimeDelta::FromMilliseconds(2006));
    EXPECT_EQ(opened.target_latency,
              penumbra::TimeDelta::FromMilliseconds(6018));
    ASSERT_TRUE(sink->description.start_position.has_value());
    EXPECT_LE(opened.edge - *sink->description.start_position,
              opened.target_latency + segment);
    EXPECT_GE(opened.edge - *sink->description.start_position,
              opened.target_latency - segment);

    ASSERT_GE(sink->live_timelines.size(), 10U);
    penumbra::MediaTime previous_edge = opened.edge;
    for (const std::optional<LiveTimeline>& timeline : sink->live_timelines) {
      ASSERT_TRUE(timeline.has_value());
      EXPECT_EQ(timeline->edge - timeline->window_start, depth);
      EXPECT_GT(timeline->edge, previous_edge);
      EXPECT_LE(timeline->edge - previous_edge, segment + segment);
      previous_edge = timeline->edge;
    }
    const penumbra::MediaTime true_edge = penumbra::MediaTime::FromSeconds(
        absl::ToUnixSeconds(transport->true_now) / 2 * 2);
    EXPECT_LE(true_edge - previous_edge, segment);
    EXPECT_GE(true_edge, previous_edge);
    EXPECT_TRUE(sink->seekable_ranges.empty());
    runner->PostTask([&] { source->Close(); });
    environment.RunUntilIdle();
  }
}

std::string LivesimTestpicMpdWithoutUpdates() {
  std::string xml = LivesimTestpicMpd();
  const std::string attribute = " minimumUpdatePeriod=\"PT2S\"";
  const std::size_t at = xml.find(attribute);
  if (at != std::string::npos) {
    xml.erase(at, attribute.size());
  }
  return xml;
}

struct LiveSeriesRun {
  int manifest_requests = 0;
  int unavailable_requests = 0;
  std::vector<std::int64_t> media_numbers;
  std::vector<penumbra::MediaTime> edges;
  bool failed = false;
};

LiveSeriesRun RunLiveSeries(const std::string& mpd, int steps) {
  const auto fixture = ReadFixture("fragmented_sidx.mp4");
  const std::array<uint8_t, 4> moof = {'m', 'o', 'o', 'f'};
  const auto box = std::ranges::search(fixture, moof).begin();
  EXPECT_NE(box, fixture.end());
  const auto media_begin = box - 4;
  auto parsed = manifest::ParseDashMpd(mpd);
  EXPECT_TRUE(parsed.ok()) << parsed.status();
  base::TestTaskEnvironment environment;
  auto config = MakeConfig(environment);
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(*parsed));
  auto transport = std::make_shared<LiveSimTransport>(
      mpd, std::vector<uint8_t>(fixture.begin(), media_begin),
      std::vector<uint8_t>(media_begin, fixture.end()), 2);
  transport->true_now = absl::FromUnixSeconds(1'700'000'001);
  config.wall_clock = [&transport] { return transport->true_now; };
  config.dash_start_delay_ms = 4000;
  config.transport = transport;
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  EXPECT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&] { source->Open(sink); });
  std::optional<penumbra::MediaTime> playhead;
  for (int step = 0; step < steps; ++step) {
    for (int pump = 0; pump < 4; ++pump) {
      runner->PostTask([&source] { source->RequestSamples(1, 1, 25); });
      environment.RunUntilIdle();
      transport->inner.Pump();
      environment.RunUntilIdle();
    }
    if (!playhead.has_value() && sink->description.start_position.has_value()) {
      playhead = sink->description.start_position;
    }
    if (playhead.has_value()) {
      *playhead = *playhead + penumbra::TimeDelta::FromSeconds(2);
      sink->position = *playhead;
    }
    transport->true_now += absl::Seconds(2);
    environment.FastForwardBy(absl::Seconds(2));
  }
  LiveSeriesRun run;
  run.manifest_requests = transport->manifest_requests;
  run.unavailable_requests = transport->unavailable_requests;
  run.media_numbers = transport->media_numbers;
  run.failed = sink->error.has_value();
  if (sink->description.live.has_value()) {
    run.edges.push_back(sink->description.live->edge);
  }
  for (const std::optional<LiveTimeline>& timeline : sink->live_timelines) {
    if (timeline.has_value()) {
      run.edges.push_back(timeline->edge);
    }
  }
  runner->PostTask([&] { source->Close(); });
  environment.RunUntilIdle();
  return run;
}

TEST(AdaptiveSourceTest, ADynamicMpdWithoutUpdatesKeepsExtendingItsSegments) {
  const LiveSeriesRun run =
      RunLiveSeries(LivesimTestpicMpdWithoutUpdates(), 40);
  EXPECT_FALSE(run.failed);
  EXPECT_EQ(run.manifest_requests, 0);
  EXPECT_EQ(run.unavailable_requests, 0);
  ASSERT_GE(run.media_numbers.size(), 30U);
  EXPECT_EQ(run.media_numbers.front(), 849'999'998);
  for (std::size_t i = 1; i < run.media_numbers.size(); ++i) {
    EXPECT_EQ(run.media_numbers[i], run.media_numbers[i - 1] + 1);
  }
  const std::int64_t last_available =
      (absl::ToUnixSeconds(absl::FromUnixSeconds(1'700'000'001) +
                           absl::Seconds(80)) /
       2) -
      1;
  EXPECT_GE(run.media_numbers.back(), last_available - 2);
  EXPECT_LE(run.media_numbers.back(), last_available);
  ASSERT_GE(run.edges.size(), 30U);
  for (std::size_t i = 1; i < run.edges.size(); ++i) {
    EXPECT_GE(run.edges[i], run.edges[i - 1]);
  }
  EXPECT_LE(run.edges.back(),
            penumbra::MediaTime::FromSeconds((last_available * 2) + 2));
}

TEST(AdaptiveSourceTest, ADynamicMpdWithUpdatesStillRefreshesTheManifest) {
  const LiveSeriesRun run = RunLiveSeries(LivesimTestpicMpd(), 40);
  EXPECT_FALSE(run.failed);
  EXPECT_EQ(run.unavailable_requests, 0);
  EXPECT_GE(run.manifest_requests, 30);
  EXPECT_LE(run.manifest_requests, 41);
  ASSERT_GE(run.media_numbers.size(), 30U);
  for (std::size_t i = 1; i < run.media_numbers.size(); ++i) {
    EXPECT_EQ(run.media_numbers[i], run.media_numbers[i - 1] + 1);
  }
}

TEST(AdaptiveSourceTest, TheDeviceClockSourceRequestsNoUtcTiming) {
  const auto fixture = ReadFixture("fragmented_sidx.mp4");
  const std::array<uint8_t, 4> moof = {'m', 'o', 'o', 'f'};
  const auto box = std::ranges::search(fixture, moof).begin();
  ASSERT_NE(box, fixture.end());
  const auto media_begin = box - 4;
  for (const bool device : {false, true}) {
    SCOPED_TRACE(device);
    auto parsed = manifest::ParseDashMpd(LivesimTestpicMpd());
    ASSERT_TRUE(parsed.ok()) << parsed.status();
    base::TestTaskEnvironment environment;
    auto config = MakeConfig(environment);
    config.presentation =
        std::make_shared<const manifest::Presentation>(std::move(*parsed));
    auto transport = std::make_shared<LiveSimTransport>(
        LivesimTestpicMpd(), std::vector<uint8_t>(fixture.begin(), media_begin),
        std::vector<uint8_t>(media_begin, fixture.end()), 2);
    transport->true_now = absl::FromUnixSeconds(1'700'000'001);
    config.wall_clock = [&transport] { return transport->true_now; };
    settings::Store store(settings::GetRegistry(), settings::Platform::kLinux);
    if (device) {
      ASSERT_TRUE(store
                      .Set(settings::Layer::kIntegrator,
                           settings::kLiveClockSyncSource,
                           settings::LiveClockSyncSource::kDevice)
                      .ok());
    }
    config.settings = store.TakeSnapshot();
    config.transport = transport;
    const auto runner = config.runner;
    auto created = AdaptiveSource::Create(std::move(config));
    ASSERT_TRUE(created.ok()) << created.status();
    auto source = std::move(*created);
    auto sink = std::make_shared<RecordingSink>();
    runner->PostTask([&] { source->Open(sink); });
    for (int step = 0; step < 6; ++step) {
      for (int pump = 0; pump < 4; ++pump) {
        transport->inner.Pump();
        environment.RunUntilIdle();
      }
      transport->true_now += absl::Seconds(2);
      environment.FastForwardBy(absl::Seconds(2));
    }
    EXPECT_FALSE(sink->error.has_value());
    EXPECT_TRUE(sink->opened);
    EXPECT_EQ(transport->unavailable_requests, 0);
    if (device) {
      EXPECT_EQ(transport->time_requests, 0);
    } else {
      EXPECT_GT(transport->time_requests, 0);
    }
    runner->PostTask([&] { source->Close(); });
    environment.RunUntilIdle();
  }
}

TEST(AdaptiveSourceTest, DashRefreshAndSegmentsShareCmcdSession) {
  const std::string xml = CmcdLiveMpd();
  for (const bool enabled : {false, true}) {
    for (const bool query : {false, true}) {
      auto parsed = manifest::ParseDashMpd(xml);
      ASSERT_TRUE(parsed.ok()) << parsed.status();
      base::TestTaskEnvironment environment;
      auto config = MakeConfig(environment);
      config.presentation =
          std::make_shared<const manifest::Presentation>(std::move(*parsed));
      config.cmcd =
          CmcdOptions{.enabled = enabled, .query = query, .content_id = {}};
      config.wall_clock = [] { return absl::UnixEpoch() + absl::Seconds(10); };
      auto transport = std::make_shared<RefreshTransport>();
      ScriptRefreshMedia(*transport);
      config.transport = transport;
      auto runner = config.runner;
      auto created = AdaptiveSource::Create(std::move(config));
      ASSERT_TRUE(created.ok()) << created.status();
      auto source = std::move(*created);
      auto sink = std::make_shared<RecordingSink>();
      runner->PostTask([&] { source->Open(sink); });
      environment.RunUntilIdle();
      environment.FastForwardBy(absl::Seconds(1));
      const auto manifests = transport->manifest->Requests();
      ASSERT_EQ(manifests.size(), 1U);
      const auto segments = transport->media->Requests();
      ASSERT_FALSE(segments.empty());
      const auto& request = manifests.front();
      if (!enabled) {
        EXPECT_EQ(request.url, "https://cdn.example/manifest.mpd");
        EXPECT_TRUE(request.headers.empty());
        EXPECT_EQ(segments.front().url.find("CMCD="), std::string::npos);
        EXPECT_TRUE(segments.front().headers.empty());
      } else if (query) {
        const auto pos = request.url.find("sid%3D%22");
        ASSERT_NE(pos, std::string::npos);
        const std::string id = request.url.substr(pos + 9, 32);
        EXPECT_NE(request.url.find("ot%3Dm%2Csf%3Dd"), std::string::npos);
        EXPECT_NE(request.url.find("%2Cst%3Dl"), std::string::npos);
        EXPECT_NE(segments.front().url.find("%2Cst%3Dl"), std::string::npos);
        EXPECT_NE(segments.front().url.find("sid%3D%22" + id + "%22"),
                  std::string::npos);
        EXPECT_TRUE(request.headers.empty());
      } else {
        const auto session = std::ranges::find_if(
            request.headers,
            [](const auto& header) { return header.name == "CMCD-Session"; });
        ASSERT_NE(session, request.headers.end());
        const auto segment_session = std::ranges::find_if(
            segments.front().headers,
            [](const auto& header) { return header.name == "CMCD-Session"; });
        ASSERT_NE(segment_session, segments.front().headers.end());
        EXPECT_EQ(session->value, segment_session->value);
        EXPECT_NE(session->value.find(",st=l"), std::string::npos);
        EXPECT_TRUE(
            std::ranges::any_of(request.headers, [](const auto& header) {
              return header.name == "CMCD-Object" && header.value == "ot=m";
            }));
        EXPECT_EQ(request.url.find("CMCD="), std::string::npos);
      }
      runner->PostTask([&] { source->Close(); });
      environment.RunUntilIdle();
    }
  }
}

TEST(AdaptiveSourceTest, FailoverAfterLiveEndsUsesUpdatedTrackAndCmcdType) {
  for (const bool query : {false, true}) {
    auto parsed = manifest::ParseDashMpd(CmcdLiveMpd());
    ASSERT_TRUE(parsed.ok()) << parsed.status();
    manifest::Period period = *parsed->periods.front();
    manifest::SwitchingSet set = *period.switching_sets.front();
    manifest::Track track = *set.tracks.front();
    auto* extension =
        std::get_if<manifest::DashTrackExtension>(&track.extension);
    ASSERT_NE(extension, nullptr);
    extension->base_urls = {"https://primary.example/path/",
                            "https://backup.example/path/"};
    track.segments = MakeTrackAt(track.id.Value(), penumbra::StreamType::kVideo,
                                 4, "old.m4s")
                         ->segments;
    set.tracks.front() = manifest::Freeze(track);
    period.switching_sets.front() = manifest::Freeze(set);
    parsed->periods.front() = manifest::Freeze(period);

    manifest::Presentation ended = *parsed;
    ended.type = manifest::PresentationType::kStatic;
    ended.duration = penumbra::TimeDelta::FromSeconds(12);
    track.segments = MakeTrackAt(track.id.Value(), penumbra::StreamType::kVideo,
                                 4, "updated.m4s")
                         ->segments;
    set.tracks.front() = manifest::Freeze(std::move(track));
    period.switching_sets.front() = manifest::Freeze(std::move(set));
    ended.periods.front() = manifest::Freeze(std::move(period));

    base::TestTaskEnvironment environment;
    auto config = MakeConfig(environment);
    config.presentation =
        std::make_shared<const manifest::Presentation>(std::move(*parsed));
    config.cmcd =
        CmcdOptions{.enabled = true, .query = query, .content_id = {}};
    config.wall_clock = [] { return absl::UnixEpoch() + absl::Seconds(10); };
    auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
    config.transport = transport;
    auto runner = config.runner;
    auto created = AdaptiveSource::Create(std::move(config));
    ASSERT_TRUE(created.ok()) << created.status();
    auto source = std::move(*created);
    auto sink = std::make_shared<RecordingSink>();
    runner->PostTask([&] { source->Open(sink); });
    environment.RunUntilIdle();
    const auto initial_requests = transport->Requests();
    ASSERT_FALSE(initial_requests.empty());
    if (query) {
      EXPECT_NE(initial_requests.front().url.find("%2Cst%3Dl"),
                std::string::npos);
    } else {
      EXPECT_TRUE(std::ranges::any_of(
          initial_requests.front().headers, [](const auto& header) {
            return header.name == "CMCD-Session" &&
                   header.value.find(",st=l") != std::string::npos;
          }));
    }

    penumbra::test::HttpScript failure;
    failure.status = 403;
    ASSERT_TRUE(transport->SetScript(std::move(failure)).ok());
    runner->PostTask([&] {
      EXPECT_TRUE(source
                      ->UpdatePresentation(
                          std::make_shared<const manifest::Presentation>(ended))
                      .ok());
      source->Seek(1, penumbra::MediaTime::FromSeconds(4));
    });
    environment.RunUntilIdle();
    for (int i = 0; i < 20; ++i) {
      const auto requests = transport->Requests();
      if (std::ranges::any_of(requests, [](const auto& request) {
            return request.url.starts_with("https://backup.example/");
          })) {
        break;
      }
      transport->Pump(1);
      environment.RunUntilIdle();
    }
    const auto requests = transport->Requests();
    const auto backup = std::ranges::find_if(requests, [](const auto& request) {
      return request.url.starts_with("https://backup.example/");
    });
    ASSERT_NE(backup, requests.end());
    EXPECT_NE(backup->url.find("/updated.m4s"), std::string::npos);
    if (query) {
      EXPECT_NE(backup->url.find("%2Cst%3Dv"), std::string::npos);
    } else {
      EXPECT_TRUE(std::ranges::any_of(backup->headers, [](const auto& header) {
        return header.name == "CMCD-Session" &&
               header.value.find(",st=v") != std::string::npos;
      }));
    }
    runner->PostTask([&] { source->Close(); });
    environment.RunUntilIdle();
  }
}

TEST(AdaptiveSourceTest, TransientDashRefreshFailureRetriesWithoutSourceError) {
  auto parsed = manifest::ParseDashMpd(CmcdLiveMpd());
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  base::TestTaskEnvironment environment;
  auto config = MakeConfig(environment);
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(*parsed));
  config.cmcd = CmcdOptions{.enabled = true, .query = true, .content_id = {}};
  config.wall_clock = [] { return absl::UnixEpoch() + absl::Seconds(10); };
  auto transport = std::make_shared<RefreshTransport>();
  ScriptRefreshMedia(*transport);
  penumbra::test::HttpScript failure;
  failure.failure = absl::UnavailableError("temporary network failure");
  ASSERT_TRUE(transport->manifest->SetScript(std::move(failure)).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&] { source->Open(sink); });
  environment.RunUntilIdle();
  environment.FastForwardBy(absl::Seconds(1));
  ASSERT_EQ(transport->manifest->Requests().size(), 1U);
  transport->manifest->Pump();
  environment.RunUntilIdle();
  EXPECT_FALSE(sink->error.has_value());
  environment.FastForwardBy(absl::Seconds(2));
  EXPECT_EQ(transport->manifest->Requests().size(), 2U);
  EXPECT_FALSE(sink->error.has_value());
  runner->PostTask([&] { source->Close(); });
  environment.RunUntilIdle();
}

TEST(AdaptiveSourceTest, ReportsDashRefreshCmcdConfigurationError) {
  auto parsed = manifest::ParseDashMpd(CmcdLiveMpd());
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  base::TestTaskEnvironment environment;
  auto config = MakeConfig(environment);
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(*parsed));
  config.manifest_url = "https://cdn.example/manifest.mpd?%43MCD=existing";
  config.cmcd = CmcdOptions{.enabled = true, .query = true, .content_id = {}};
  config.wall_clock = [] { return absl::UnixEpoch() + absl::Seconds(10); };
  auto transport = std::make_shared<RefreshTransport>();
  ScriptRefreshMedia(*transport);
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&] { source->Open(sink); });
  environment.RunUntilIdle();
  environment.FastForwardBy(absl::Seconds(1));
  EXPECT_TRUE(sink->error.has_value());
  EXPECT_TRUE(transport->manifest->Requests().empty());
  runner->PostTask([&] { source->Close(); });
  environment.RunUntilIdle();
}

TEST(AdaptiveSourceTest, RedirectedRefreshKeepsPendingSeekOnCommittedBaseUrl) {
  const std::string initial_xml = R"(
    <MPD xmlns="urn:mpeg:dash:schema:mpd:2011" type="dynamic"
         availabilityStartTime="1970-01-01T00:00:00Z"
         minimumUpdatePeriod="PT1S" suggestedPresentationDelay="PT4S">
      <Period id="first" start="PT0S" duration="PT4S">
        <AdaptationSet id="v" contentType="video" mimeType="video/mp4">
          <Representation id="first-video" bandwidth="1000000" codecs="avc1.42E01E">
            <SegmentTemplate timescale="1" duration="4"
                initialization="init.mp4" media="first-$Number$.m4s"/>
          </Representation>
        </AdaptationSet>
      </Period>
      <Period id="second" start="PT4S" duration="PT4S">
        <AdaptationSet id="v" contentType="video" mimeType="video/mp4">
          <Representation id="second-video" bandwidth="1000000" codecs="avc1.42E01E">
            <SegmentTemplate timescale="1" duration="4"
                initialization="init.mp4" media="second-$Number$.m4s"/>
          </Representation>
        </AdaptationSet>
      </Period>
    </MPD>)";
  std::string refreshed_xml = initial_xml;
  const auto type = refreshed_xml.find(R"(type="dynamic")");
  refreshed_xml.replace(type, std::string(R"(type="dynamic")").size(),
                        R"(type="static" mediaPresentationDuration="PT12S")");
  const auto second_duration = refreshed_xml.find(
      R"(<Period id="second" start="PT4S" duration="PT4S">)");
  refreshed_xml.replace(
      second_duration,
      std::string(R"(<Period id="second" start="PT4S" duration="PT4S">)")
          .size(),
      R"(<Period id="second" start="PT4S" duration="PT8S">)");
  auto parsed = manifest::ParseDashMpd(initial_xml);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  base::TestTaskEnvironment environment;
  auto config = MakeConfig(environment);
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(*parsed));
  config.manifest_url = "https://origin.example/old/manifest.mpd";
  config.wall_clock = [] { return absl::UnixEpoch() + absl::Seconds(10); };
  auto transport = std::make_shared<RefreshTransport>();
  ScriptRefreshMedia(*transport);
  penumbra::test::HttpScript refresh_script;
  refresh_script.final_url = "https://redirect.example/new/manifest.mpd";
  refresh_script.chunks.push_back(
      {.data = penumbra::SharedBytes::Adopt(
           std::vector<uint8_t>(refreshed_xml.begin(), refreshed_xml.end())),
       .arrival_time = absl::ZeroDuration()});
  ASSERT_TRUE(transport->manifest->SetScript(std::move(refresh_script)).ok());
  config.transport = transport;
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&] { source->Open(sink); });
  environment.RunUntilIdle();
  for (int i = 0; i < 3; ++i) {
    transport->init->Pump();
    transport->media->Pump();
    environment.RunUntilIdle();
  }
  ASSERT_FALSE(sink->error.has_value())
      << "init requests: " << transport->init->Requests().size()
      << ", media requests: " << transport->media->Requests().size()
      << ", manifest requests: " << transport->manifest->Requests().size();
  ASSERT_TRUE(sink->opened);
  environment.FastForwardBy(absl::Seconds(1));
  ASSERT_EQ(transport->manifest->Requests().size(), 1U);
  bool refreshed = false;
  sink->on_open = [&] {
    if (refreshed) {
      return;
    }
    refreshed = true;
    source->Seek(3, penumbra::MediaTime::FromSeconds(4));
    source->RequestSamples(3, 1, std::numeric_limits<size_t>::max());
    transport->manifest->Pump();
  };
  runner->PostTask([&] { source->Seek(2, penumbra::MediaTime::Zero()); });
  environment.RunUntilIdle();
  EXPECT_TRUE(refreshed);
  const auto requests = transport->media->Requests();
  EXPECT_TRUE(std::ranges::any_of(requests, [](const auto& request) {
    return request.url == "https://origin.example/old/second-1.m4s";
  }));
  EXPECT_FALSE(std::ranges::any_of(requests, [](const auto& request) {
    return request.url == "https://redirect.example/new/second-1.m4s";
  }));
  for (int i = 0; i < 5; ++i) {
    transport->init->Pump();
    transport->media->Pump();
    environment.RunUntilIdle();
  }
  const auto final_requests = transport->media->Requests();
  EXPECT_TRUE(std::ranges::any_of(final_requests, [](const auto& request) {
    return request.url == "https://redirect.example/new/second-2.m4s";
  }));
  EXPECT_FALSE(std::ranges::any_of(final_requests, [](const auto& request) {
    return request.url == "https://origin.example/old/second-2.m4s";
  }));
  EXPECT_FALSE(sink->error.has_value());
  EXPECT_FALSE(sink->samples.empty());
  EXPECT_EQ(sink->changed_duration, penumbra::MediaTime::FromSeconds(12));
  const auto previous_requests = transport->media->Requests().size();
  runner->PostTask([&] {
    source->Seek(4, penumbra::MediaTime::Zero());
    source->RequestSamples(4, 1, std::numeric_limits<size_t>::max());
  });
  environment.RunUntilIdle();
  ASSERT_GT(transport->media->Requests().size(), previous_requests);
  EXPECT_EQ(transport->media->Requests().back().url,
            "https://redirect.example/new/first-1.m4s");
  EXPECT_EQ(source->SelectedVideoTrackId(), "dash/v/first-video");
  transport->init->Pump();
  transport->media->Pump();
  environment.RunUntilIdle();
  EXPECT_FALSE(sink->error.has_value());
  EXPECT_EQ(sink->sample_tickets.back(), 4U);
  source->Close();
}

TEST(AdaptiveSourceTest, DashFastSeekUsesTheDestinationPeriodIndex) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeTwoPeriodVideoConfig(environment);
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  const auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();

  for (const FastSeekSnap snap :
       {FastSeekSnap::kPrevious, FastSeekSnap::kNearest}) {
    const SeekPoint point = source->ResolveSeek(
        penumbra::MediaTime::FromSeconds(5), SeekMode::kFast, snap);
    EXPECT_EQ(point.presentation_time, penumbra::MediaTime::FromSeconds(5));
    EXPECT_EQ(point.decode_time, penumbra::MediaTime::FromSeconds(4));
  }
  runner->PostTask(
      [&source] { source->Seek(1, penumbra::MediaTime::FromSeconds(4)); });
  environment.RunUntilIdle();
  for (const FastSeekSnap snap :
       {FastSeekSnap::kPrevious, FastSeekSnap::kNearest}) {
    const SeekPoint point = source->ResolveSeek(
        penumbra::MediaTime::FromSeconds(1), SeekMode::kFast, snap);
    EXPECT_EQ(point.presentation_time, penumbra::MediaTime::FromSeconds(1));
    EXPECT_EQ(point.decode_time, penumbra::MediaTime::Zero());
  }
  source->Close();
}

TEST(AdaptiveSourceTest, DashInitialDescriptionListsOnlyActivePeriodTracks) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeTwoPeriodVideoConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  manifest::Period second = *presentation.periods.back();
  manifest::SwitchingSet video = *second.switching_sets.front();
  video.tracks.front() =
      MakeTrackAt("second-video", penumbra::StreamType::kVideo, 4,
                  "https://cdn.example/second.m4s");
  second.switching_sets.front() = manifest::Freeze(std::move(video));
  presentation.periods.back() = manifest::Freeze(std::move(second));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  config.initial_position = penumbra::MediaTime::FromSeconds(4);
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  penumbra::test::HttpScript script;
  penumbra::HttpChunk chunk;
  chunk.data = penumbra::SharedBytes::Adopt(ReadFixture("fragmented_sidx.mp4"));
  ASSERT_FALSE(chunk.data.empty());
  script.chunks.push_back(std::move(chunk));
  ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
  config.transport = transport;
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&] { source->Open(sink); });
  environment.RunUntilIdle();
  transport->Pump();
  environment.RunUntilIdle();
  ASSERT_TRUE(sink->opened);
  ASSERT_EQ(sink->description.video_tracks.size(), 1U);
  EXPECT_EQ(sink->description.video_tracks.front().id, "second-video");
  EXPECT_TRUE(sink->description.video_tracks.front().selected);
  source->Close();
}

TEST(AdaptiveSourceTest, DashRefreshKeepsTheSelectedTracksOwningPeriod) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeTwoPeriodVideoConfig(environment);
  config.fetch.max_media_requests_per_stream = 4;
  const auto transport =
      std::static_pointer_cast<penumbra::test::FakeHttpTransport>(
          config.transport);
  manifest::Presentation refreshed = *config.presentation;
  refreshed.duration = penumbra::TimeDelta::FromSeconds(12);
  manifest::Period second = *refreshed.periods.back();
  second.duration = penumbra::TimeDelta::FromSeconds(8);
  manifest::SwitchingSet video = *second.switching_sets.front();
  video.tracks.front() =
      MakeTrackAt("video", penumbra::StreamType::kVideo, 8,
                  "https://cdn.example/refreshed-second.m4s");
  second.switching_sets.front() = manifest::Freeze(std::move(video));
  refreshed.periods.back() = manifest::Freeze(std::move(second));
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  const auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  runner->PostTask(
      [&source] { source->Seek(1, penumbra::MediaTime::FromSeconds(4)); });
  environment.RunUntilIdle();

  runner->PostTask([&source, &refreshed] {
    EXPECT_TRUE(
        source
            ->UpdatePresentation(
                std::make_shared<const manifest::Presentation>(refreshed))
            .ok());
  });
  environment.RunUntilIdle();
  EXPECT_TRUE(std::ranges::any_of(transport->Requests(), [](const auto& req) {
    return req.url == "https://cdn.example/refreshed-second.m4s";
  }));
  source->Close();
}

TEST(AdaptiveSourceTest, DashRefreshDoesNotReplaceAMissingSelectedPeriod) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeTwoPeriodVideoConfig(environment);
  manifest::Presentation refreshed = *config.presentation;
  refreshed.periods.pop_back();
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  const auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  runner->PostTask(
      [&source] { source->Seek(1, penumbra::MediaTime::FromSeconds(4)); });
  environment.RunUntilIdle();
  runner->PostTask([&source, &refreshed] {
    EXPECT_EQ(source
                  ->UpdatePresentation(
                      std::make_shared<const manifest::Presentation>(refreshed))
                  .code(),
              absl::StatusCode::kNotFound);
  });
  environment.RunUntilIdle();
  source->Close();
}

TEST(AdaptiveSourceTest, RefreshReconcilesAutomaticVideoWhileManuallySelected) {
  enum class Change { kUpdated, kRemoved, kMoved };
  for (const auto protocol :
       {manifest::Protocol::kDash, manifest::Protocol::kHls}) {
    for (const auto change :
         {Change::kUpdated, Change::kRemoved, Change::kMoved}) {
      SCOPED_TRACE(testing::Message()
                   << "protocol=" << static_cast<int>(protocol)
                   << " change=" << static_cast<int>(change));
      base::TestTaskEnvironment environment;
      AdaptiveSourceConfig config = MakeConfig(environment);
      manifest::Presentation presentation = *config.presentation;
      presentation.protocol = protocol;
      manifest::Period period = *presentation.periods.front();
      manifest::SwitchingSet video = *period.switching_sets.front();
      video.tracks.push_back(MakeVideoTrack("m4s", 3, "video-high"));
      period.switching_sets.front() = manifest::Freeze(video);
      presentation.periods.front() = manifest::Freeze(period);
      config.presentation =
          std::make_shared<const manifest::Presentation>(presentation);
      auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
      config.transport = transport;
      const auto runner = config.runner;
      auto created = AdaptiveSource::Create(std::move(config));
      ASSERT_TRUE(created.ok()) << created.status();
      auto source = std::move(*created);
      const auto sink = std::make_shared<RecordingSink>();
      runner->PostTask([&] {
        source->Open(sink);
        EXPECT_TRUE(source->SelectVideoTrack("video-high"));
      });
      environment.RunUntilIdle();
      ASSERT_EQ(source->SelectedVideoTrackId(), "video-high");

      if (change != Change::kUpdated) {
        if (change == Change::kMoved) {
          manifest::SwitchingSet other;
          other.id = manifest::SwitchingSetId("other");
          other.type = penumbra::StreamType::kVideo;
          other.tracks.push_back(video.tracks.front());
          period.switching_sets.push_back(manifest::Freeze(std::move(other)));
        }
        video.tracks.erase(video.tracks.begin());
      } else {
        video.tracks.front() =
            MakeTrackAt("video", penumbra::StreamType::kVideo, 2,
                        "https://cdn.example/refreshed-video.m4s");
      }
      period.switching_sets.front() = manifest::Freeze(std::move(video));
      presentation.periods.front() = manifest::Freeze(std::move(period));
      runner->PostTask([&] {
        EXPECT_TRUE(source
                        ->UpdatePresentation(
                            std::make_shared<const manifest::Presentation>(
                                presentation))
                        .ok());
        EXPECT_TRUE(source->ClearVideoTrackSelection());
      });
      environment.RunUntilIdle();
      EXPECT_EQ(source->SelectedVideoTrackId(),
                change != Change::kUpdated ? "video-high" : "video");
      if (change == Change::kUpdated) {
        EXPECT_EQ(source
                      ->ResolveSeek(penumbra::MediaTime::FromSeconds(3),
                                    SeekMode::kFast, FastSeekSnap::kPrevious)
                      .decode_time,
                  penumbra::MediaTime::FromSeconds(2));
      }
      source->Close();
    }
  }
}

TEST(AdaptiveSourceTest, HlsRenditionSelectionStillSearchesAcrossPeriods) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeTwoPeriodVideoConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  presentation.protocol = manifest::Protocol::kHls;
  manifest::Period first = *presentation.periods.front();
  manifest::SwitchingSet video = *first.switching_sets.front();
  manifest::Track video_track = *video.tracks.front();
  video_track.allowed_audio.emplace_back("audio");
  video.tracks.front() = manifest::Freeze(std::move(video_track));
  first.switching_sets.front() = manifest::Freeze(std::move(video));
  manifest::SwitchingSet first_audio;
  first_audio.id = manifest::SwitchingSetId("audio");
  first_audio.type = penumbra::StreamType::kAudio;
  first_audio.tracks.push_back(
      MakeTrackAt("audio-first", penumbra::StreamType::kAudio, 0,
                  "https://cdn.example/audio-first.m4s"));
  first.switching_sets.push_back(manifest::Freeze(std::move(first_audio)));
  presentation.periods.front() = manifest::Freeze(std::move(first));
  manifest::Period second = *presentation.periods.back();
  manifest::SwitchingSet audio;
  audio.id = manifest::SwitchingSetId("audio");
  audio.type = penumbra::StreamType::kAudio;
  audio.tracks.push_back(MakeTrackAt("audio-second",
                                     penumbra::StreamType::kAudio, 4,
                                     "https://cdn.example/audio-second.m4s"));
  second.switching_sets.push_back(manifest::Freeze(std::move(audio)));
  presentation.periods.back() = manifest::Freeze(std::move(second));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  const auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] {
    source->Open(sink);
    EXPECT_TRUE(source->SelectAudioTrack("audio-second"));
  });
  environment.RunUntilIdle();
  EXPECT_EQ(source->SelectedAudioTrackId(), "audio-second");
  source->Close();
}

TEST(AdaptiveSourceTest, DashSeekWithoutAPeriodClearsSelectionAndRecovery) {
  for (const int64_t seconds : {-1, 5, 13}) {
    SCOPED_TRACE(seconds);
    base::TestTaskEnvironment environment;
    AdaptiveSourceConfig config = MakeGappedDashConfig(environment);
    const auto transport =
        std::static_pointer_cast<penumbra::test::FakeHttpTransport>(
            config.transport);
    const auto runner = config.runner;
    auto created = AdaptiveSource::Create(std::move(config));
    ASSERT_TRUE(created.ok()) << created.status();
    auto source = std::move(*created);
    const auto sink = std::make_shared<RecordingSink>();
    runner->PostTask([&source, sink] { source->Open(sink); });
    environment.RunUntilIdle();
    ASSERT_EQ(source->SelectedVideoTrackId(), "video");
    const size_t request_count = transport->Requests().size();
    const penumbra::MediaTime position =
        penumbra::MediaTime::FromSeconds(seconds);
    for (const FastSeekSnap snap :
         {FastSeekSnap::kPrevious, FastSeekSnap::kNearest}) {
      EXPECT_EQ(
          source->ResolveSeek(position, SeekMode::kFast, snap).decode_time,
          position);
    }
    runner->PostTask([&source, position] { source->Seek(2, position); });
    environment.RunUntilIdle();
    EXPECT_TRUE(sink->error.has_value());
    EXPECT_TRUE(source->SelectedVideoTrackId().empty());
    EXPECT_TRUE(source->SelectedAudioTrackId().empty());
    runner->PostTask([&source] {
      EXPECT_FALSE(source->OnPlaylistFailover(fetch::StreamKind::kVideo));
      EXPECT_FALSE(source->OnPlaylistFailover(fetch::StreamKind::kAudio));
      EXPECT_FALSE(source->SelectVideoTrack("video"));
      source->RequestSamples(2, 1, std::numeric_limits<size_t>::max());
    });
    environment.RunUntilIdle();
    transport->Pump();
    environment.RunUntilIdle();
    EXPECT_EQ(transport->Requests().size(), request_count);
    EXPECT_TRUE(sink->samples.empty());
    source->Close();
  }
}

TEST(AdaptiveSourceTest, InitialDashPositionWithoutAPeriodFailsBeforeFetching) {
  for (const int64_t seconds : {-1, 5, 13}) {
    SCOPED_TRACE(seconds);
    base::TestTaskEnvironment environment;
    AdaptiveSourceConfig config = MakeGappedDashConfig(environment);
    config.initial_position = penumbra::MediaTime::FromSeconds(seconds);
    const auto transport =
        std::static_pointer_cast<penumbra::test::FakeHttpTransport>(
            config.transport);
    const auto runner = config.runner;
    auto created = AdaptiveSource::Create(std::move(config));
    ASSERT_TRUE(created.ok()) << created.status();
    auto source = std::move(*created);
    const auto sink = std::make_shared<RecordingSink>();
    runner->PostTask([&source, sink] { source->Open(sink); });
    environment.RunUntilIdle();
    EXPECT_TRUE(sink->error.has_value());
    EXPECT_FALSE(sink->opened);
    EXPECT_TRUE(transport->Requests().empty());
    EXPECT_TRUE(source->SelectedVideoTrackId().empty());
    EXPECT_TRUE(source->SelectedAudioTrackId().empty());
    source->Close();
  }
}

TEST(AdaptiveSourceTest, DashPeriodsWithOneStreamDoNotKeepTheMissingStream) {
  for (const penumbra::StreamType target_type :
       {penumbra::StreamType::kVideo, penumbra::StreamType::kAudio}) {
    SCOPED_TRACE(static_cast<int>(target_type));
    base::TestTaskEnvironment environment;
    AdaptiveSourceConfig config = MakeTwoPeriodVideoConfig(environment);
    manifest::Presentation presentation = *config.presentation;
    manifest::Period first = *presentation.periods.front();
    manifest::SwitchingSet audio;
    audio.id = manifest::SwitchingSetId("audio");
    audio.type = penumbra::StreamType::kAudio;
    audio.tracks.push_back(MakeTrackAt("audio-first",
                                       penumbra::StreamType::kAudio, 0,
                                       "https://cdn.example/audio-first.m4s"));
    first.switching_sets.push_back(manifest::Freeze(std::move(audio)));
    presentation.periods.front() = manifest::Freeze(std::move(first));
    manifest::Period second = *presentation.periods.back();
    manifest::SwitchingSet target;
    target.id = manifest::SwitchingSetId("target");
    target.type = target_type;
    target.tracks.push_back(MakeTrackAt("target", target_type, 4,
                                        "https://cdn.example/target.m4s"));
    second.switching_sets = {manifest::Freeze(std::move(target))};
    presentation.periods.back() = manifest::Freeze(std::move(second));
    config.presentation =
        std::make_shared<const manifest::Presentation>(std::move(presentation));
    config.initial_position = penumbra::MediaTime::FromSeconds(4);
    const auto transport =
        std::static_pointer_cast<penumbra::test::FakeHttpTransport>(
            config.transport);
    const auto runner = config.runner;
    auto created = AdaptiveSource::Create(std::move(config));
    ASSERT_TRUE(created.ok()) << created.status();
    auto source = std::move(*created);
    const auto sink = std::make_shared<RecordingSink>();
    runner->PostTask([&source, sink] { source->Open(sink); });
    environment.RunUntilIdle();
    EXPECT_EQ(source->SelectedVideoTrackId(),
              target_type == penumbra::StreamType::kVideo ? "target" : "");
    EXPECT_EQ(source->SelectedAudioTrackId(),
              target_type == penumbra::StreamType::kAudio ? "target" : "");
    size_t request_count = transport->Requests().size();
    runner->PostTask(
        [&source] { source->Seek(2, penumbra::MediaTime::Zero()); });
    environment.RunUntilIdle();
    EXPECT_EQ(source->SelectedVideoTrackId(), "video");
    EXPECT_EQ(source->SelectedAudioTrackId(), "audio-first");
    const auto backward_requests = transport->Requests();
    ASSERT_GT(backward_requests.size(), request_count);
    EXPECT_TRUE(std::ranges::any_of(
        backward_requests.begin() + static_cast<std::ptrdiff_t>(request_count),
        backward_requests.end(), [](const auto& req) {
          return req.url == "https://cdn.example/audio-first.m4s";
        }));
    EXPECT_FALSE(std::ranges::any_of(
        backward_requests.begin() + static_cast<std::ptrdiff_t>(request_count),
        backward_requests.end(), [](const auto& req) {
          return req.url == "https://cdn.example/target.m4s";
        }));
    request_count = backward_requests.size();
    runner->PostTask(
        [&source] { source->Seek(3, penumbra::MediaTime::FromSeconds(4)); });
    environment.RunUntilIdle();
    EXPECT_EQ(source->SelectedVideoTrackId(),
              target_type == penumbra::StreamType::kVideo ? "target" : "");
    EXPECT_EQ(source->SelectedAudioTrackId(),
              target_type == penumbra::StreamType::kAudio ? "target" : "");
    const auto forward_requests = transport->Requests();
    ASSERT_GT(forward_requests.size(), request_count);
    EXPECT_TRUE(std::ranges::any_of(
        forward_requests.begin() + static_cast<std::ptrdiff_t>(request_count),
        forward_requests.end(), [](const auto& req) {
          return req.url == "https://cdn.example/target.m4s";
        }));
    EXPECT_FALSE(std::ranges::any_of(
        forward_requests.begin() + static_cast<std::ptrdiff_t>(request_count),
        forward_requests.end(), [](const auto& req) {
          return req.url == "https://cdn.example/audio-first.m4s" ||
                 req.url == "https://cdn.example/period0.m4s";
        }));
    runner->PostTask([&source, target_type] {
      EXPECT_FALSE(
          source->OnPlaylistFailover(target_type == penumbra::StreamType::kVideo
                                         ? fetch::StreamKind::kAudio
                                         : fetch::StreamKind::kVideo));
    });
    environment.RunUntilIdle();
    EXPECT_FALSE(sink->error.has_value());
    source->Close();
  }
}

TEST(AdaptiveSourceTest, DashPeriodWithoutAudioOrVideoReportsAnError) {
  for (const bool initial : {false, true}) {
    SCOPED_TRACE(initial);
    base::TestTaskEnvironment environment;
    AdaptiveSourceConfig config = MakeTwoPeriodVideoConfig(environment);
    manifest::Presentation presentation = *config.presentation;
    manifest::Period second = *presentation.periods.back();
    manifest::SwitchingSet text;
    text.id = manifest::SwitchingSetId("text");
    text.type = penumbra::StreamType::kText;
    manifest::Track track = *MakeTrackAt("text", penumbra::StreamType::kVideo,
                                         4, "https://cdn.example/text.m4s");
    track.format = manifest::TextTrackFormat{};
    text.tracks.push_back(manifest::Freeze(std::move(track)));
    second.switching_sets = {manifest::Freeze(std::move(text))};
    presentation.periods.back() = manifest::Freeze(std::move(second));
    config.presentation =
        std::make_shared<const manifest::Presentation>(std::move(presentation));
    if (initial) {
      config.initial_position = penumbra::MediaTime::FromSeconds(4);
    }
    const auto transport =
        std::static_pointer_cast<penumbra::test::FakeHttpTransport>(
            config.transport);
    const auto runner = config.runner;
    auto created = AdaptiveSource::Create(std::move(config));
    ASSERT_TRUE(created.ok()) << created.status();
    auto source = std::move(*created);
    const auto sink = std::make_shared<RecordingSink>();
    runner->PostTask([&source, sink] { source->Open(sink); });
    environment.RunUntilIdle();
    const size_t request_count = transport->Requests().size();
    if (!initial) {
      runner->PostTask(
          [&source] { source->Seek(2, penumbra::MediaTime::FromSeconds(4)); });
      environment.RunUntilIdle();
    } else {
      EXPECT_EQ(request_count, 0U);
    }
    EXPECT_TRUE(sink->error.has_value());
    EXPECT_TRUE(source->SelectedVideoTrackId().empty());
    EXPECT_TRUE(source->SelectedAudioTrackId().empty());
    EXPECT_EQ(transport->Requests().size(), request_count);
    source->Close();
  }
}

TEST(AdaptiveSourceTest, DashMissingStreamAndEndCompleteSampleRequests) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeTwoPeriodVideoConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  manifest::Period first = *presentation.periods.front();
  manifest::SwitchingSet audio;
  audio.id = manifest::SwitchingSetId("audio");
  audio.type = penumbra::StreamType::kAudio;
  audio.tracks.push_back(MakeAudioTrack("audio"));
  first.switching_sets.push_back(manifest::Freeze(std::move(audio)));
  presentation.periods.front() = manifest::Freeze(std::move(first));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  penumbra::test::HttpScript script;
  penumbra::HttpChunk chunk;
  chunk.data = penumbra::SharedBytes::Adopt(ReadFixture("fragmented_sidx.mp4"));
  ASSERT_FALSE(chunk.data.empty());
  script.chunks.push_back(std::move(chunk));
  ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
  config.transport = transport;
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&] { source->Open(sink); });
  environment.RunUntilIdle();
  transport->Pump();
  environment.RunUntilIdle();
  ASSERT_TRUE(sink->opened);
  ASSERT_EQ(sink->description.streams.size(), 2U);
  runner->PostTask([&] {
    source->Seek(2, penumbra::MediaTime::FromSeconds(4));
    source->RequestSamples(1, 2, 1);
    EXPECT_TRUE(sink->ended_tracks.empty());
    source->RequestSamples(2, 2, 1);
  });
  environment.RunUntilIdle();
  EXPECT_EQ(sink->ended_tracks, std::vector<uint32_t>{2});
  const size_t count = transport->Requests().size();
  runner->PostTask([&] {
    source->Seek(3, penumbra::MediaTime::FromSeconds(8));
    source->RequestSamples(3, 1, 1);
    source->RequestSamples(3, 2, 1);
  });
  environment.RunUntilIdle();
  EXPECT_EQ(sink->ended_tracks, (std::vector<uint32_t>{2, 1, 2}));
  EXPECT_EQ(transport->Requests().size(), count);
  source->Close();
}

TEST(AdaptiveSourceTest, ReentrantSeekCompletesGrantForMissingStream) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeTwoPeriodVideoConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  manifest::Period first = *presentation.periods.front();
  manifest::SwitchingSet audio;
  audio.id = manifest::SwitchingSetId("audio");
  audio.type = penumbra::StreamType::kAudio;
  audio.tracks.push_back(MakeAudioTrack("audio"));
  first.switching_sets.push_back(manifest::Freeze(std::move(audio)));
  presentation.periods.front() = manifest::Freeze(std::move(first));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  penumbra::test::HttpScript script;
  penumbra::HttpChunk chunk;
  chunk.data = penumbra::SharedBytes::Adopt(ReadFixture("fragmented_sidx.mp4"));
  ASSERT_FALSE(chunk.data.empty());
  script.chunks.push_back(std::move(chunk));
  ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
  config.transport = transport;
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  bool invoked = false;
  sink->on_open = [&] {
    if (invoked) {
      return;
    }
    invoked = true;
    source->Seek(2, penumbra::MediaTime::FromSeconds(4));
    source->RequestSamples(2, 2, 1);
  };
  runner->PostTask([&] { source->Open(sink); });
  environment.RunUntilIdle();
  transport->Pump();
  environment.RunUntilIdle();
  EXPECT_TRUE(invoked);
  EXPECT_TRUE(source->SelectedAudioTrackId().empty());
  EXPECT_EQ(sink->ended_tracks, std::vector<uint32_t>{2});
  EXPECT_EQ(sink->ended_tickets, std::vector<penumbra::SeekTicket>{2});
  EXPECT_FALSE(sink->error.has_value());
  source->Close();
}

TEST(AdaptiveSourceTest, DashRefreshValidatesAudioBeforeChangingVideo) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeTwoPeriodVideoConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  manifest::Period first = *presentation.periods.front();
  manifest::SwitchingSet audio;
  audio.id = manifest::SwitchingSetId("audio");
  audio.type = penumbra::StreamType::kAudio;
  audio.tracks.push_back(MakeAudioTrack("audio"));
  first.switching_sets.push_back(manifest::Freeze(std::move(audio)));
  presentation.periods.front() = manifest::Freeze(std::move(first));
  config.presentation =
      std::make_shared<const manifest::Presentation>(presentation);
  const auto original = config.presentation;
  manifest::Period changed = *presentation.periods.front();
  manifest::SwitchingSet changed_video = *changed.switching_sets.front();
  changed_video.tracks.front() =
      MakeTrackAt("video", penumbra::StreamType::kVideo, 4,
                  "https://cdn.example/rejected-update.m4s");
  changed.switching_sets = {manifest::Freeze(std::move(changed_video))};
  presentation.periods.front() = manifest::Freeze(std::move(changed));
  const auto transport =
      std::static_pointer_cast<penumbra::test::FakeHttpTransport>(
          config.transport);
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  const auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&] { source->Open(sink); });
  environment.RunUntilIdle();
  const size_t request_count = transport->Requests().size();
  runner->PostTask([&] {
    EXPECT_EQ(
        source
            ->UpdatePresentation(
                std::make_shared<const manifest::Presentation>(presentation))
            .code(),
        absl::StatusCode::kNotFound);
    EXPECT_TRUE(source->UpdatePresentation(original).ok());
  });
  environment.RunUntilIdle();
  EXPECT_EQ(transport->Requests().size(), request_count);
  EXPECT_EQ(source->SelectedAudioTrackId(), "audio");
  EXPECT_EQ(source->SelectedVideoTrackId(), "video");
  source->Close();
}

constexpr std::string_view kMirrorSegmentBase =
    "<SegmentBase indexRange='1213-1276' indexRangeExact='true'>"
    "<Initialization range='0-1212'/></SegmentBase>";

constexpr std::string_view kMirrorSegmentList =
    "<SegmentList duration='1'><Initialization range='0-1212'/>"
    "<SegmentURL mediaRange='1341-14557'/>"
    "<SegmentURL mediaRange='14558-27973'/></SegmentList>";

constexpr std::string_view kMirrorNamedSources =
    "<SegmentBase indexRange='1213-1276' indexRangeExact='true'>"
    "<Initialization sourceURL='init.mp4' range='0-1212'/></SegmentBase>";

std::vector<uint8_t> SingleIndexFixture() {
  std::vector<uint8_t> bytes = ReadFixture("fragmented_sidx.mp4");
  const std::array<uint8_t, 4> index = {'s', 'i', 'd', 'x'};
  const auto first = std::ranges::search(bytes, index);
  const auto second =
      std::ranges::search(first.end(), bytes.end(), index.begin(), index.end());
  EXPECT_NE(second.begin(), bytes.end());
  if (second.begin() != bytes.end()) {
    std::ranges::copy(std::string_view("free"), second.begin());
  }
  return bytes;
}

struct MirrorRun {
  std::vector<std::string> first;
  std::vector<std::string> second;
  std::vector<std::uint64_t> second_media_offsets;
  bool opened = false;
  bool failed = false;
};

MirrorRun RunMirrored(std::string_view addressing, int status,
                      std::uint64_t failing_from) {
  const std::string xml = absl::StrCat(
      "<MPD type='static' mediaPresentationDuration='PT2S'>"
      "<Period duration='PT2S'>"
      "<AdaptationSet mimeType='video/mp4' startWithSAP='1'>"
      "<Representation id='video' bandwidth='1000000'>"
      "<BaseURL>https://first.example/a/video.mp4?token=1</BaseURL>"
      "<BaseURL>https://second.example/b/copy.mp4?token=2</BaseURL>",
      addressing, "</Representation></AdaptationSet></Period></MPD>");
  auto presentation =
      manifest::ParseDashMpd(xml, "https://origin.example/stream.mpd");
  EXPECT_TRUE(presentation.ok()) << presentation.status();
  if (!presentation.ok()) {
    return {.first = {}, .second = {}, .second_media_offsets = {}};
  }
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  config.manifest_url = "https://origin.example/stream.mpd";
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(*presentation));
  config.recovery.backoff.max_attempts = 0;
  auto transport = std::make_shared<MirrorTransport>(SingleIndexFixture(),
                                                     status, failing_from);
  config.transport = transport;
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  EXPECT_TRUE(created.ok()) << created.status();
  if (!created.ok()) {
    return {.first = {}, .second = {}, .second_media_offsets = {}};
  }
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&] { source->Open(sink); });
  for (int step = 0; step < 16; ++step) {
    environment.RunUntilIdle();
    transport->Pump();
    environment.RunUntilIdle();
  }
  MirrorRun run{.first = {},
                .second = {},
                .second_media_offsets = {},
                .opened = sink->opened,
                .failed = sink->error.has_value()};
  for (const auto& request : transport->requests) {
    const bool first = request.url.starts_with("https://first.example/");
    (first ? run.first : run.second).push_back(request.url);
    if (!first && request.offset >= 1341) {
      run.second_media_offsets.push_back(request.offset);
    }
  }
  runner->PostTask([&] { source->Close(); });
  environment.RunUntilIdle();
  return run;
}

struct MirrorCase {
  std::string_view addressing;
  int status;
  std::uint64_t failing_from;
};

TEST(AdaptiveSourceTest, DashByteRangeAddressingFailsOverToTheNextBaseUrl) {
  for (const MirrorCase& scenario : {
           MirrorCase{.addressing = kMirrorSegmentBase,
                      .status = 503,
                      .failing_from = 0},
           MirrorCase{.addressing = kMirrorSegmentBase,
                      .status = 404,
                      .failing_from = 0},
           MirrorCase{.addressing = kMirrorSegmentBase,
                      .status = 503,
                      .failing_from = 1341},
           MirrorCase{.addressing = kMirrorSegmentBase,
                      .status = 404,
                      .failing_from = 1341},
           MirrorCase{.addressing = kMirrorSegmentList,
                      .status = 503,
                      .failing_from = 0},
           MirrorCase{.addressing = kMirrorSegmentList,
                      .status = 404,
                      .failing_from = 0},
           MirrorCase{.addressing = kMirrorSegmentList,
                      .status = 503,
                      .failing_from = 1341},
           MirrorCase{.addressing = kMirrorSegmentList,
                      .status = 404,
                      .failing_from = 1341},
           MirrorCase{.addressing = "", .status = 503, .failing_from = 0},
           MirrorCase{.addressing = "", .status = 404, .failing_from = 0},
           MirrorCase{.addressing = "", .status = 503, .failing_from = 1341},
           MirrorCase{.addressing = "", .status = 404, .failing_from = 1341},
       }) {
    SCOPED_TRACE(absl::StrCat(scenario.addressing, " ", scenario.status,
                              " from ", scenario.failing_from));
    const MirrorRun run = RunMirrored(scenario.addressing, scenario.status,
                                      scenario.failing_from);
    EXPECT_TRUE(run.opened);
    EXPECT_FALSE(run.failed);
    ASSERT_FALSE(run.first.empty());
    for (const std::string& url : run.first) {
      EXPECT_EQ(url, "https://first.example/a/video.mp4?token=1");
    }
    EXPECT_EQ(run.second.size(), 3U);
    for (const std::string& url : run.second) {
      EXPECT_EQ(url, "https://second.example/b/copy.mp4?token=2");
    }
    EXPECT_EQ(run.second_media_offsets,
              (std::vector<std::uint64_t>{1341, 14558}));
  }
}

TEST(AdaptiveSourceTest, DashNamedInitialisationSourceFailsOverWithItsBaseUrl) {
  const MirrorRun run = RunMirrored(kMirrorNamedSources, 503, 0);
  EXPECT_TRUE(run.opened);
  EXPECT_FALSE(run.failed);
  EXPECT_NE(std::ranges::find(run.second, "https://second.example/b/init.mp4"),
            run.second.end());
  EXPECT_EQ(run.second_media_offsets,
            (std::vector<std::uint64_t>{1341, 14558}));
}

TEST(AdaptiveSourceTest, Primary503ContinuesOnAlternativeBaseUrl) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  manifest::Track track = *MakeVideoTrack("ts", 1);
  manifest::ExplicitSegmentIndexParameters parameters;
  manifest::Segment segment;
  segment.sequence_number = 0;
  segment.start = penumbra::MediaTime::Zero();
  segment.duration = penumbra::TimeDelta::FromSeconds(4);
  segment.uri = "segment0.ts";
  parameters.segments.push_back(std::move(segment));
  auto index = manifest::ExplicitSegmentIndex::Create(std::move(parameters));
  ASSERT_TRUE(index.ok());
  track.segments = manifest::SegmentIndexProvider::Resolved(*index);
  manifest::DashTrackExtension extension;
  extension.base_urls = {"https://primary.example/",
                         "https://alternative.example/"};
  track.extension = std::move(extension);
  manifest::SwitchingSet set;
  set.id = manifest::SwitchingSetId("video");
  set.type = penumbra::StreamType::kVideo;
  set.tracks.push_back(manifest::Freeze(std::move(track)));
  manifest::Period period;
  period.id = manifest::PeriodId("period");
  period.start = penumbra::MediaTime::Zero();
  period.duration = presentation.duration;
  period.switching_sets.push_back(manifest::Freeze(std::move(set)));
  presentation.periods.clear();
  presentation.periods.push_back(manifest::Freeze(std::move(period)));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  config.recovery.backoff.max_attempts = 0;

  auto transport = std::make_shared<RoutedTransport>();
  transport->primary = std::make_shared<penumbra::test::FakeHttpTransport>();
  transport->alternative =
      std::make_shared<penumbra::test::FakeHttpTransport>();
  penumbra::test::HttpScript failed;
  failed.status = 503;
  ASSERT_TRUE(transport->primary->SetScript(std::move(failed)).ok());
  const std::vector<uint8_t> fixture = ReadFixture("h264_aac.ts");
  ASSERT_FALSE(fixture.empty());
  penumbra::test::HttpScript successful;
  successful.response_start = absl::Milliseconds(1);
  successful.completion = absl::Milliseconds(2);
  penumbra::HttpChunk chunk;
  chunk.data = penumbra::SharedBytes::Adopt(fixture);
  chunk.arrival_time = absl::Milliseconds(2);
  successful.chunks.push_back(std::move(chunk));
  ASSERT_TRUE(transport->alternative->SetScript(std::move(successful)).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  transport->primary->Pump();
  environment.RunUntilIdle();
  transport->alternative->Pump();
  environment.RunUntilIdle();

  EXPECT_EQ(transport->urls, (std::vector<std::string>{
                                 "https://primary.example/segment0.ts",
                                 "https://alternative.example/segment0.ts"}));
  EXPECT_TRUE(sink->opened);
  EXPECT_FALSE(sink->error.has_value());
}

TEST(AdaptiveSourceTest, EmptyDashBaseUrlRetainsRecoveryAlternatives) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  config.manifest_url = "https://primary.example/manifest.mpd";
  config.recovery.backoff.max_attempts = 0;
  manifest::Presentation presentation = *config.presentation;
  manifest::Period period = *presentation.periods.front();
  manifest::SwitchingSet set = *period.switching_sets.front();
  manifest::Track track = *set.tracks.front();
  manifest::ExplicitSegmentIndexParameters parameters;
  manifest::Segment segment;
  segment.start = penumbra::MediaTime::Zero();
  segment.duration = penumbra::TimeDelta::FromSeconds(4);
  segment.uri = "segment.ts";
  parameters.segments.push_back(std::move(segment));
  auto index = manifest::ExplicitSegmentIndex::Create(std::move(parameters));
  ASSERT_TRUE(index.ok()) << index.status();
  track.segments = manifest::SegmentIndexProvider::Resolved(*index);
  manifest::DashTrackExtension extension;
  extension.base_urls = {"", "https://alternative.example/"};
  track.extension = std::move(extension);
  set.tracks.front() = manifest::Freeze(std::move(track));
  period.switching_sets.front() = manifest::Freeze(std::move(set));
  presentation.periods.front() = manifest::Freeze(std::move(period));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));

  auto transport = std::make_shared<RoutedTransport>();
  transport->primary = std::make_shared<penumbra::test::FakeHttpTransport>();
  transport->alternative =
      std::make_shared<penumbra::test::FakeHttpTransport>();
  penumbra::test::HttpScript failed;
  failed.status = 503;
  ASSERT_TRUE(transport->primary->SetScript(std::move(failed)).ok());
  ASSERT_TRUE(
      transport->alternative->SetScript(penumbra::test::HttpScript{}).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  transport->primary->Pump();
  environment.RunUntilIdle();
  EXPECT_EQ(transport->urls, (std::vector<std::string>{
                                 "https://primary.example/segment.ts",
                                 "https://alternative.example/segment.ts"}));
  EXPECT_FALSE(sink->error.has_value());
}

TEST(AdaptiveSourceTest, Primary503ContinuesOnRedundantHlsVariant) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  presentation.protocol = manifest::Protocol::kHls;
  manifest::SwitchingSet set;
  set.id = manifest::SwitchingSetId("video");
  set.type = penumbra::StreamType::kVideo;
  set.tracks.push_back(
      MakeHlsTrack("primary", "https://primary.example/segment.ts", "primary"));
  set.tracks.push_back(MakeHlsTrack(
      "alternative", "https://alternative.example/segment.ts", "alternative"));
  manifest::Period period;
  period.id = manifest::PeriodId("period");
  period.start = penumbra::MediaTime::Zero();
  period.duration = presentation.duration;
  period.switching_sets.push_back(manifest::Freeze(std::move(set)));
  presentation.periods.clear();
  presentation.periods.push_back(manifest::Freeze(std::move(period)));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  config.recovery.backoff.max_attempts = 0;

  auto transport = std::make_shared<RoutedTransport>();
  transport->primary = std::make_shared<penumbra::test::FakeHttpTransport>();
  transport->alternative =
      std::make_shared<penumbra::test::FakeHttpTransport>();
  penumbra::test::HttpScript failed;
  failed.status = 503;
  ASSERT_TRUE(transport->primary->SetScript(std::move(failed)).ok());
  const std::vector<uint8_t> fixture = ReadFixture("h264_aac.ts");
  ASSERT_FALSE(fixture.empty());
  penumbra::test::HttpScript successful;
  successful.response_start = absl::Milliseconds(1);
  successful.completion = absl::Milliseconds(2);
  penumbra::HttpChunk chunk;
  chunk.data = penumbra::SharedBytes::Adopt(fixture);
  chunk.arrival_time = absl::Milliseconds(2);
  successful.chunks.push_back(std::move(chunk));
  ASSERT_TRUE(transport->alternative->SetScript(std::move(successful)).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  transport->primary->Pump();
  environment.RunUntilIdle();
  transport->alternative->Pump();
  environment.RunUntilIdle();

  EXPECT_EQ(transport->urls, (std::vector<std::string>{
                                 "https://primary.example/segment.ts",
                                 "https://alternative.example/segment.ts"}));
  EXPECT_TRUE(sink->opened);
  EXPECT_FALSE(sink->error.has_value());
}

TEST(AdaptiveSourceTest, HlsAudioSelectionDoesNotSubstituteAnotherLanguage) {
  base::TestTaskEnvironment environment;
  const auto english = MakeHlsAudioRendition(
      "first", "English", "en", "https://alternative.example/en.ts");
  const auto spanish = MakeHlsAudioRendition("second", "Spanish", "es",
                                             "https://primary.example/es.ts");
  const manifest::TrackId selected =
      manifest::HlsRenditionTrackId({.type = manifest::RenditionType::kAudio,
                                     .group_id = "second",
                                     .name = "Spanish",
                                     .language = "es",
                                     .characteristics = ""});
  AdaptiveSourceConfig config =
      MakeHlsAudioConfig(environment, {english, spanish}, selected);
  auto transport = std::make_shared<RoutedTransport>();
  transport->primary = std::make_shared<penumbra::test::FakeHttpTransport>();
  transport->alternative =
      std::make_shared<penumbra::test::FakeHttpTransport>();
  penumbra::test::HttpScript missing;
  missing.status = 404;
  ASSERT_TRUE(transport->primary->SetScript(std::move(missing)).ok());
  ASSERT_TRUE(
      transport->alternative->SetScript(penumbra::test::HttpScript{}).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  ASSERT_EQ(source->SelectedAudioTrackId(), selected.Value());
  ASSERT_EQ(transport->urls,
            (std::vector<std::string>{"https://primary.example/es.ts"}));
  transport->primary->Pump();
  environment.RunUntilIdle();
  EXPECT_EQ(source->SelectedAudioTrackId(), selected.Value());
  EXPECT_EQ(transport->urls,
            (std::vector<std::string>{"https://primary.example/es.ts"}));
  EXPECT_TRUE(sink->error.has_value());
}

TEST(AdaptiveSourceTest,
     HlsAudioManualSelectionDoesNotFailOverToAnotherLanguage) {
  base::TestTaskEnvironment environment;
  const auto english = MakeHlsAudioRendition("aud", "English", "en",
                                             "https://primary.example/en.ts");
  const auto spanish = MakeHlsAudioRendition(
      "aud", "Spanish", "es", "https://alternative.example/es.ts");
  const manifest::TrackId initial =
      manifest::HlsRenditionTrackId({.type = manifest::RenditionType::kAudio,
                                     .group_id = "aud",
                                     .name = "English",
                                     .language = "en",
                                     .characteristics = ""});
  const manifest::TrackId selected =
      manifest::HlsRenditionTrackId({.type = manifest::RenditionType::kAudio,
                                     .group_id = "aud",
                                     .name = "Spanish",
                                     .language = "es",
                                     .characteristics = ""});
  AdaptiveSourceConfig config =
      MakeHlsAudioConfig(environment, {english, spanish}, initial);
  auto transport = std::make_shared<RoutedTransport>();
  transport->primary = std::make_shared<penumbra::test::FakeHttpTransport>();
  transport->alternative =
      std::make_shared<penumbra::test::FakeHttpTransport>();
  ASSERT_TRUE(transport->primary->SetScript(penumbra::test::HttpScript{}).ok());
  ASSERT_TRUE(
      transport->alternative->SetScript(penumbra::test::HttpScript{}).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  runner->PostTask([&source, &selected] {
    EXPECT_TRUE(source->SelectAudioTrack(selected.Value()));
    EXPECT_FALSE(source->OnPlaylistFailover(fetch::StreamKind::kAudio));
  });
  environment.RunUntilIdle();
  EXPECT_EQ(source->SelectedAudioTrackId(), selected.Value());
}

TEST(AdaptiveSourceTest, HlsVideoSelectionRejectsUnallowedAudioSwitchingSet) {
  constexpr std::string_view playlist =
      "#EXTM3U\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"selected\",NAME=\"Spanish\","
      "LANGUAGE=\"es\",AUTOSELECT=YES,URI=\"https://primary.example/es.m3u8\"\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"other\",NAME=\"English\","
      "LANGUAGE=\"en\",AUTOSELECT=YES,URI=\"https://other.example/en.m3u8\"\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=1000000,AUDIO=\"selected\"\n"
      "https://primary.example/video.m3u8\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=2000000,AUDIO=\"other\"\n"
      "https://other.example/video.m3u8\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=3000000,AUDIO=\"selected\"\n"
      "https://primary.example/video-high.m3u8\n";
  auto parsed = manifest::ParseHlsPlaylist(playlist);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const auto audio =
      manifest::HlsRenditionTrackId({.type = manifest::RenditionType::kAudio,
                                     .group_id = "selected",
                                     .name = "Spanish",
                                     .language = "es",
                                     .characteristics = ""});
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  parsed->type = manifest::PresentationType::kStatic;
  manifest::Period period = *parsed->periods.front();
  std::vector<std::string> video_ids;
  for (auto& immutable_set : period.switching_sets) {
    manifest::SwitchingSet set = *immutable_set;
    for (auto& immutable_track : set.tracks) {
      manifest::Track track = *immutable_track;
      if (set.type == penumbra::StreamType::kVideo) {
        video_ids.push_back(track.id.Value());
        ASSERT_FALSE(track.allowed_audio.empty());
      }
      track.segments = MakeTrackAt(track.id.Value(), set.type, 0,
                                   "https://primary.example/media.ts")
                           ->segments;
      immutable_track = manifest::Freeze(std::move(track));
    }
    immutable_set = manifest::Freeze(std::move(set));
  }
  ASSERT_EQ(video_ids.size(), 3U);
  parsed->periods.front() = manifest::Freeze(std::move(period));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(*parsed));
  config.initial_audio_track = audio;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  ASSERT_EQ(source->SelectedVideoTrackId(), video_ids[0]);
  ASSERT_EQ(source->SelectedAudioTrackId(), audio.Value());
  runner->PostTask([&] {
    EXPECT_FALSE(source->SelectVideoTrack(video_ids[1]));
    EXPECT_EQ(source->SelectedVideoTrackId(), video_ids[0]);
    EXPECT_EQ(source->SelectedAudioTrackId(), audio.Value());
    EXPECT_TRUE(source->SelectVideoTrack(video_ids[2]));
    EXPECT_EQ(source->SelectedVideoTrackId(), video_ids[2]);
    EXPECT_EQ(source->SelectedAudioTrackId(), audio.Value());
  });
  environment.RunUntilIdle();
}

TEST(AdaptiveSourceTest, HlsAudioSelectionRejectsUnallowedSwitchingSet) {
  constexpr std::string_view playlist =
      "#EXTM3U\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"other\",NAME=\"English\","
      "LANGUAGE=\"en\",AUTOSELECT=YES,URI=\"https://alternative.example/"
      "en.m3u8\"\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"selected\",NAME=\"Spanish\","
      "LANGUAGE=\"es\",AUTOSELECT=YES,URI=\"https://primary.example/es.m3u8\"\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"selected\",NAME=\"French\","
      "LANGUAGE=\"fr\",AUTOSELECT=YES,URI=\"https://primary.example/fr.m3u8\"\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=1000000,AUDIO=\"selected\"\n"
      "https://alternative.example/video.m3u8\n";
  auto parsed = manifest::ParseHlsPlaylist(playlist);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const auto track_id = [](std::string group, std::string name,
                           std::string language) {
    return manifest::HlsRenditionTrackId(
        {.type = manifest::RenditionType::kAudio,
         .group_id = std::move(group),
         .name = std::move(name),
         .language = std::move(language),
         .characteristics = ""});
  };
  const auto selected = track_id("selected", "Spanish", "es");
  const auto allowed = track_id("selected", "French", "fr");
  const auto other = track_id("other", "English", "en");
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  parsed->type = manifest::PresentationType::kStatic;
  manifest::Period period = *parsed->periods.front();
  std::string video_id;
  for (auto& immutable_set : period.switching_sets) {
    manifest::SwitchingSet set = *immutable_set;
    for (auto& immutable_track : set.tracks) {
      manifest::Track track = *immutable_track;
      if (set.type == penumbra::StreamType::kVideo) {
        video_id = track.id.Value();
        ASSERT_FALSE(track.allowed_audio.empty());
      }
      track.segments = MakeTrackAt(track.id.Value(), set.type, 0,
                                   "https://primary.example/media.ts")
                           ->segments;
      immutable_track = manifest::Freeze(std::move(track));
    }
    immutable_set = manifest::Freeze(std::move(set));
  }
  parsed->periods.front() = manifest::Freeze(std::move(period));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(*parsed));
  config.initial_audio_track = selected;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  ASSERT_FALSE(video_id.empty());
  ASSERT_EQ(source->SelectedVideoTrackId(), video_id);
  ASSERT_EQ(source->SelectedAudioTrackId(), selected.Value());
  runner->PostTask([&] {
    EXPECT_FALSE(source->SelectAudioTrack(other.Value()));
    EXPECT_EQ(source->SelectedAudioTrackId(), selected.Value());
    EXPECT_EQ(source->SelectedVideoTrackId(), video_id);
    EXPECT_TRUE(source->SelectAudioTrack(allowed.Value()));
    EXPECT_EQ(source->SelectedAudioTrackId(), allowed.Value());
  });
  environment.RunUntilIdle();
}

TEST(AdaptiveSourceTest, HlsAudioFailureDoesNotLeaveVideoRenditionGroup) {
  constexpr std::string_view playlist =
      "#EXTM3U\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"other\",NAME=\"Spanish\","
      "LANGUAGE=\"es\",AUTOSELECT=YES,CHANNELS=\"6\","
      "URI=\"https://alternative.example/other.m3u8\"\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"selected\",NAME=\"Spanish\","
      "LANGUAGE=\"es\",AUTOSELECT=YES,CHANNELS=\"2\","
      "URI=\"https://primary.example/audio.m3u8\"\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=1000000,AUDIO=\"selected\"\n"
      "https://alternative.example/video.m3u8\n";
  auto parsed = manifest::ParseHlsPlaylist(playlist);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  const manifest::TrackId selected =
      manifest::HlsRenditionTrackId({.type = manifest::RenditionType::kAudio,
                                     .group_id = "selected",
                                     .name = "Spanish",
                                     .language = "es",
                                     .characteristics = ""});
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  parsed->type = manifest::PresentationType::kStatic;
  manifest::Period period = *parsed->periods.front();
  std::string video_id;
  for (auto& immutable_set : period.switching_sets) {
    manifest::SwitchingSet set = *immutable_set;
    for (auto& immutable_track : set.tracks) {
      manifest::Track track = *immutable_track;
      const auto* hls =
          std::get_if<manifest::HlsTrackExtension>(&track.extension);
      ASSERT_NE(hls, nullptr);
      if (set.type == penumbra::StreamType::kAudio) {
        EXPECT_FALSE(hls->pathway_id.has_value());
      } else {
        ASSERT_EQ(hls->audio_group, "selected");
        ASSERT_NE(
            std::ranges::find(track.allowed_audio,
                              manifest::HlsRenditionSwitchingSetId(
                                  {.type = manifest::RenditionType::kAudio,
                                   .group_id = "selected",
                                   .name = "Spanish",
                                   .language = "es",
                                   .characteristics = ""})),
            track.allowed_audio.end());
        video_id = track.id.Value();
      }
      std::string uri;
      if (set.type == penumbra::StreamType::kVideo) {
        uri = "https://alternative.example/video.ts";
      } else if (track.id == selected) {
        uri = "https://primary.example/audio.ts";
      } else {
        uri = "https://alternative.example/other.ts";
      }
      track.segments =
          MakeTrackAt(track.id.Value(), set.type, 0, uri)->segments;
      immutable_track = manifest::Freeze(std::move(track));
    }
    immutable_set = manifest::Freeze(std::move(set));
  }
  parsed->periods.front() = manifest::Freeze(std::move(period));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(*parsed));
  config.initial_audio_track = selected;
  config.recovery.backoff.max_attempts = 0;
  auto transport = std::make_shared<RoutedTransport>();
  transport->primary = std::make_shared<penumbra::test::FakeHttpTransport>();
  transport->alternative =
      std::make_shared<penumbra::test::FakeHttpTransport>();
  penumbra::test::HttpScript failed;
  failed.status = 503;
  ASSERT_TRUE(transport->primary->SetScript(std::move(failed)).ok());
  ASSERT_TRUE(
      transport->alternative->SetScript(penumbra::test::HttpScript{}).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  ASSERT_EQ(source->SelectedAudioTrackId(), selected.Value());
  ASSERT_FALSE(video_id.empty());
  ASSERT_EQ(source->SelectedVideoTrackId(), video_id);
  ASSERT_EQ(
      std::ranges::count(transport->urls, "https://primary.example/audio.ts"),
      1);
  runner->PostTask([&source] {
    EXPECT_FALSE(source->OnPlaylistFailover(fetch::StreamKind::kAudio));
  });
  environment.RunUntilIdle();
  transport->primary->Pump();
  environment.RunUntilIdle();
  EXPECT_EQ(source->SelectedAudioTrackId(), selected.Value());
  EXPECT_EQ(source->SelectedVideoTrackId(), video_id);
  EXPECT_EQ(std::ranges::count(transport->urls,
                               "https://alternative.example/other.ts"),
            0);
  EXPECT_TRUE(sink->error.has_value());
}

TEST(AdaptiveSourceTest, HlsAudioDoesNotFailOverToSameIdInAnotherPeriod) {
  base::TestTaskEnvironment environment;
  const auto audio = MakeHlsAudioRendition("aud", "Spanish", "es",
                                           "https://primary.example/audio.ts");
  const manifest::TrackId selected =
      manifest::HlsRenditionTrackId({.type = manifest::RenditionType::kAudio,
                                     .group_id = "aud",
                                     .name = "Spanish",
                                     .language = "es",
                                     .characteristics = ""});
  AdaptiveSourceConfig config =
      MakeHlsAudioConfig(environment, {audio}, selected);
  manifest::Presentation presentation = *config.presentation;
  presentation.duration = penumbra::TimeDelta::FromSeconds(16);
  manifest::Period next = *presentation.periods.front();
  next.id = manifest::PeriodId("next");
  next.start = penumbra::MediaTime::FromSeconds(12);
  next.duration = penumbra::TimeDelta::FromSeconds(4);
  manifest::SwitchingSet set = *next.switching_sets.front();
  manifest::Track track = *set.tracks.front();
  track.bandwidth_bps = 128000;
  auto codecs = codec::ParseCodecList("mp4a.40.2");
  ASSERT_TRUE(codecs.ok()) << codecs.status();
  track.codecs = std::move(*codecs);
  track.segments =
      MakeTrackAt(selected.Value(), penumbra::StreamType::kAudio, 12,
                  "https://alternative.example/wrong-period.ts")
          ->segments;
  set.tracks.front() = manifest::Freeze(std::move(track));
  next.switching_sets.front() = manifest::Freeze(std::move(set));
  presentation.periods.push_back(manifest::Freeze(std::move(next)));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  auto transport = std::make_shared<RoutedTransport>();
  transport->primary = std::make_shared<penumbra::test::FakeHttpTransport>();
  transport->alternative =
      std::make_shared<penumbra::test::FakeHttpTransport>();
  penumbra::test::HttpScript failed;
  failed.status = 503;
  ASSERT_TRUE(transport->primary->SetScript(std::move(failed)).ok());
  ASSERT_TRUE(
      transport->alternative->SetScript(penumbra::test::HttpScript{}).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  ASSERT_EQ(source->SelectedAudioTrackId(), selected.Value());
  ASSERT_EQ(transport->urls,
            (std::vector<std::string>{"https://primary.example/audio.ts"}));
  runner->PostTask([&source] {
    EXPECT_FALSE(source->OnPlaylistFailover(fetch::StreamKind::kAudio));
  });
  environment.RunUntilIdle();
  transport->primary->Pump();
  environment.RunUntilIdle();
  EXPECT_EQ(source->SelectedAudioTrackId(), selected.Value());
  EXPECT_EQ(transport->urls,
            (std::vector<std::string>{"https://primary.example/audio.ts"}));
  EXPECT_TRUE(sink->error.has_value());
}

TEST(AdaptiveSourceTest, HlsAudioSteeringCloneKeepsSelectedTrack) {
  base::TestTaskEnvironment environment;
  const auto audio = MakeHlsAudioRendition(
      "aud", "Spanish", "es", "https://primary.example/segment0.ts");
  const manifest::TrackId selected =
      manifest::HlsRenditionTrackId({.type = manifest::RenditionType::kAudio,
                                     .group_id = "aud",
                                     .name = "Spanish",
                                     .language = "es",
                                     .characteristics = ""});
  AdaptiveSourceConfig config =
      MakeHlsAudioConfig(environment, {audio}, selected);
  manifest::Presentation presentation = *config.presentation;
  presentation.hls->content_steering = manifest::HlsContentSteering{
      .server_uri = "https://steering.example/steer", .pathway_id = "primary"};
  manifest::Period period = *presentation.periods.front();
  manifest::SwitchingSet set = *period.switching_sets.front();
  manifest::Track track = *set.tracks.front();
  std::get<manifest::HlsTrackExtension>(track.extension).pathway_id = "primary";
  manifest::ExplicitSegmentIndexParameters index_parameters;
  for (int64_t sequence = 0; sequence < 2; ++sequence) {
    manifest::Segment segment;
    segment.sequence_number = sequence;
    segment.start = penumbra::MediaTime::FromSeconds(sequence * 4);
    segment.duration = penumbra::TimeDelta::FromSeconds(4);
    segment.uri =
        "https://primary.example/segment" + std::to_string(sequence) + ".ts";
    index_parameters.segments.push_back(std::move(segment));
  }
  auto index =
      manifest::ExplicitSegmentIndex::Create(std::move(index_parameters));
  ASSERT_TRUE(index.ok());
  track.segments = manifest::SegmentIndexProvider::Resolved(*index);
  set.tracks.front() = manifest::Freeze(std::move(track));
  manifest::SwitchingSet video;
  video.id = manifest::SwitchingSetId("video");
  video.type = penumbra::StreamType::kVideo;
  for (const std::string id :
       {"video-initial", "video-compatible", "video-incompatible"}) {
    manifest::Track video_track =
        *MakeTrackAt(id, penumbra::StreamType::kVideo, 0,
                     "https://primary.example/video.ts");
    video_track.allowed_audio = {id == "video-incompatible"
                                     ? manifest::SwitchingSetId("other")
                                     : set.id};
    video.tracks.push_back(manifest::Freeze(std::move(video_track)));
  }
  period.switching_sets.push_back(manifest::Freeze(std::move(video)));
  period.switching_sets.front() = manifest::Freeze(std::move(set));
  presentation.periods.front() = manifest::Freeze(std::move(period));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  config.buffer.forward_goal_ms = 4000;
  auto transport = std::make_shared<RoutedTransport>();
  transport->primary = std::make_shared<penumbra::test::FakeHttpTransport>();
  transport->alternative =
      std::make_shared<penumbra::test::FakeHttpTransport>();
  transport->steering = std::make_shared<penumbra::test::FakeHttpTransport>();
  const std::vector<uint8_t> fixture = ReadFixture("h264_aac.ts");
  ASSERT_FALSE(fixture.empty());
  penumbra::test::HttpScript successful;
  successful.response_start = absl::Milliseconds(1);
  successful.completion = absl::Milliseconds(2);
  penumbra::HttpChunk media_chunk;
  media_chunk.data = penumbra::SharedBytes::Adopt(fixture);
  media_chunk.arrival_time = absl::Milliseconds(2);
  successful.chunks.push_back(std::move(media_chunk));
  ASSERT_TRUE(transport->primary->SetScript(successful).ok());
  ASSERT_TRUE(transport->alternative->SetScript(std::move(successful)).ok());
  const std::string json =
      R"({"VERSION":1,"TTL":30,"PATHWAY-PRIORITY":["clone","primary"],"PATHWAY-CLONES":[{"BASE-ID":"primary","ID":"clone","URI-REPLACEMENT":{"HOST":"alternative.example"}}]})";
  penumbra::test::HttpScript steering_response;
  penumbra::HttpChunk steering_chunk;
  steering_chunk.data = penumbra::SharedBytes::Copy(
      std::span(reinterpret_cast<const uint8_t*>(json.data()), json.size()));
  steering_response.chunks.push_back(std::move(steering_chunk));
  ASSERT_TRUE(
      transport->steering->SetScript(std::move(steering_response)).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  transport->steering->Pump();
  environment.RunUntilIdle();
  transport->primary->Pump();
  environment.RunUntilIdle();
  ASSERT_TRUE(sink->opened);
  sink->position = penumbra::MediaTime::FromSeconds(1);
  runner->PostTask([&source] {
    source->RequestSamples(1, 2, std::numeric_limits<size_t>::max());
  });
  environment.RunUntilIdle();
  transport->alternative->Pump();
  environment.RunUntilIdle();
  EXPECT_EQ(source->SelectedAudioTrackId(), selected.Value());
  EXPECT_EQ(
      std::ranges::count(transport->urls,
                         "https://steering.example/steer?_HLS_pathway=primary"),
      1);
  EXPECT_EQ(std::ranges::count(transport->urls,
                               "https://primary.example/segment0.ts"),
            1);
  EXPECT_EQ(std::ranges::count(transport->urls,
                               "https://alternative.example/segment1.ts"),
            1);
  EXPECT_FALSE(sink->error.has_value());
  runner->PostTask([&source] {
    const std::string previous_video = source->SelectedVideoTrackId();
    EXPECT_FALSE(source->SelectVideoTrack("video-incompatible"));
    EXPECT_EQ(source->SelectedVideoTrackId(), previous_video);
    EXPECT_TRUE(source->SelectVideoTrack("video-compatible"));
    EXPECT_EQ(source->SelectedVideoTrackId(), "video-compatible");
  });
  environment.RunUntilIdle();
  EXPECT_EQ(source->SelectedAudioTrackId(), selected.Value());
  runner->PostTask([&source] { source->Close(); });
  environment.RunUntilIdle();
}

TEST(AdaptiveSourceTest, MissingHlsRepresentationUsesAnotherRendition) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  presentation.protocol = manifest::Protocol::kHls;
  manifest::Track first =
      *MakeHlsTrack("missing", "https://primary.example/missing.ts", "primary");
  manifest::Track alternative = *MakeHlsTrack(
      "available", "https://alternative.example/segment.ts", "alternative");
  first.bandwidth_bps = 500'000;
  alternative.bandwidth_bps = 250'000;
  std::get<manifest::HlsTrackExtension>(alternative.extension)
      .stable_variant_id.reset();
  std::get<manifest::HlsTrackExtension>(first.extension)
      .stable_variant_id.reset();
  manifest::SwitchingSet set;
  set.id = manifest::SwitchingSetId("video");
  set.type = penumbra::StreamType::kVideo;
  set.tracks.push_back(manifest::Freeze(std::move(first)));
  set.tracks.push_back(manifest::Freeze(std::move(alternative)));
  manifest::Period period;
  period.id = manifest::PeriodId("period");
  period.start = penumbra::MediaTime::Zero();
  period.duration = presentation.duration;
  period.switching_sets.push_back(manifest::Freeze(std::move(set)));
  presentation.periods.clear();
  presentation.periods.push_back(manifest::Freeze(std::move(period)));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  config.recovery.backoff.max_attempts = 0;

  auto transport = std::make_shared<RoutedTransport>();
  transport->primary = std::make_shared<penumbra::test::FakeHttpTransport>();
  transport->alternative =
      std::make_shared<penumbra::test::FakeHttpTransport>();
  penumbra::test::HttpScript missing;
  missing.status = 404;
  ASSERT_TRUE(transport->primary->SetScript(std::move(missing)).ok());
  const std::vector<uint8_t> fixture = ReadFixture("h264_aac.ts");
  ASSERT_FALSE(fixture.empty());
  penumbra::test::HttpScript successful;
  successful.response_start = absl::Milliseconds(1);
  successful.completion = absl::Milliseconds(2);
  penumbra::HttpChunk chunk;
  chunk.data = penumbra::SharedBytes::Adopt(fixture);
  chunk.arrival_time = absl::Milliseconds(2);
  successful.chunks.push_back(std::move(chunk));
  ASSERT_TRUE(transport->alternative->SetScript(std::move(successful)).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  transport->primary->Pump();
  environment.RunUntilIdle();
  transport->alternative->Pump();
  environment.RunUntilIdle();

  EXPECT_EQ(transport->urls, (std::vector<std::string>{
                                 "https://primary.example/missing.ts",
                                 "https://alternative.example/segment.ts"}));
  EXPECT_TRUE(sink->opened);
  EXPECT_FALSE(sink->error.has_value());
}

TEST(AdaptiveSourceTest, SteeringCloneRedirectsRedundantSegments) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  settings::Store store(settings::GetRegistry(), settings::Platform::kLinux);
  ASSERT_TRUE(store
                  .Set(settings::Layer::kIntegrator,
                       settings::kNetworkHttpConnectTimeoutMs,
                       absl::Milliseconds(2500))
                  .ok());
  config.settings = store.TakeSnapshot();
  manifest::Presentation presentation = *config.presentation;
  presentation.protocol = manifest::Protocol::kHls;
  manifest::HlsPresentationExtension hls;
  hls.content_steering = manifest::HlsContentSteering{
      .server_uri = "https://steering.example/steer", .pathway_id = "primary"};
  presentation.hls = std::move(hls);
  manifest::ExplicitSegmentIndexParameters index_parameters;
  for (std::int64_t sequence = 0; sequence < 2; ++sequence) {
    manifest::Segment segment;
    segment.sequence_number = sequence;
    segment.start = penumbra::MediaTime::FromSeconds(sequence * 4);
    segment.duration = penumbra::TimeDelta::FromSeconds(4);
    segment.uri =
        "https://primary.example/segment" + std::to_string(sequence) + ".ts";
    index_parameters.segments.push_back(std::move(segment));
  }
  auto index =
      manifest::ExplicitSegmentIndex::Create(std::move(index_parameters));
  ASSERT_TRUE(index.ok());
  manifest::SwitchingSet set;
  set.id = manifest::SwitchingSetId("video");
  set.type = penumbra::StreamType::kVideo;
  manifest::Track track =
      *MakeHlsTrack("video", "https://primary.example/segment0.ts", "primary");
  track.segments = manifest::SegmentIndexProvider::Resolved(*index);
  set.tracks.push_back(manifest::Freeze(std::move(track)));
  manifest::Period period;
  period.id = manifest::PeriodId("period");
  period.start = penumbra::MediaTime::Zero();
  period.duration = presentation.duration;
  period.switching_sets.push_back(manifest::Freeze(std::move(set)));
  presentation.periods.clear();
  presentation.periods.push_back(manifest::Freeze(std::move(period)));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  config.recovery.backoff.max_attempts = 0;
  config.buffer.forward_goal_ms = 4000;

  auto transport = std::make_shared<RoutedTransport>();
  transport->primary = std::make_shared<penumbra::test::FakeHttpTransport>();
  transport->alternative =
      std::make_shared<penumbra::test::FakeHttpTransport>();
  transport->steering = std::make_shared<penumbra::test::FakeHttpTransport>();
  const std::vector<uint8_t> fixture = ReadFixture("h264_aac.ts");
  ASSERT_FALSE(fixture.empty());
  penumbra::test::HttpScript successful;
  successful.response_start = absl::Milliseconds(1);
  successful.completion = absl::Milliseconds(2);
  penumbra::HttpChunk media_chunk;
  media_chunk.data = penumbra::SharedBytes::Adopt(fixture);
  media_chunk.arrival_time = absl::Milliseconds(2);
  successful.chunks.push_back(std::move(media_chunk));
  ASSERT_TRUE(transport->primary->SetScript(successful).ok());
  ASSERT_TRUE(transport->alternative->SetScript(std::move(successful)).ok());
  const std::string json =
      R"({"VERSION":1,"TTL":30,"PATHWAY-PRIORITY":["clone","primary"],"PATHWAY-CLONES":[{"BASE-ID":"primary","ID":"clone","URI-REPLACEMENT":{"HOST":"alternative.example"}}]})";
  penumbra::test::HttpScript steering_response;
  penumbra::HttpChunk steering_chunk;
  steering_chunk.data = penumbra::SharedBytes::Copy(
      std::span(reinterpret_cast<const uint8_t*>(json.data()), json.size()));
  steering_response.chunks.push_back(std::move(steering_chunk));
  ASSERT_TRUE(
      transport->steering->SetScript(std::move(steering_response)).ok());
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  transport->steering->Pump();
  environment.RunUntilIdle();
  transport->primary->Pump();
  environment.RunUntilIdle();
  ASSERT_TRUE(sink->opened);
  sink->position = penumbra::MediaTime::FromSeconds(1);
  runner->PostTask([&source] {
    source->RequestSamples(1, 1, std::numeric_limits<size_t>::max());
  });
  environment.RunUntilIdle();
  transport->alternative->Pump();
  environment.RunUntilIdle();

  EXPECT_EQ(transport->urls,
            (std::vector<std::string>{
                "https://steering.example/steer?_HLS_pathway=primary",
                "https://primary.example/segment0.ts",
                "https://alternative.example/segment1.ts"}));
  for (const auto& endpoint :
       {transport->steering, transport->primary, transport->alternative}) {
    for (const penumbra::HttpRequest& request : endpoint->Requests()) {
      EXPECT_EQ(request.connect_timeout, absl::Milliseconds(2500))
          << request.url;
    }
  }
  EXPECT_EQ(transport->steering->Requests().size(), 1U);
  EXPECT_TRUE(sink->opened);
  EXPECT_FALSE(sink->error.has_value());
  runner->PostTask([&source] { source->Close(); });
  environment.RunUntilIdle();
}

TEST(AdaptiveSourceTest, AccurateSeekKeepsRequestedPosition) {
  base::TestTaskEnvironment environment;
  auto source = AdaptiveSource::Create(MakeConfig(environment));
  ASSERT_TRUE(source.ok()) << source.status();
  const SeekPoint point =
      (*source)->ResolveSeek(penumbra::MediaTime::FromMilliseconds(5500),
                             SeekMode::kAccurate, FastSeekSnap::kPrevious);
  EXPECT_EQ(point.presentation_time,
            penumbra::MediaTime::FromMilliseconds(5500));
  EXPECT_EQ(point.decode_time, penumbra::MediaTime::FromMilliseconds(5500));
}

AdaptiveSourceConfig WithStartWithSap(AdaptiveSourceConfig config,
                                      std::optional<int32_t> sap) {
  manifest::Presentation presentation = *config.presentation;
  manifest::Period period = *presentation.periods.front();
  manifest::SwitchingSet set = *period.switching_sets.front();
  manifest::Track track = *set.tracks.front();
  manifest::DashTrackExtension extension;
  extension.start_with_sap = sap;
  track.extension = std::move(extension);
  set.tracks.front() = manifest::Freeze(std::move(track));
  period.switching_sets.front() = manifest::Freeze(std::move(set));
  presentation.periods.front() = manifest::Freeze(std::move(period));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  return config;
}

AdaptiveSourceConfig WithHlsIndependentSegments(AdaptiveSourceConfig config,
                                                bool independent) {
  manifest::Presentation presentation = *config.presentation;
  presentation.protocol = manifest::Protocol::kHls;
  manifest::HlsPresentationExtension hls;
  hls.independent_segments = independent;
  presentation.hls = std::move(hls);
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  return config;
}

SeekPoint FastSeekPoint(AdaptiveSourceConfig config, int64_t milliseconds,
                        FastSeekSnap snap) {
  auto source = AdaptiveSource::Create(std::move(config));
  EXPECT_TRUE(source.ok()) << source.status();
  return (*source)->ResolveSeek(
      penumbra::MediaTime::FromMilliseconds(milliseconds), SeekMode::kFast,
      snap);
}

TEST(AdaptiveSourceTest, FastSeekChoosesContainingSegmentBoundary) {
  base::TestTaskEnvironment environment;
  const SeekPoint point =
      FastSeekPoint(WithStartWithSap(MakeConfig(environment), 1), 5500,
                    FastSeekSnap::kPrevious);
  EXPECT_EQ(point.presentation_time, penumbra::MediaTime::FromSeconds(4));
  EXPECT_EQ(point.decode_time, penumbra::MediaTime::FromSeconds(4));
}

TEST(AdaptiveSourceTest, FastSeekNearestChoosesNearestSegmentBoundary) {
  base::TestTaskEnvironment environment;
  const SeekPoint point =
      FastSeekPoint(WithStartWithSap(MakeConfig(environment), 2), 6500,
                    FastSeekSnap::kNearest);
  EXPECT_EQ(point.presentation_time, penumbra::MediaTime::FromSeconds(8));
  EXPECT_EQ(point.decode_time, penumbra::MediaTime::FromSeconds(8));
}

TEST(AdaptiveSourceTest, FastSeekSnapsToHlsSegmentsDeclaredIndependent) {
  base::TestTaskEnvironment environment;
  const SeekPoint previous =
      FastSeekPoint(WithHlsIndependentSegments(MakeConfig(environment), true),
                    5500, FastSeekSnap::kPrevious);
  EXPECT_EQ(previous.presentation_time, penumbra::MediaTime::FromSeconds(4));
  EXPECT_EQ(previous.decode_time, penumbra::MediaTime::FromSeconds(4));
  const SeekPoint nearest =
      FastSeekPoint(WithHlsIndependentSegments(MakeConfig(environment), true),
                    6500, FastSeekSnap::kNearest);
  EXPECT_EQ(nearest.presentation_time, penumbra::MediaTime::FromSeconds(8));
  EXPECT_EQ(nearest.decode_time, penumbra::MediaTime::FromSeconds(8));
}

TEST(AdaptiveSourceTest, FastSeekIsAccurateWhenSegmentsMayNotStartOnKeyframes) {
  base::TestTaskEnvironment environment;
  struct Case {
    const char* name;
    AdaptiveSourceConfig config;
  };
  const std::vector<Case> cases = {
      {"dash without startWithSAP", MakeConfig(environment)},
      {"dash startWithSAP 0", WithStartWithSap(MakeConfig(environment), 0)},
      {"dash startWithSAP 3 (open GOP)",
       WithStartWithSap(MakeConfig(environment), 3)},
      {"hls without EXT-X-INDEPENDENT-SEGMENTS",
       WithHlsIndependentSegments(MakeConfig(environment), false)},
  };
  for (const Case& test_case : cases) {
    SCOPED_TRACE(test_case.name);
    const SeekPoint previous =
        FastSeekPoint(test_case.config, 5500, FastSeekSnap::kPrevious);
    EXPECT_EQ(previous.presentation_time,
              penumbra::MediaTime::FromMilliseconds(5500));
    EXPECT_EQ(previous.decode_time, penumbra::MediaTime::FromSeconds(4));
    const SeekPoint nearest =
        FastSeekPoint(test_case.config, 6500, FastSeekSnap::kNearest);
    EXPECT_EQ(nearest.presentation_time,
              penumbra::MediaTime::FromMilliseconds(6500));
    EXPECT_EQ(nearest.decode_time, penumbra::MediaTime::FromSeconds(4));
  }
}

TEST(AdaptiveSourceTest, LiveDurationIsReportedAsInfinite) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  auto presentation =
      std::make_shared<manifest::Presentation>(*config.presentation);
  presentation->type = manifest::PresentationType::kDynamic;
  presentation->duration = penumbra::TimeDelta::Unknown();
  presentation->live = manifest::LiveInfo{};
  config.presentation = std::move(presentation);
  auto source = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(source.ok()) << source.status();
  const SeekPoint point =
      (*source)->ResolveSeek(penumbra::MediaTime::FromSeconds(1),
                             SeekMode::kFast, FastSeekSnap::kPrevious);
  EXPECT_EQ(point.decode_time, penumbra::MediaTime::Zero());
}

TEST(AdaptiveSourceTest, DashUtcTimingCompletesBeforeAnySegmentRequest) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  config.fetch.max_media_requests_per_stream = 4;
  auto presentation =
      std::make_shared<manifest::Presentation>(*config.presentation);
  presentation->type = manifest::PresentationType::kDynamic;
  presentation->duration = penumbra::TimeDelta::Unknown();
  manifest::LiveInfo live;
  live.availability_start_time = absl::UnixEpoch();
  live.window_start = penumbra::MediaTime::Zero();
  live.window_end = penumbra::MediaTime::FromSeconds(12);
  live.time_shift_depth = penumbra::TimeDelta::FromSeconds(10);
  live.suggested_presentation_delay = penumbra::TimeDelta::FromSeconds(2);
  live.target_segment_duration = penumbra::TimeDelta::FromSeconds(4);
  presentation->live = live;
  manifest::DashPresentationExtension dash;
  dash.utc_timings.push_back(
      {"urn:mpeg:dash:utc:http-xsdate:2014", "https://time.example/utc"});
  presentation->dash_extension = dash;
  config.presentation = presentation;
  config.wall_clock = [] { return absl::UnixEpoch() - absl::Seconds(20); };
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  penumbra::test::HttpScript script;
  const std::string time_body = "1970-01-01T00:00:10Z";
  script.chunks.push_back(
      {.data = penumbra::SharedBytes::Adopt(
           std::vector<std::uint8_t>(time_body.begin(), time_body.end())),
       .arrival_time = absl::Milliseconds(1)});
  script.request_start = absl::Milliseconds(0);
  script.response_start = absl::Milliseconds(1);
  script.completion = absl::Milliseconds(2);
  ASSERT_TRUE(transport->SetScript(std::move(script)).ok());
  config.transport = transport;
  const std::shared_ptr<base::SequencedTaskRunner> runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  const std::vector<penumbra::HttpRequest> before_sync = transport->Requests();
  ASSERT_EQ(before_sync.size(), 1U);
  EXPECT_EQ(before_sync.front().request_class,
            penumbra::RequestClass::kManifest);
  EXPECT_EQ(before_sync.front().url, "https://time.example/utc");
  transport->Pump();
  environment.RunUntilIdle();
  const std::vector<penumbra::HttpRequest> after_sync = transport->Requests();
  ASSERT_GT(after_sync.size(), 1U);
  EXPECT_TRUE(std::any_of(after_sync.begin() + 1, after_sync.end(),
                          [](const penumbra::HttpRequest& request) {
                            return request.url ==
                                   "https://cdn.example/segment2.m4s";
                          }));
  EXPECT_TRUE(std::all_of(after_sync.begin() + 1, after_sync.end(),
                          [](const penumbra::HttpRequest& request) {
                            return request.request_class ==
                                   penumbra::RequestClass::kMedia;
                          }));
  runner->PostTask([&source] { source->Close(); });
  environment.RunUntilIdle();
}

TEST(AdaptiveSourceTest, DynamicToStaticUpdateReportsTheFinalDuration) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  auto dynamic = std::make_shared<manifest::Presentation>(*config.presentation);
  dynamic->type = manifest::PresentationType::kDynamic;
  dynamic->duration = penumbra::TimeDelta::Unknown();
  manifest::LiveInfo live;
  live.availability_start_time = absl::UnixEpoch();
  live.window_start = penumbra::MediaTime::Zero();
  live.window_end = penumbra::MediaTime::FromSeconds(12);
  live.time_shift_depth = penumbra::TimeDelta::FromSeconds(10);
  live.suggested_presentation_delay = penumbra::TimeDelta::FromSeconds(2);
  live.target_segment_duration = penumbra::TimeDelta::FromSeconds(4);
  dynamic->live = live;
  config.presentation = dynamic;
  config.wall_clock = [] { return absl::UnixEpoch() + absl::Seconds(10); };
  const std::shared_ptr<base::SequencedTaskRunner> runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  auto ended = std::make_shared<manifest::Presentation>(*dynamic);
  ended->type = manifest::PresentationType::kStatic;
  ended->duration = penumbra::TimeDelta::FromSeconds(12);
  ended->live.reset();
  runner->PostTask([&source, ended] {
    EXPECT_TRUE(source->UpdatePresentation(ended).ok());
  });
  environment.RunUntilIdle();
  ASSERT_TRUE(sink->changed_duration.has_value());
  EXPECT_EQ(*sink->changed_duration, penumbra::MediaTime::FromSeconds(12));
  source->Close();
}

penumbra::test::HttpScript RepeatingFixtureScript() {
  penumbra::test::HttpScript script;
  script.request_start = absl::Milliseconds(0);
  script.response_start = absl::Milliseconds(1);
  script.completion = absl::Milliseconds(2);
  penumbra::HttpChunk chunk;
  chunk.data = penumbra::SharedBytes::Adopt(ReadFixture("fragmented_sidx.mp4"));
  chunk.arrival_time = absl::Milliseconds(2);
  script.chunks.push_back(std::move(chunk));
  return script;
}

std::vector<std::string> RequestedUrls(
    const penumbra::test::FakeHttpTransport& transport) {
  std::vector<std::string> urls;
  for (const auto& request : transport.Requests()) {
    urls.push_back(request.url);
  }
  return urls;
}

void DrainAndRequest(base::TestTaskEnvironment& environment,
                     penumbra::test::FakeHttpTransport& transport,
                     const std::shared_ptr<base::SequencedTaskRunner>& runner,
                     AdaptiveSource& source, const RecordingSink& sink,
                     int rounds) {
  for (int round = 0; round < rounds && !sink.ended; ++round) {
    transport.Pump();
    environment.RunUntilIdle();
    runner->PostTask([&source] {
      source.RequestSamples(1, 1, std::numeric_limits<size_t>::max());
    });
    environment.RunUntilIdle();
  }
}

TEST(AdaptiveSourceTest, StaticDashPlaysConsecutivePeriodsBeforeEnding) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeTwoPeriodVideoConfig(environment);
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  ASSERT_TRUE(transport->SetScript(RepeatingFixtureScript()).ok());
  config.transport = transport;
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  const auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  DrainAndRequest(environment, *transport, runner, *source, *sink, 12);

  const std::vector<std::string> urls = RequestedUrls(*transport);
  const auto first = std::ranges::find(urls, "https://cdn.example/period0.m4s");
  const auto second =
      std::ranges::find(urls, "https://cdn.example/period1.m4s");
  ASSERT_NE(first, urls.end());
  ASSERT_NE(second, urls.end());
  EXPECT_LT(first, second);
  EXPECT_TRUE(sink->ended);
  EXPECT_EQ(sink->ended_tracks.size(), 1U);
  EXPECT_FALSE(sink->error.has_value());
  source->Close();
}

TEST(AdaptiveSourceTest, StaticDashLoadsTheNextPeriodAcrossAPlaybackGap) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeGappedDashConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  manifest::Period third = *presentation.periods.back();
  third.id = manifest::PeriodId("2");
  third.start = penumbra::MediaTime::FromSeconds(12);
  manifest::SwitchingSet video = *third.switching_sets.front();
  const std::string third_url = "https://cdn.example/period2.m4s";
  video.tracks.front() =
      MakeTrackAt("video", penumbra::StreamType::kVideo, 12, third_url);
  third.switching_sets.front() = manifest::Freeze(std::move(video));
  presentation.periods.push_back(manifest::Freeze(std::move(third)));
  presentation.duration = penumbra::TimeDelta::FromSeconds(16);
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  config.buffer.forward_goal_ms = 2000;
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  ASSERT_TRUE(transport->SetScript(RepeatingFixtureScript()).ok());
  config.transport = transport;
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  const auto sink = std::make_shared<RecordingSink>();
  sink->position = penumbra::MediaTime::Zero();
  runner->PostTask([&source, sink] {
    source->Open(sink);
    source->RequestSamples(1, 1, std::numeric_limits<size_t>::max());
  });
  environment.RunUntilIdle();
  transport->Pump();
  environment.RunUntilIdle();
  const std::string second_url = "https://cdn.example/period1.m4s";
  const auto before_gap = RequestedUrls(*transport);
  EXPECT_NE(std::ranges::find(before_gap, "https://cdn.example/period0.m4s"),
            before_gap.end());
  EXPECT_EQ(std::ranges::find(before_gap, second_url), before_gap.end());

  sink->position = penumbra::MediaTime::FromSeconds(4);
  environment.FastForwardBy(absl::Seconds(2));
  transport->Pump();
  environment.RunUntilIdle();
  const auto across_gap = RequestedUrls(*transport);
  EXPECT_NE(std::ranges::find(across_gap, second_url), across_gap.end());
  EXPECT_EQ(std::ranges::find(across_gap, third_url), across_gap.end());

  sink->position = penumbra::MediaTime::FromSeconds(11);
  environment.FastForwardBy(absl::Seconds(2));
  const auto after_gap = RequestedUrls(*transport);
  EXPECT_NE(std::ranges::find(after_gap, third_url), after_gap.end());
  EXPECT_FALSE(sink->error.has_value());
  source->Close();
}

TEST(AdaptiveSourceTest, DashTransitionSelectsTheNextPeriodTrack) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeTwoPeriodVideoConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  manifest::Period second = *presentation.periods.back();
  manifest::SwitchingSet video = *second.switching_sets.front();
  video.tracks.front() = MakeTrackAt("video-next", penumbra::StreamType::kVideo,
                                     4, "https://cdn.example/period1.m4s");
  second.switching_sets.front() = manifest::Freeze(std::move(video));
  presentation.periods.back() = manifest::Freeze(std::move(second));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  ASSERT_TRUE(transport->SetScript(RepeatingFixtureScript()).ok());
  config.transport = transport;
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  const auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  EXPECT_EQ(source->SelectedVideoTrackId(), "video");
  DrainAndRequest(environment, *transport, runner, *source, *sink, 12);
  EXPECT_EQ(source->SelectedVideoTrackId(), "video-next");
  EXPECT_TRUE(sink->ended);
  EXPECT_FALSE(sink->error.has_value());
  ASSERT_EQ(sink->track_updates.size(), 1U);
  ASSERT_EQ(sink->track_updates.front().video.size(), 1U);
  EXPECT_EQ(sink->track_updates.front().video.front().id, "video-next");
  EXPECT_TRUE(sink->track_updates.front().video.front().selected);
  source->Close();
}

TEST(AdaptiveSourceTest, DashSeekBackIntoAnEarlierPeriodRepublishesItsTracks) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeTwoPeriodVideoConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  manifest::Period second = *presentation.periods.back();
  manifest::SwitchingSet video = *second.switching_sets.front();
  video.tracks.front() = MakeTrackAt("video-next", penumbra::StreamType::kVideo,
                                     4, "https://cdn.example/period1.m4s");
  second.switching_sets.front() = manifest::Freeze(std::move(video));
  presentation.periods.back() = manifest::Freeze(std::move(second));
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  ASSERT_TRUE(transport->SetScript(RepeatingFixtureScript()).ok());
  config.transport = transport;
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  const auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  transport->Pump();
  environment.RunUntilIdle();
  ASSERT_TRUE(sink->opened);
  ASSERT_EQ(sink->description.video_tracks.size(), 1U);
  EXPECT_EQ(sink->description.video_tracks.front().id, "video");
  const auto seek_to = [&](penumbra::SeekTicket ticket, int64_t seconds) {
    runner->PostTask([&source, ticket, seconds] {
      source->Seek(ticket, penumbra::MediaTime::FromSeconds(seconds));
    });
    environment.RunUntilIdle();
    transport->Pump();
    environment.RunUntilIdle();
  };
  const auto videos_since = [&](size_t first) {
    std::vector<std::string> ids;
    for (size_t index = first; index < sink->track_updates.size(); ++index) {
      EXPECT_EQ(sink->track_updates[index].video.size(), 1U);
      ids.push_back(sink->track_updates[index].video.front().id);
    }
    return ids;
  };
  ASSERT_FALSE(sink->track_updates.empty());
  EXPECT_EQ(sink->track_updates.back().video.front().id, "video-next");
  const size_t before_rewind = sink->track_updates.size();
  seek_to(1, 0);
  const std::vector<std::string> rewound = videos_since(before_rewind);
  ASSERT_FALSE(rewound.empty());
  EXPECT_EQ(rewound.front(), "video");
  EXPECT_EQ(rewound.size(), 2U);
  EXPECT_EQ(rewound.back(), "video-next");
  source->Close();
}

TEST(AdaptiveSourceTest, DashTransitionsKeepTheSelectedAudioLanguage) {
  constexpr int64_t kPeriods = 5;
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  presentation.duration = penumbra::TimeDelta::FromSeconds(4 * kPeriods);
  presentation.periods.clear();
  for (int64_t index = 0; index < kPeriods; ++index) {
    const std::string suffix = std::to_string(index);
    const int64_t start = index * 4;
    manifest::Period period;
    period.id = manifest::PeriodId("period-" + suffix);
    period.start = penumbra::MediaTime::FromSeconds(start);
    period.duration = penumbra::TimeDelta::FromSeconds(4);
    manifest::SwitchingSet video;
    video.id = manifest::SwitchingSetId("video");
    video.type = penumbra::StreamType::kVideo;
    video.tracks.push_back(
        MakeTrackAt("video-" + suffix, penumbra::StreamType::kVideo, start,
                    "https://cdn.example/video-" + suffix + ".m4s"));
    period.switching_sets.push_back(manifest::Freeze(std::move(video)));
    for (const std::string language : {"en", "es"}) {
      manifest::SwitchingSet audio;
      audio.id = manifest::SwitchingSetId("audio-" + language);
      audio.type = penumbra::StreamType::kAudio;
      audio.language = language;
      audio.roles = {manifest::Role::kMain};
      const std::string name = absl::StrCat("audio-", language, "-", suffix);
      audio.tracks.push_back(
          MakeTrackAt(name, penumbra::StreamType::kAudio, start,
                      absl::StrCat("https://cdn.example/", name, ".m4s")));
      period.switching_sets.push_back(manifest::Freeze(std::move(audio)));
    }
    presentation.periods.push_back(manifest::Freeze(std::move(period)));
  }
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  config.initial_audio_track = manifest::TrackId("audio-es-0");
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  ASSERT_TRUE(transport->SetScript(RepeatingFixtureScript()).ok());
  config.transport = transport;
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  const auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  ASSERT_EQ(source->SelectedAudioTrackId(), "audio-es-0");
  for (int round = 0; round < 40 && sink->ended_tracks.size() < 2; ++round) {
    transport->Pump();
    environment.RunUntilIdle();
    runner->PostTask([&source] {
      for (const uint32_t track : {1U, 2U}) {
        source->RequestSamples(1, track, std::numeric_limits<size_t>::max());
      }
    });
    environment.RunUntilIdle();
  }
  const std::vector<std::string> urls = RequestedUrls(*transport);
  for (int64_t index = 0; index < kPeriods; ++index) {
    SCOPED_TRACE(index);
    const std::string suffix = std::to_string(index);
    EXPECT_EQ(std::ranges::count(
                  urls, "https://cdn.example/video-" + suffix + ".m4s"),
              1);
    EXPECT_EQ(std::ranges::count(
                  urls, "https://cdn.example/audio-es-" + suffix + ".m4s"),
              1);
    EXPECT_EQ(std::ranges::count(
                  urls, "https://cdn.example/audio-en-" + suffix + ".m4s"),
              0);
  }
  EXPECT_EQ(source->SelectedVideoTrackId(), "video-4");
  EXPECT_EQ(source->SelectedAudioTrackId(), "audio-es-4");
  EXPECT_EQ(sink->ended_tracks.size(), 2U);
  EXPECT_FALSE(sink->error.has_value());
  ASSERT_EQ(sink->track_updates.size(), static_cast<size_t>(kPeriods - 1));
  for (size_t index = 0; index < sink->track_updates.size(); ++index) {
    SCOPED_TRACE(index);
    const std::string suffix = std::to_string(index + 1);
    const auto& update = sink->track_updates[index];
    ASSERT_EQ(update.video.size(), 1U);
    EXPECT_EQ(update.video.front().id, "video-" + suffix);
    ASSERT_EQ(update.audio.size(), 2U);
    EXPECT_EQ(update.audio[0].language, "en");
    EXPECT_FALSE(update.audio[0].enabled);
    EXPECT_EQ(update.audio[1].id, "audio-es-" + suffix);
    EXPECT_TRUE(update.audio[1].enabled);
  }
  source->Close();
}

TEST(AdaptiveSourceTest, LiveDashWaitsForTheNextPeriodBeforeEnding) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeTwoPeriodVideoConfig(environment);
  manifest::Presentation presentation = *config.presentation;
  presentation.type = manifest::PresentationType::kDynamic;
  presentation.duration = penumbra::TimeDelta::Infinite();
  manifest::LiveInfo live;
  live.availability_start_time = absl::UnixEpoch();
  live.window_start = penumbra::MediaTime::Zero();
  live.window_end = penumbra::MediaTime::FromSeconds(8);
  live.suggested_presentation_delay = penumbra::TimeDelta::FromSeconds(0);
  presentation.live = live;
  manifest::Presentation first_only = presentation;
  first_only.periods.pop_back();
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(first_only));
  config.dash_start_delay_ms = 0;
  config.wall_clock = [] { return absl::UnixEpoch() + absl::Seconds(3); };
  auto transport = std::make_shared<penumbra::test::FakeHttpTransport>();
  ASSERT_TRUE(transport->SetScript(RepeatingFixtureScript()).ok());
  config.transport = transport;
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  const auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  DrainAndRequest(environment, *transport, runner, *source, *sink, 6);
  EXPECT_FALSE(sink->ended);
  EXPECT_FALSE(sink->error.has_value());
  const std::vector<std::string> before = RequestedUrls(*transport);
  EXPECT_EQ(std::ranges::count(before, "https://cdn.example/period1.m4s"), 0);

  auto updated = std::make_shared<manifest::Presentation>(presentation);
  runner->PostTask([&source, updated] {
    EXPECT_TRUE(source->UpdatePresentation(updated).ok());
  });
  environment.RunUntilIdle();
  DrainAndRequest(environment, *transport, runner, *source, *sink, 6);
  const std::vector<std::string> after = RequestedUrls(*transport);
  EXPECT_GE(std::ranges::count(after, "https://cdn.example/period1.m4s"), 1);
  EXPECT_FALSE(sink->ended);
  EXPECT_FALSE(sink->error.has_value());

  auto ended = std::make_shared<manifest::Presentation>(presentation);
  ended->type = manifest::PresentationType::kStatic;
  ended->duration = penumbra::TimeDelta::FromSeconds(8);
  ended->live.reset();
  runner->PostTask([&source, ended] {
    EXPECT_TRUE(source->UpdatePresentation(ended).ok());
  });
  environment.RunUntilIdle();
  DrainAndRequest(environment, *transport, runner, *source, *sink, 6);
  EXPECT_TRUE(sink->ended);
  EXPECT_FALSE(sink->error.has_value());
  source->Close();
}

class RoutingTransport final : public penumbra::HttpTransport {
 public:
  void Add(std::string url, std::vector<uint8_t> bytes) {
    resources_.emplace(std::move(url), std::move(bytes));
  }

  absl::StatusOr<std::unique_ptr<penumbra::HttpRequestHandle>> Start(
      penumbra::HttpRequest request,
      std::shared_ptr<penumbra::HttpTransportCallbacks> callbacks) override {
    penumbra::test::HttpScript script;
    const auto found = resources_.find(request.url);
    if (found == resources_.end()) {
      script.status = 404;
    } else {
      script.completion = absl::Milliseconds(1);
      script.chunks.push_back({.data = penumbra::SharedBytes::Adopt(
                                   std::vector<uint8_t>(found->second)),
                               .arrival_time = absl::Milliseconds(1)});
    }
    Request pending;
    pending.url = request.url;
    pending.transport = std::make_unique<penumbra::test::FakeHttpTransport>();
    absl::Status status = pending.transport->SetScript(std::move(script));
    if (!status.ok()) {
      return status;
    }
    auto handle =
        pending.transport->Start(std::move(request), std::move(callbacks));
    if (handle.ok()) {
      pending_.push_back(std::move(pending));
    }
    return handle;
  }

  absl::Status Stop() override { return absl::OkStatus(); }

  std::string ReleaseNext() {
    if (next_ >= pending_.size()) {
      return {};
    }
    Request& request = pending_[next_++];
    request.transport->Pump();
    released_.push_back(request.url);
    return request.url;
  }

  [[nodiscard]] std::string NextUrl() const {
    return next_ < pending_.size() ? pending_[next_].url : std::string{};
  }

  [[nodiscard]] const std::vector<std::string>& Released() const {
    return released_;
  }

 private:
  struct Request {
    std::string url;
    std::unique_ptr<penumbra::test::FakeHttpTransport> transport;
  };

  std::map<std::string, std::vector<uint8_t>> resources_;
  std::vector<Request> pending_;
  size_t next_ = 0;
  std::vector<std::string> released_;
};

struct CmafRendition {
  std::vector<uint8_t> init;
  std::vector<std::vector<uint8_t>> segments;
};

struct GoldenPacket {
  int64_t pts = 0;
  size_t size = 0;
  bool key = false;
};

uint32_t ReadBigEndian32(const std::vector<uint8_t>& bytes, size_t offset) {
  return (static_cast<uint32_t>(bytes[offset]) << 24) |
         (static_cast<uint32_t>(bytes[offset + 1]) << 16) |
         (static_cast<uint32_t>(bytes[offset + 2]) << 8) |
         static_cast<uint32_t>(bytes[offset + 3]);
}

CmafRendition SplitFragmentedMp4(const std::vector<uint8_t>& file) {
  CmafRendition rendition;
  size_t offset = 0;
  while (offset + 8 <= file.size()) {
    const size_t size = ReadBigEndian32(file, offset);
    if (size < 8 || offset + size > file.size()) {
      break;
    }
    const std::string type(
        file.begin() + static_cast<std::ptrdiff_t>(offset) + 4,
        file.begin() + static_cast<std::ptrdiff_t>(offset) + 8);
    const auto begin = file.begin() + static_cast<std::ptrdiff_t>(offset);
    const auto end = begin + static_cast<std::ptrdiff_t>(size);
    if (type == "ftyp" || type == "moov") {
      rendition.init.insert(rendition.init.end(), begin, end);
    } else if (type == "moof") {
      rendition.segments.emplace_back(begin, end);
    } else if (type == "mdat" && !rendition.segments.empty()) {
      rendition.segments.back().insert(rendition.segments.back().end(), begin,
                                       end);
    }
    offset += size;
  }
  return rendition;
}

std::vector<GoldenPacket> ReadGoldenPackets(const std::string& name) {
  std::ifstream input(std::string(LUX_ADAPTIVE_FIXTURE_DIR) + "/" + name +
                      ".packets");
  std::vector<GoldenPacket> packets;
  std::string line;
  while (std::getline(input, line)) {
    if (line.starts_with("stream ")) {
      continue;
    }
    std::istringstream fields(line);
    int64_t dts = 0;
    int64_t duration = 0;
    std::string flag;
    GoldenPacket packet;
    fields >> packet.pts >> dts >> duration >> packet.size >> flag;
    packet.key = flag == "K";
    packets.push_back(packet);
  }
  return packets;
}

int64_t SwitchBandwidth(const std::string& id) {
  if (id == "high") {
    return 1200000;
  }
  return id == "mid" ? 900000 : 300000;
}

std::string ForcedSwitchManifest(const std::vector<std::string>& ids,
                                 size_t segment_count,
                                 int64_t period_start_s = 0) {
  std::string xml = "<MPD type='static' mediaPresentationDuration='PT" +
                    std::to_string(8 + period_start_s) +
                    "S' minBufferTime='PT1S'><Period id='p' ";
  if (period_start_s != 0) {
    xml += "start='PT" + std::to_string(period_start_s) + "S' ";
  }
  xml +=
      "duration='PT8S'>"
      "<AdaptationSet id='v' mimeType='video/mp4' segmentAlignment='true' "
      "startWithSAP='1'>";
  for (const std::string& id : ids) {
    const bool high = id == "high";
    xml += "<Representation id='" + id + "' bandwidth='";
    xml += std::to_string(SwitchBandwidth(id));
    xml += "' width='";
    xml += high ? "320" : "160";
    xml += "' height='";
    xml += high ? "180" : "90";
    xml += "' frameRate='25' codecs='";
    xml += high ? "avc1.64000d" : "avc1.42c00a";
    xml +=
        "'><SegmentList timescale='12800' duration='25600'>"
        "<Initialization sourceURL='" +
        id + "/init.mp4'/>";
    for (size_t i = 0; i < segment_count; ++i) {
      xml += "<SegmentURL media='" + id + "/" + std::to_string(i) + ".m4s'/>";
    }
    xml += "</SegmentList></Representation>";
  }
  xml += "</AdaptationSet></Period></MPD>";
  return xml;
}

std::vector<uint8_t> ToBytes(const std::string& text) {
  return {text.begin(), text.end()};
}

std::string ForcedSwitchHlsMultivariant(const std::vector<std::string>& ids) {
  std::string playlist = "#EXTM3U\n#EXT-X-VERSION:7\n";
  for (const std::string& id : ids) {
    const bool high = id == "high";
    playlist += "#EXT-X-STREAM-INF:BANDWIDTH=";
    playlist += std::to_string(SwitchBandwidth(id));
    playlist += ",RESOLUTION=";
    playlist += high ? "320x180" : "160x90";
    playlist += ",FRAME-RATE=25.000,CODECS=\"";
    playlist += high ? "avc1.64000d" : "avc1.42c00a";
    playlist += "\"\n" + id + "/index.m3u8\n";
  }
  return playlist;
}

enum class SwitchContainer : uint8_t { kFmp4, kTs };

std::string_view SwitchSegmentSuffix(SwitchContainer container) {
  return container == SwitchContainer::kTs ? ".ts" : ".m4s";
}

std::string ForcedSwitchHlsMedia(size_t segment_count,
                                 SwitchContainer container) {
  std::string playlist =
      "#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:2\n"
      "#EXT-X-PLAYLIST-TYPE:VOD\n#EXT-X-INDEPENDENT-SEGMENTS\n";
  if (container == SwitchContainer::kFmp4) {
    playlist += "#EXT-X-MAP:URI=\"init.mp4\"\n";
  }
  for (size_t i = 0; i < segment_count; ++i) {
    playlist += "#EXTINF:2.000,\n" + std::to_string(i);
    playlist += SwitchSegmentSuffix(container);
    playlist += "\n";
  }
  playlist += "#EXT-X-ENDLIST\n";
  return playlist;
}

constexpr size_t kSwitchSegments = 4;
constexpr size_t kSwitchFramesPerSegment = 50;
constexpr int64_t kSwitchSegmentMs = 2000;
constexpr int64_t kSwitchLeadMs = 900;
constexpr int64_t kSwitchTsOriginMs = 1400;
constexpr int64_t kSwitchFrameUs = 40'000;

struct SwitchRendition {
  std::string id;
  std::string fixture;
  int32_t width = 0;
  int32_t height = 0;
  int64_t timescale = 0;
  CmafRendition cmaf;
  std::vector<GoldenPacket> golden;
};

CmafRendition LoadTsRendition(const std::string& stem) {
  CmafRendition rendition;
  for (size_t segment = 0; segment < kSwitchSegments; ++segment) {
    rendition.segments.push_back(
        ReadFixture(stem + "_" + std::to_string(segment) + ".ts"));
  }
  return rendition;
}

template <typename Transport>
std::vector<SwitchRendition> LoadSwitchRenditions(
    Transport& transport, SwitchContainer container = SwitchContainer::kFmp4,
    bool with_mid = false) {
  const bool ts = container == SwitchContainer::kTs;
  std::vector<SwitchRendition> renditions;
  renditions.push_back(
      {.id = "low",
       .fixture = ts ? "abr_ts_baseline_160x90.ts" : "abr_baseline_160x90.mp4",
       .width = 160,
       .height = 90,
       .timescale = ts ? 90000 : 12800,
       .cmaf = {},
       .golden = {}});
  renditions.push_back(
      {.id = "high",
       .fixture = ts ? "abr_ts_high_320x180.ts" : "abr_high_320x180.mp4",
       .width = 320,
       .height = 180,
       .timescale = ts ? 90000 : 12800,
       .cmaf = {},
       .golden = {}});
  for (SwitchRendition& rendition : renditions) {
    rendition.cmaf =
        ts ? LoadTsRendition(rendition.fixture.substr(
                 0, rendition.fixture.size() - std::string_view(".ts").size()))
           : SplitFragmentedMp4(ReadFixture(rendition.fixture));
    rendition.golden = ReadGoldenPackets(rendition.fixture);
    if (rendition.cmaf.init.empty() != ts ||
        rendition.cmaf.segments.size() != kSwitchSegments ||
        rendition.golden.size() != kSwitchSegments * kSwitchFramesPerSegment) {
      return {};
    }
  }
  if (with_mid) {
    SwitchRendition mid = renditions.front();
    mid.id = "mid";
    renditions.insert(renditions.begin() + 1, std::move(mid));
  }
  for (const SwitchRendition& rendition : renditions) {
    const std::string base = "https://cdn.example/" + rendition.id;
    transport.Add(base + "/index.m3u8",
                  ToBytes(ForcedSwitchHlsMedia(kSwitchSegments, container)));
    if (!ts) {
      transport.Add(base + "/init.mp4", rendition.cmaf.init);
    }
    for (size_t segment = 0; segment < kSwitchSegments; ++segment) {
      transport.Add(base + "/" + std::to_string(segment) +
                        std::string(SwitchSegmentSuffix(container)),
                    rendition.cmaf.segments.at(segment));
    }
  }
  return renditions;
}

class ForcedSwitchHarness {
 public:
  ForcedSwitchHarness(std::shared_ptr<RoutingTransport> transport,
                      const std::vector<SwitchRendition>& renditions,
                      manifest::Protocol protocol, SwitchContainer container,
                      int64_t dash_period_start_s = 0)
      : transport_(std::move(transport)),
        renditions_(renditions),
        protocol_(protocol),
        container_(container),
        dash_period_start_s_(dash_period_start_s) {}

  ForcedSwitchHarness(const ForcedSwitchHarness&) = delete;
  ForcedSwitchHarness& operator=(const ForcedSwitchHarness&) = delete;

  ~ForcedSwitchHarness() {
    if (runner_ != nullptr) {
      runner_->PostTask([this] { machine_.reset(); });
      environment_.RunUntilIdle();
    }
  }

  bool Start() {
    const bool hls = protocol_ == manifest::Protocol::kHls;
    const std::string manifest_url = hls ? "https://cdn.example/master.m3u8"
                                         : "https://cdn.example/manifest.mpd";
    std::vector<std::string> ids;
    ids.reserve(renditions_.size());
    for (const SwitchRendition& rendition : renditions_) {
      ids.push_back(rendition.id);
    }
    auto parsed =
        hls ? manifest::ParseHlsPlaylist(ForcedSwitchHlsMultivariant(ids),
                                         {.base_uri = manifest_url,
                                          .query_parameters = {},
                                          .imported_variables = {},
                                          .strict = true,
                                          .warning_sink = {}})
            : manifest::ParseDashMpd(ForcedSwitchManifest(ids, kSwitchSegments,
                                                          dash_period_start_s_),
                                     manifest_url);
    if (!parsed.ok()) {
      ADD_FAILURE() << parsed.status();
      return false;
    }
    if (hls) {
      parsed->type = manifest::PresentationType::kStatic;
      CollectHlsTrackIds(*parsed);
    }
    AdaptiveSourceConfig config = MakeConfig(environment_);
    config.presentation =
        std::make_shared<const manifest::Presentation>(std::move(*parsed));
    config.manifest_url = manifest_url;
    config.transport = transport_;
    config.fetch.max_concurrent_requests = 1;
    config.buffer.forward_goal_ms = 1000;
    config.initial_position =
        penumbra::MediaTime::FromSeconds(dash_period_start_s_);
    runner_ = config.runner;
    control_ = std::make_shared<penumbra::test::RunnerAdapter>(runner_);
    port_ = std::make_unique<penumbra::test::FakePort>(control_);
    auto created = AdaptiveSource::Create(std::move(config));
    if (!created.ok()) {
      ADD_FAILURE() << created.status();
      return false;
    }
    PlaybackStateMachine::Config machine_config;
    machine_config.buffer.forward_goal_ms = 1000;
    machine_config.buffer.start_threshold_ms = 250;
    machine_config.buffer.rebuffer_threshold_ms = 250;
    machine_config.evidence = evidence_;
    source_ = created->get();
    runner_->PostTask([&] {
      machine_ = std::make_unique<PlaybackStateMachine>(*port_, control_,
                                                        machine_config);
      machine_->Load([&]() -> std::unique_ptr<SampleSource> {
        return std::move(*created);
      });
    });
    environment_.RunUntilIdle();
    return true;
  }

  void KeepSelectedRendition() { switching_ = false; }

  void SwitchWhileFirstGroupIsPartlyBuffered() {
    ReleaseInits();
    ASSERT_EQ(transport_->ReleaseNext(), "https://cdn.example/low/0.m4s");
    environment_.RunUntilIdle();
    StartPlayback();
    ASSERT_GT(Samples().size(), 0U);
    ASSERT_LT(Samples().size(), kSwitchFramesPerSegment);
    runner_->PostTask([&] {
      ASSERT_GT(source_->QueuedVideoContinuation(), 0U);
      port_->LatestPlayer()->SetMediaTime(
          penumbra::MediaTime::FromMilliseconds(kSwitchSegmentMs - 100));
      ASSERT_TRUE(machine_->SelectVideoTrack(
          manifest::DashTrackId("v", renditions_.at(1).id).Value()));
    });
    environment_.RunUntilIdle();
    Grant(PositionBefore(1));
    ASSERT_EQ(Samples().size(), kSwitchFramesPerSegment);
    const std::string next_segment = "https://cdn.example/high/1.m4s";
    while (transport_->NextUrl() != next_segment) {
      ASSERT_TRUE(transport_->NextUrl().ends_with("init.mp4"));
      transport_->ReleaseNext();
      environment_.RunUntilIdle();
    }
    transport_->ReleaseNext();
    environment_.RunUntilIdle();
    Grant(PositionBefore(2));
  }

  bool PlayAllSegments() {
    for (size_t segment = 0; segment < kSwitchSegments; ++segment) {
      if (segment > 0) {
        Grant(PositionBefore(segment));
      }
      ReleaseInits();
      if (!transport_->NextUrl().ends_with(SwitchSegmentSuffix(container_))) {
        ADD_FAILURE() << "segment " << segment << " was not requested";
        return false;
      }
      if (switching_ && segment + 1 < kSwitchSegments) {
        Select(segment + 1);
      }
      transport_->ReleaseNext();
      environment_.RunUntilIdle();
      if (segment == 0) {
        StartPlayback();
      }
    }
    Grant(PositionBefore(kSwitchSegments));
    Grant(PositionBefore(kSwitchSegments));
    return !machine_->GetError().has_value();
  }

  std::vector<std::string> Events() {
    std::vector<std::string> names;
    runner_->PostTask([&] {
      for (auto& entry : machine_->Events().Drain()) {
        if (const auto* event = std::get_if<MediaEvent>(&entry)) {
          names.emplace_back(MediaEventName(event->type));
        } else if (auto& completion = std::get<PlayCompletion>(entry);
                   completion.callback) {
          completion.callback(completion.result);
        }
      }
    });
    environment_.RunUntilIdle();
    return names;
  }

  std::vector<penumbra::EncodedSample> Samples() {
    std::vector<penumbra::EncodedSample> samples;
    runner_->PostTask([&] { samples = port_->LatestPlayer()->Samples(); });
    environment_.RunUntilIdle();
    return samples;
  }

  [[nodiscard]] std::vector<penumbra::EvidenceRecord> Renditions() const {
    return evidence_->Renditions();
  }

 private:
  int64_t PositionBefore(size_t segment) const {
    const int64_t origin_ms = container_ == SwitchContainer::kTs
                                  ? kSwitchTsOriginMs
                                  : dash_period_start_s_ * 1000;
    return origin_ms + (static_cast<int64_t>(segment) * kSwitchSegmentMs) -
           kSwitchLeadMs;
  }

  void CollectHlsTrackIds(const manifest::Presentation& presentation) {
    for (const auto& set : presentation.periods.front()->switching_sets) {
      if (set->type != penumbra::StreamType::kVideo) {
        continue;
      }
      for (const auto& track : set->tracks) {
        hls_track_ids_.push_back(track->id.Value());
      }
    }
  }

  void Select(size_t index) {
    const size_t slot = index % renditions_.size();
    const std::string id =
        protocol_ == manifest::Protocol::kHls
            ? hls_track_ids_.at(slot)
            : manifest::DashTrackId("v", renditions_.at(slot).id).Value();
    runner_->PostTask([&, id] { EXPECT_TRUE(source_->SelectVideoTrack(id)); });
    environment_.RunUntilIdle();
  }

  void ReleaseInits() {
    while (transport_->NextUrl().ends_with("init.mp4") ||
           transport_->NextUrl().ends_with("index.m3u8")) {
      transport_->ReleaseNext();
      environment_.RunUntilIdle();
    }
  }

  void Grant(int64_t position_ms) {
    for (int round = 0; round < 2; ++round) {
      runner_->PostTask([&] {
        port_->LatestPlayer()->SetMediaTime(
            penumbra::MediaTime::FromMilliseconds(position_ms));
        static_cast<void>(
            port_->LatestPlayer()->RequestData(1, kSwitchFramesPerSegment));
      });
      environment_.RunUntilIdle();
    }
    environment_.FastForwardBy(
        absl::Milliseconds(PlaybackStateMachine::kMaxTimeUpdateIntervalMs));
  }

  void StartPlayback() {
    runner_->PostTask([&] {
      EXPECT_TRUE(
          port_->LatestPlayer()->EmitState(penumbra::PlayerState::kReady).ok());
      machine_->Play([](const PlayResult&) {});
    });
    environment_.RunUntilIdle();
    Grant(0);
  }

  base::TestTaskEnvironment environment_;
  std::shared_ptr<RoutingTransport> transport_;
  const std::vector<SwitchRendition>& renditions_;
  manifest::Protocol protocol_;
  SwitchContainer container_;
  int64_t dash_period_start_s_;
  std::shared_ptr<EvidenceCollector> evidence_ =
      std::make_shared<EvidenceCollector>();
  bool switching_ = true;
  std::vector<std::string> hls_track_ids_;
  std::shared_ptr<base::SequencedTaskRunner> runner_;
  std::shared_ptr<penumbra::test::RunnerAdapter> control_;
  std::unique_ptr<penumbra::test::FakePort> port_;
  std::unique_ptr<PlaybackStateMachine> machine_;
  SampleSource* source_ = nullptr;
};

void ExpectSwitchedSamples(const std::vector<penumbra::EncodedSample>& samples,
                           const std::vector<SwitchRendition>& renditions) {
  ASSERT_EQ(samples.size(), kSwitchSegments * kSwitchFramesPerSegment);
  const auto first =
      penumbra::ToMediaTime(samples.front().pts, penumbra::Rounding::kNearest);
  ASSERT_TRUE(first.has_value());
  const int64_t first_pts_us = first->InMicroseconds();
  for (size_t index = 0; index < samples.size(); ++index) {
    SCOPED_TRACE(index);
    const penumbra::EncodedSample& sample = samples.at(index);
    const size_t segment = index / kSwitchFramesPerSegment;
    const SwitchRendition& rendition =
        renditions.at(segment % renditions.size());
    const GoldenPacket& expected = rendition.golden.at(index);
    const auto pts =
        penumbra::ToMediaTime(sample.pts, penumbra::Rounding::kNearest);
    ASSERT_TRUE(pts.has_value());
    EXPECT_EQ(pts->InMicroseconds(),
              (expected.pts - rendition.golden.front().pts) * 1'000'000 /
                  rendition.timescale);
    EXPECT_EQ(pts->InMicroseconds() - first_pts_us,
              static_cast<int64_t>(index) * kSwitchFrameUs);
    EXPECT_EQ(sample.dts, sample.pts);
    EXPECT_EQ(sample.track_id, 1U);
    EXPECT_EQ(sample.data.size(), expected.size);
    EXPECT_EQ(sample.key_frame, expected.key);
    const bool segment_start = index % kSwitchFramesPerSegment == 0;
    EXPECT_EQ(sample.config_change != nullptr, segment > 0 && segment_start);
    if (sample.config_change == nullptr) {
      continue;
    }
    EXPECT_EQ(sample.config_change->codec, penumbra::CodecId::kH264);
    EXPECT_EQ(sample.config_change->track_id, 1U);
    const auto* video =
        std::get_if<penumbra::VideoInfo>(&sample.config_change->format);
    ASSERT_NE(video, nullptr);
    EXPECT_EQ(video->display_width, rendition.width);
    EXPECT_EQ(video->display_height, rendition.height);
  }
  for (size_t segment = 0; segment < kSwitchSegments; ++segment) {
    EXPECT_TRUE(samples.at(segment * kSwitchFramesPerSegment).key_frame);
  }
}

void ExpectForcedSwitchKeepsTheTimeline(
    manifest::Protocol protocol,
    SwitchContainer container = SwitchContainer::kFmp4) {
  auto transport = std::make_shared<RoutingTransport>();
  const std::vector<SwitchRendition> renditions =
      LoadSwitchRenditions(*transport, container);
  ASSERT_EQ(renditions.size(), 2U);
  ForcedSwitchHarness harness(transport, renditions, protocol, container);
  ASSERT_TRUE(harness.Start());
  ASSERT_TRUE(harness.PlayAllSegments());

  std::vector<std::string> media_urls;
  std::vector<std::string> init_urls;
  std::vector<std::string> playlist_urls;
  for (const std::string& url : transport->Released()) {
    if (url.ends_with("init.mp4")) {
      init_urls.push_back(url);
    } else if (url.ends_with(".m3u8")) {
      playlist_urls.push_back(url);
    } else {
      media_urls.push_back(url);
    }
  }
  const std::string suffix(SwitchSegmentSuffix(container));
  EXPECT_EQ(media_urls,
            (std::vector<std::string>{"https://cdn.example/low/0" + suffix,
                                      "https://cdn.example/high/1" + suffix,
                                      "https://cdn.example/low/2" + suffix,
                                      "https://cdn.example/high/3" + suffix}));
  std::ranges::sort(init_urls);
  if (container == SwitchContainer::kFmp4) {
    EXPECT_EQ(init_urls,
              (std::vector<std::string>{"https://cdn.example/high/init.mp4",
                                        "https://cdn.example/low/init.mp4"}));
  } else {
    EXPECT_TRUE(init_urls.empty());
  }
  std::ranges::sort(playlist_urls);
  std::vector<std::string> expected_playlists;
  if (protocol == manifest::Protocol::kHls) {
    expected_playlists = {"https://cdn.example/high/index.m3u8",
                          "https://cdn.example/high/index.m3u8",
                          "https://cdn.example/low/index.m3u8",
                          "https://cdn.example/low/index.m3u8"};
  }
  EXPECT_EQ(playlist_urls, expected_playlists);

  const std::vector<std::string> events = harness.Events();
  const auto first_playing = std::ranges::find(events, std::string("playing"));
  ASSERT_NE(first_playing, events.end());
  EXPECT_EQ(std::count(first_playing, events.end(), "waiting"), 0);
  EXPECT_EQ(std::count(events.begin(), events.end(), "error"), 0);
  EXPECT_EQ(std::count(events.begin(), events.end(), "stalled"), 0);
  ExpectSwitchedSamples(harness.Samples(), renditions);
}

TEST(AdaptiveSourceTest, VideoRestartPreservesTheUndeliveredEndOfTheOldGroup) {
  auto transport = std::make_shared<RoutingTransport>();
  const auto renditions = LoadSwitchRenditions(*transport);
  ASSERT_EQ(renditions.size(), 2U);
  ForcedSwitchHarness harness(transport, renditions, manifest::Protocol::kDash,
                              SwitchContainer::kFmp4);
  ASSERT_TRUE(harness.Start());
  ASSERT_NO_FATAL_FAILURE(harness.SwitchWhileFirstGroupIsPartlyBuffered());
  const auto samples = harness.Samples();
  ASSERT_EQ(samples.size(), 2 * kSwitchFramesPerSegment);
  for (size_t index = 0; index < samples.size(); ++index) {
    SCOPED_TRACE(index);
    const auto& rendition = renditions.at(index / kSwitchFramesPerSegment);
    EXPECT_EQ(samples[index].pts.value, rendition.golden.at(index).pts);
    EXPECT_EQ(samples[index].data.size(), rendition.golden.at(index).size);
  }
}

TEST(AdaptiveSourceTest, ForcedSwitchAtEverySegmentBoundaryKeepsTheTimeline) {
  ExpectForcedSwitchKeepsTheTimeline(manifest::Protocol::kDash);
}

TEST(AdaptiveSourceTest,
     ForcedHlsFmp4SwitchAtEverySegmentBoundaryKeepsTheTimeline) {
  ExpectForcedSwitchKeepsTheTimeline(manifest::Protocol::kHls);
}

TEST(AdaptiveSourceTest,
     ForcedHlsTsSwitchAtEverySegmentBoundaryKeepsTheTimeline) {
  ExpectForcedSwitchKeepsTheTimeline(manifest::Protocol::kHls,
                                     SwitchContainer::kTs);
}

void ExpectRenditionRecordPerSegment(manifest::Protocol protocol,
                                     SwitchContainer container,
                                     int64_t dash_period_start_s = 0) {
  auto transport = std::make_shared<RoutingTransport>();
  const std::vector<SwitchRendition> renditions =
      LoadSwitchRenditions(*transport, container, true);
  ASSERT_EQ(renditions.size(), 3U);
  ForcedSwitchHarness harness(transport, renditions, protocol, container,
                              dash_period_start_s);
  ASSERT_TRUE(harness.Start());
  ASSERT_TRUE(harness.PlayAllSegments());
  const std::vector<penumbra::EncodedSample> samples = harness.Samples();
  ASSERT_EQ(samples.size(), kSwitchSegments * kSwitchFramesPerSegment);
  const std::vector<penumbra::EvidenceRecord> records = harness.Renditions();
  ASSERT_EQ(records.size(), kSwitchSegments);
  for (size_t segment = 0; segment < kSwitchSegments; ++segment) {
    SCOPED_TRACE(segment);
    const penumbra::EvidenceRecord& record = records.at(segment);
    const size_t slot = segment % renditions.size();
    EXPECT_EQ(record.kind, penumbra::EvidenceKind::kRendition);
    EXPECT_EQ(record.track_id, 1U);
    EXPECT_NE(record.ticket, 0U);
    EXPECT_EQ(record.ticket, records.front().ticket);
    EXPECT_EQ(record.count, static_cast<int64_t>(slot));
    EXPECT_EQ(record.value, SwitchBandwidth(renditions.at(slot).id));
    EXPECT_EQ(record.media_time_us,
              SamplePtsUs(samples.at(segment * kSwitchFramesPerSegment)));
  }
  const int64_t origin_us = dash_period_start_s * 1'000'000;
  EXPECT_GE(records.front().media_time_us, origin_us);
}

TEST(AdaptiveSourceTest, DashForcedSwitchWritesOneRenditionRecordPerSegment) {
  ExpectRenditionRecordPerSegment(manifest::Protocol::kDash,
                                  SwitchContainer::kFmp4);
}

TEST(AdaptiveSourceTest,
     DashPeriodOffsetRenditionRecordsShareTheSampleTimeline) {
  ExpectRenditionRecordPerSegment(manifest::Protocol::kDash,
                                  SwitchContainer::kFmp4, 10);
}

TEST(AdaptiveSourceTest,
     HlsFmp4ForcedSwitchWritesOneRenditionRecordPerSegment) {
  ExpectRenditionRecordPerSegment(manifest::Protocol::kHls,
                                  SwitchContainer::kFmp4);
}

TEST(AdaptiveSourceTest,
     HlsTsForcedSwitchRenditionRecordsShareTheNonZeroOriginTimeline) {
  ExpectRenditionRecordPerSegment(manifest::Protocol::kHls,
                                  SwitchContainer::kTs);
}

TEST(AdaptiveSourceTest, ConsecutiveSegmentsOfOneRenditionWriteASingleRecord) {
  auto transport = std::make_shared<RoutingTransport>();
  const std::vector<SwitchRendition> renditions =
      LoadSwitchRenditions(*transport, SwitchContainer::kFmp4);
  ASSERT_EQ(renditions.size(), 2U);
  ForcedSwitchHarness harness(transport, renditions, manifest::Protocol::kDash,
                              SwitchContainer::kFmp4);
  harness.KeepSelectedRendition();
  ASSERT_TRUE(harness.Start());
  ASSERT_TRUE(harness.PlayAllSegments());
  const std::vector<penumbra::EncodedSample> samples = harness.Samples();
  ASSERT_EQ(samples.size(), kSwitchSegments * kSwitchFramesPerSegment);
  const std::vector<penumbra::EvidenceRecord> records = harness.Renditions();
  ASSERT_EQ(records.size(), 1U);
  EXPECT_EQ(records.front().count, 0);
  EXPECT_EQ(records.front().media_time_us, SamplePtsUs(samples.front()));
}

std::string MapChangeHlsMedia(size_t first_map_segments) {
  std::string playlist =
      "#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:2\n"
      "#EXT-X-PLAYLIST-TYPE:VOD\n#EXT-X-INDEPENDENT-SEGMENTS\n";
  for (size_t i = 0; i < kSwitchSegments; ++i) {
    const std::string id = i < first_map_segments ? "low" : "high";
    if (i == 0 || i == first_map_segments) {
      playlist +=
          "#EXT-X-MAP:URI=\"https://cdn.example/" + id + "/init.mp4\"\n";
    }
    playlist += "#EXTINF:2.000,\nhttps://cdn.example/" + id + "/" +
                std::to_string(i) + ".m4s\n";
  }
  playlist += "#EXT-X-ENDLIST\n";
  return playlist;
}

TEST(AdaptiveSourceTest, HlsMapChangeMidPlaylistReinitialisesWithoutAStall) {
  constexpr size_t kFirstMapSegments = 2;
  auto transport = std::make_shared<RoutingTransport>();
  std::vector<SwitchRendition> renditions =
      LoadSwitchRenditions(*transport, SwitchContainer::kFmp4);
  ASSERT_EQ(renditions.size(), 2U);
  transport->Add("https://cdn.example/main/index.m3u8",
                 ToBytes(MapChangeHlsMedia(kFirstMapSegments)));
  std::vector<SwitchRendition> single;
  single.push_back({.id = "main",
                    .fixture = "",
                    .width = 160,
                    .height = 90,
                    .timescale = 12800,
                    .cmaf = {},
                    .golden = {}});
  ForcedSwitchHarness harness(transport, single, manifest::Protocol::kHls,
                              SwitchContainer::kFmp4);
  harness.KeepSelectedRendition();
  ASSERT_TRUE(harness.Start());
  ASSERT_TRUE(harness.PlayAllSegments());

  std::vector<std::string> media_urls;
  std::vector<std::string> init_urls;
  for (const std::string& url : transport->Released()) {
    if (url.ends_with("init.mp4")) {
      init_urls.push_back(url);
    } else if (url.ends_with(".m4s")) {
      media_urls.push_back(url);
    }
  }
  EXPECT_EQ(init_urls,
            (std::vector<std::string>{"https://cdn.example/low/init.mp4",
                                      "https://cdn.example/high/init.mp4"}));
  EXPECT_EQ(
      media_urls,
      (std::vector<std::string>{
          "https://cdn.example/low/0.m4s", "https://cdn.example/low/1.m4s",
          "https://cdn.example/high/2.m4s", "https://cdn.example/high/3.m4s"}));

  const std::vector<std::string> events = harness.Events();
  const auto first_playing = std::ranges::find(events, std::string("playing"));
  ASSERT_NE(first_playing, events.end());
  EXPECT_EQ(std::count(first_playing, events.end(), "waiting"), 0);
  EXPECT_EQ(std::count(events.begin(), events.end(), "error"), 0);
  EXPECT_EQ(std::count(events.begin(), events.end(), "stalled"), 0);

  const std::vector<penumbra::EncodedSample> samples = harness.Samples();
  ASSERT_EQ(samples.size(), kSwitchSegments * kSwitchFramesPerSegment);
  const auto first =
      penumbra::ToMediaTime(samples.front().pts, penumbra::Rounding::kNearest);
  ASSERT_TRUE(first.has_value());
  for (size_t index = 0; index < samples.size(); ++index) {
    SCOPED_TRACE(index);
    const penumbra::EncodedSample& sample = samples.at(index);
    const size_t segment = index / kSwitchFramesPerSegment;
    const SwitchRendition& rendition =
        renditions.at(segment < kFirstMapSegments ? 0 : 1);
    const GoldenPacket& expected = rendition.golden.at(index);
    const auto pts =
        penumbra::ToMediaTime(sample.pts, penumbra::Rounding::kNearest);
    ASSERT_TRUE(pts.has_value());
    EXPECT_EQ(pts->InMicroseconds(),
              expected.pts * 1'000'000 / rendition.timescale);
    EXPECT_EQ(pts->InMicroseconds() - first->InMicroseconds(),
              static_cast<int64_t>(index) * kSwitchFrameUs);
    EXPECT_EQ(sample.data.size(), expected.size);
    EXPECT_EQ(sample.key_frame, expected.key);
    const bool map_boundary =
        index == kFirstMapSegments * kSwitchFramesPerSegment;
    ASSERT_EQ(sample.config_change != nullptr, map_boundary);
    if (!map_boundary) {
      continue;
    }
    const auto* video =
        std::get_if<penumbra::VideoInfo>(&sample.config_change->format);
    ASSERT_NE(video, nullptr);
    EXPECT_EQ(video->display_width, 320);
    EXPECT_EQ(video->display_height, 180);
  }
}

constexpr size_t kAudioFramesPerSegment = 94;
constexpr int64_t kAudioFrameTicks = 1024;
constexpr uint32_t kVideoPipelineTrackId = 1;
constexpr uint32_t kAudioPipelineTrackId = 2;

struct SwitchPeriod {
  int64_t start_s = 0;
  size_t first_segment = 0;
  size_t segments = 0;
};

std::vector<SwitchPeriod> OneSwitchPeriod() {
  return {{.start_s = 0, .first_segment = 0, .segments = kSwitchSegments}};
}

std::vector<SwitchPeriod> TwoSwitchPeriods() {
  return {{.start_s = 0, .first_segment = 0, .segments = 2},
          {.start_s = 4, .first_segment = 2, .segments = 2}};
}

std::string SwitchSegmentList(const SwitchPeriod& period, int64_t timescale,
                              int64_t duration, const std::string& id) {
  std::string xml = "<SegmentList timescale='";
  xml.append(std::to_string(timescale)).append("' duration='");
  xml.append(std::to_string(duration)).append("' presentationTimeOffset='");
  xml.append(std::to_string(period.start_s * timescale)).append("'>");
  xml.append("<Initialization sourceURL='").append(id).append("/init.mp4'/>");
  for (size_t i = 0; i < period.segments; ++i) {
    xml.append("<SegmentURL media='").append(id).append("/");
    xml.append(std::to_string(period.first_segment + i)).append(".m4s'/>");
  }
  xml += "</SegmentList>";
  return xml;
}

std::string AudioSwitchManifest(
    const std::vector<SwitchPeriod>& periods = OneSwitchPeriod(),
    const std::vector<std::string>& video_ids = {"low"},
    const std::vector<std::string>& languages = {"en", "es"}) {
  std::string xml =
      "<MPD type='static' mediaPresentationDuration='PT8S' "
      "minBufferTime='PT1S'>";
  for (size_t index = 0; index < periods.size(); ++index) {
    const SwitchPeriod& period = periods[index];
    xml.append("<Period id='p").append(std::to_string(index));
    xml.append("' start='PT").append(std::to_string(period.start_s));
    xml.append("S' duration='PT").append(std::to_string(period.segments * 2));
    xml.append("S'><AdaptationSet id='v' mimeType='video/mp4' ");
    xml.append("segmentAlignment='true' startWithSAP='1'>");
    for (const std::string& id : video_ids) {
      xml.append("<Representation id='").append(id);
      xml.append(id == "low"
                     ? "' bandwidth='300000' width='160' height='90' "
                     : "' bandwidth='900000' width='320' height='180' ");
      xml.append("frameRate='25' codecs='avc1.42c00a'>");
      xml.append(SwitchSegmentList(period, 12800, 25600, id));
      xml.append("</Representation>");
    }
    xml.append("</AdaptationSet>");
    for (const std::string& language : languages) {
      const std::string id = "a-" + language;
      const std::string_view role = language == "en" ? "main" : "alternate";
      xml.append("<AdaptationSet id='").append(id);
      xml.append("' mimeType='audio/mp4' lang='").append(language);
      xml.append("' segmentAlignment='true' startWithSAP='1'>");
      xml.append("<Role schemeIdUri='urn:mpeg:dash:role:2011' value='")
          .append(role);
      xml.append("'/><AudioChannelConfiguration ");
      xml.append("schemeIdUri='urn:mpeg:dash:23003:3:");
      xml.append("audio_channel_configuration:2011' value='2'/>");
      xml.append("<Representation id='").append(id);
      xml.append("' bandwidth='64000' audioSamplingRate='48000' ");
      xml.append("codecs='mp4a.40.2'>");
      xml.append(SwitchSegmentList(
          period, 48000, kAudioFramesPerSegment * kAudioFrameTicks, id));
      xml.append("</Representation></AdaptationSet>");
    }
    xml += "</Period>";
  }
  xml += "</MPD>";
  return xml;
}

struct AudioLanguage {
  std::string id;
  std::string fixture;
  std::vector<GoldenPacket> golden;
};

class AudioSwitchHarness {
 public:
  explicit AudioSwitchHarness(
      std::shared_ptr<RoutingTransport> transport,
      int64_t forward_goal_ms = 1000,
      std::vector<SwitchPeriod> periods = OneSwitchPeriod())
      : transport_(std::move(transport)),
        forward_goal_ms_(forward_goal_ms),
        periods_(std::move(periods)) {}

  AudioSwitchHarness(const AudioSwitchHarness&) = delete;
  AudioSwitchHarness& operator=(const AudioSwitchHarness&) = delete;

  ~AudioSwitchHarness() {
    if (runner_ != nullptr) {
      runner_->PostTask([this] { machine_.reset(); });
      environment_.RunUntilIdle();
    }
  }

  bool Start() {
    constexpr auto kManifestUrl = "https://cdn.example/manifest.mpd";
    auto parsed =
        manifest::ParseDashMpd(AudioSwitchManifest(periods_), kManifestUrl);
    if (!parsed.ok()) {
      ADD_FAILURE() << parsed.status();
      return false;
    }
    AdaptiveSourceConfig config = MakeConfig(environment_);
    config.presentation =
        std::make_shared<const manifest::Presentation>(std::move(*parsed));
    config.manifest_url = kManifestUrl;
    config.transport = transport_;
    config.fetch.max_concurrent_requests = 1;
    config.buffer.forward_goal_ms = forward_goal_ms_;
    runner_ = config.runner;
    control_ = std::make_shared<penumbra::test::RunnerAdapter>(runner_);
    port_ = std::make_unique<penumbra::test::FakePort>(control_);
    auto created = AdaptiveSource::Create(std::move(config));
    if (!created.ok()) {
      ADD_FAILURE() << created.status();
      return false;
    }
    PlaybackStateMachine::Config machine_config;
    machine_config.buffer.forward_goal_ms = forward_goal_ms_;
    machine_config.buffer.start_threshold_ms = 250;
    machine_config.buffer.rebuffer_threshold_ms = 250;
    runner_->PostTask([&] {
      machine_ = std::make_unique<PlaybackStateMachine>(*port_, control_,
                                                        machine_config);
      machine_->Load([&]() -> std::unique_ptr<SampleSource> {
        return std::move(*created);
      });
    });
    environment_.RunUntilIdle();
    return true;
  }

  void AllowTruncation() {
    constexpr auto kGuard = penumbra::TimeDelta::FromMilliseconds(200);
    runner_->PostTask([&] {
      port_->SetTruncationGuard(kGuard);
      port_->LatestPlayer()->SetTruncationGuard(kGuard);
    });
    environment_.RunUntilIdle();
  }

  size_t Truncations() {
    size_t count = 0;
    runner_->PostTask(
        [&] { count = port_->LatestPlayer()->Truncations().size(); });
    environment_.RunUntilIdle();
    return count;
  }

  std::string SelectedAudio() {
    std::string id;
    runner_->PostTask([&] { id = machine_->SelectedAudioTrackId(); });
    environment_.RunUntilIdle();
    return id;
  }

  std::string SelectedVideo() {
    std::string id;
    runner_->PostTask([&] { id = machine_->SelectedVideoTrackId(); });
    environment_.RunUntilIdle();
    return id;
  }

  bool SelectAudio(const std::string& id) {
    bool selected = false;
    runner_->PostTask([&] { selected = machine_->SelectAudioTrack(id); });
    environment_.RunUntilIdle();
    return selected;
  }

  void ReleaseAll() {
    for (int guard = 0; guard < 16 && !transport_->NextUrl().empty(); ++guard) {
      transport_->ReleaseNext();
      environment_.RunUntilIdle();
    }
  }

  void StartPlayback() {
    runner_->PostTask([&] {
      EXPECT_TRUE(
          port_->LatestPlayer()->EmitState(penumbra::PlayerState::kReady).ok());
      machine_->Play([](const PlayResult&) {});
    });
    environment_.RunUntilIdle();
    Grant(0);
  }

  void Grant(int64_t position_ms) {
    for (int round = 0; round < 2; ++round) {
      runner_->PostTask([&] {
        port_->LatestPlayer()->SetMediaTime(
            penumbra::MediaTime::FromMilliseconds(position_ms));
        static_cast<void>(port_->LatestPlayer()->RequestData(
            kVideoPipelineTrackId, kSwitchFramesPerSegment));
        static_cast<void>(port_->LatestPlayer()->RequestData(
            kAudioPipelineTrackId, kAudioFramesPerSegment));
      });
      environment_.RunUntilIdle();
    }
    environment_.FastForwardBy(
        absl::Milliseconds(PlaybackStateMachine::kMaxTimeUpdateIntervalMs));
  }

  std::vector<std::string> Events() {
    std::vector<std::string> names;
    runner_->PostTask([&] {
      for (auto& entry : machine_->Events().Drain()) {
        if (const auto* event = std::get_if<MediaEvent>(&entry)) {
          names.emplace_back(MediaEventName(event->type));
        } else if (auto& completion = std::get<PlayCompletion>(entry);
                   completion.callback) {
          completion.callback(completion.result);
        }
      }
    });
    environment_.RunUntilIdle();
    return names;
  }

  std::vector<penumbra::EncodedSample> Samples(uint32_t track_id) {
    std::vector<penumbra::EncodedSample> samples;
    runner_->PostTask([&] {
      for (const penumbra::EncodedSample& sample :
           port_->LatestPlayer()->Samples()) {
        if (sample.track_id == track_id) {
          samples.push_back(sample);
        }
      }
    });
    environment_.RunUntilIdle();
    return samples;
  }

  bool HasError() {
    bool failed = false;
    runner_->PostTask([&] { failed = machine_->GetError().has_value(); });
    environment_.RunUntilIdle();
    return failed;
  }

 private:
  base::TestTaskEnvironment environment_;
  std::shared_ptr<RoutingTransport> transport_;
  int64_t forward_goal_ms_;
  std::vector<SwitchPeriod> periods_;
  std::shared_ptr<base::SequencedTaskRunner> runner_;
  std::shared_ptr<penumbra::test::RunnerAdapter> control_;
  std::unique_ptr<penumbra::test::FakePort> port_;
  std::unique_ptr<PlaybackStateMachine> machine_;
};

TEST(AdaptiveSourceTest, AudioSwitchReplacesAFullyBufferedPeriod) {
  auto transport = std::make_shared<RoutingTransport>();
  const std::vector<SwitchRendition> video = [&] {
    std::vector<SwitchRendition> loaded = LoadSwitchRenditions(*transport);
    loaded.resize(1);
    return loaded;
  }();
  ASSERT_EQ(video.size(), 1U);
  std::vector<AudioLanguage> languages;
  languages.push_back({.id = "en",
                       .fixture = "abr_audio_en.m4a",
                       .golden = ReadGoldenPackets("abr_audio_en.m4a")});
  languages.push_back({.id = "es",
                       .fixture = "abr_audio_es.m4a",
                       .golden = ReadGoldenPackets("abr_audio_es.m4a")});
  for (const AudioLanguage& language : languages) {
    const CmafRendition cmaf =
        SplitFragmentedMp4(ReadFixture(language.fixture));
    ASSERT_EQ(cmaf.segments.size(), kSwitchSegments);
    const std::string base = "https://cdn.example/a-" + language.id;
    transport->Add(base + "/init.mp4", cmaf.init);
    for (size_t segment = 0; segment < kSwitchSegments; ++segment) {
      transport->Add(base + "/" + std::to_string(segment) + ".m4s",
                     cmaf.segments.at(segment));
    }
  }

  AudioSwitchHarness harness(transport, 60000);
  ASSERT_TRUE(harness.Start());
  harness.ReleaseAll();
  harness.StartPlayback();
  harness.ReleaseAll();
  const size_t released = transport->Released().size();
  ASSERT_NE(std::ranges::find(transport->Released(),
                              "https://cdn.example/a-en/3.m4s"),
            transport->Released().end());

  EXPECT_TRUE(harness.SelectAudio("dash/a-es/a-es"));
  harness.ReleaseAll();
  for (int64_t position = 500; position <= 7500; position += 500) {
    harness.Grant(position);
    harness.ReleaseAll();
  }
  EXPECT_FALSE(harness.HasError());

  const std::vector<std::string> requested(
      transport->Released().begin() + static_cast<std::ptrdiff_t>(released),
      transport->Released().end());
  EXPECT_EQ(requested,
            (std::vector<std::string>{"https://cdn.example/a-es/init.mp4",
                                      "https://cdn.example/a-es/2.m4s",
                                      "https://cdn.example/a-es/3.m4s"}));
  const std::vector<penumbra::EncodedSample> samples =
      harness.Samples(kAudioPipelineTrackId);
  ASSERT_FALSE(samples.empty());
  EXPECT_EQ(samples.back().data.size(), languages.at(1).golden.back().size);
}

template <class Transport>
std::vector<AudioLanguage> LoadAudioLanguages(Transport& transport) {
  std::vector<AudioLanguage> languages;
  languages.push_back({.id = "en",
                       .fixture = "abr_audio_en.m4a",
                       .golden = ReadGoldenPackets("abr_audio_en.m4a")});
  languages.push_back({.id = "es",
                       .fixture = "abr_audio_es.m4a",
                       .golden = ReadGoldenPackets("abr_audio_es.m4a")});
  for (const AudioLanguage& language : languages) {
    const CmafRendition cmaf =
        SplitFragmentedMp4(ReadFixture(language.fixture));
    EXPECT_EQ(cmaf.segments.size(), kSwitchSegments);
    EXPECT_EQ(language.golden.size(), kSwitchSegments * kAudioFramesPerSegment);
    const std::string base = "https://cdn.example/a-" + language.id;
    transport.Add(base + "/init.mp4", cmaf.init);
    for (size_t segment = 0; segment < cmaf.segments.size(); ++segment) {
      transport.Add(base + "/" + std::to_string(segment) + ".m4s",
                    cmaf.segments.at(segment));
    }
  }
  return languages;
}

TEST(AdaptiveSourceTest, AudioLanguageSwitchKeepsVideoOnItsTimeline) {
  auto transport = std::make_shared<RoutingTransport>();
  const std::vector<SwitchRendition> video = [&] {
    std::vector<SwitchRendition> loaded = LoadSwitchRenditions(*transport);
    loaded.resize(1);
    return loaded;
  }();
  ASSERT_EQ(video.size(), 1U);
  const std::vector<AudioLanguage> languages = LoadAudioLanguages(*transport);
  ASSERT_EQ(languages.size(), 2U);

  ASSERT_NE(languages[0].golden[kAudioFramesPerSegment].size,
            languages[1].golden[kAudioFramesPerSegment].size);

  AudioSwitchHarness harness(transport);
  ASSERT_TRUE(harness.Start());
  EXPECT_EQ(harness.SelectedAudio(), "dash/a-en/a-en");
  EXPECT_EQ(harness.SelectedVideo(), "dash/v/low");
  harness.ReleaseAll();
  harness.StartPlayback();
  harness.ReleaseAll();
  EXPECT_TRUE(harness.SelectAudio("dash/a-es/a-es"));
  EXPECT_EQ(harness.SelectedAudio(), "dash/a-es/a-es");
  EXPECT_EQ(harness.SelectedVideo(), "dash/v/low");
  for (int64_t position = 500; position <= 7100; position += 500) {
    harness.Grant(position);
    harness.ReleaseAll();
  }
  harness.Grant(8000);
  harness.Grant(8000);
  EXPECT_FALSE(harness.HasError());

  EXPECT_EQ(
      transport->Released(),
      (std::vector<std::string>{
          "https://cdn.example/low/init.mp4",
          "https://cdn.example/a-en/init.mp4", "https://cdn.example/low/0.m4s",
          "https://cdn.example/a-en/0.m4s", "https://cdn.example/a-es/init.mp4",
          "https://cdn.example/a-es/0.m4s", "https://cdn.example/low/1.m4s",
          "https://cdn.example/a-es/1.m4s", "https://cdn.example/low/2.m4s",
          "https://cdn.example/a-es/2.m4s", "https://cdn.example/low/3.m4s",
          "https://cdn.example/a-es/3.m4s"}));

  const std::vector<std::string> events = harness.Events();
  const auto first_playing = std::ranges::find(events, std::string("playing"));
  ASSERT_NE(first_playing, events.end());
  EXPECT_EQ(std::count(first_playing, events.end(), "waiting"), 0);
  EXPECT_EQ(std::count(events.begin(), events.end(), "error"), 0);
  EXPECT_EQ(std::count(events.begin(), events.end(), "stalled"), 0);
  EXPECT_EQ(std::count(events.begin(), events.end(), "ended"), 1);

  const std::vector<penumbra::EncodedSample> video_samples =
      harness.Samples(kVideoPipelineTrackId);
  ASSERT_EQ(video_samples.size(), kSwitchSegments * kSwitchFramesPerSegment);
  for (size_t index = 0; index < video_samples.size(); ++index) {
    SCOPED_TRACE(index);
    const penumbra::EncodedSample& sample = video_samples.at(index);
    const GoldenPacket& expected = video.front().golden.at(index);
    const auto pts =
        penumbra::ToMediaTime(sample.pts, penumbra::Rounding::kNearest);
    ASSERT_TRUE(pts.has_value());
    EXPECT_EQ(pts->InMicroseconds(),
              static_cast<int64_t>(index) * kSwitchFrameUs);
    EXPECT_EQ(sample.data.size(), expected.size);
    EXPECT_EQ(sample.key_frame, expected.key);
    EXPECT_EQ(sample.config_change, nullptr);
  }

  const std::vector<penumbra::EncodedSample> audio_samples =
      harness.Samples(kAudioPipelineTrackId);
  ASSERT_EQ(audio_samples.size(), kSwitchSegments * kAudioFramesPerSegment);
  size_t switch_index = audio_samples.size();
  for (size_t index = 0; index < audio_samples.size(); ++index) {
    if (audio_samples.at(index).data.size() !=
        languages.at(0).golden.at(index).size) {
      switch_index = index;
      break;
    }
  }
  EXPECT_GT(switch_index, 0U);
  EXPECT_LT(switch_index, kAudioFramesPerSegment);
  for (size_t index = 0; index < audio_samples.size(); ++index) {
    SCOPED_TRACE(index);
    const penumbra::EncodedSample& sample = audio_samples.at(index);
    const AudioLanguage& language = languages.at(index < switch_index ? 0 : 1);
    EXPECT_EQ(sample.pts,
              (penumbra::Timestamp{
                  .value = static_cast<int64_t>(index) * kAudioFrameTicks,
                  .time_base = penumbra::Rational::Of(1, 48000)}));
    EXPECT_EQ(sample.data.size(), language.golden.at(index).size);
    EXPECT_EQ(sample.config_change, nullptr);
  }
}

class ManualTransport final : public penumbra::HttpTransport {
 public:
  void Add(std::string url, std::vector<uint8_t> bytes) {
    resources_.emplace(std::move(url), std::move(bytes));
  }

  absl::StatusOr<std::unique_ptr<penumbra::HttpRequestHandle>> Start(
      penumbra::HttpRequest request,
      std::shared_ptr<penumbra::HttpTransportCallbacks> callbacks) override {
    penumbra::test::HttpScript script;
    const auto found = resources_.find(request.url);
    if (found == resources_.end()) {
      script.status = 404;
    } else {
      const absl::Duration busy = request.url.ends_with(".m4s")
                                      ? absl::Milliseconds(1)
                                      : absl::ZeroDuration();
      script.request_start = timeline_end_;
      script.response_start = timeline_end_;
      script.completion = timeline_end_ + busy;
      script.chunks.push_back({.data = penumbra::SharedBytes::Adopt(
                                   std::vector<uint8_t>(found->second)),
                               .arrival_time = script.completion});
      timeline_end_ = script.completion;
    }
    auto entry = std::make_shared<Entry>();
    entry->url = request.url;
    entry->transport = std::make_unique<penumbra::test::FakeHttpTransport>();
    absl::Status status = entry->transport->SetScript(std::move(script));
    if (!status.ok()) {
      return status;
    }
    auto inner =
        entry->transport->Start(std::move(request), std::move(callbacks));
    if (!inner.ok()) {
      return inner.status();
    }
    entries_.push_back(entry);
    return std::unique_ptr<penumbra::HttpRequestHandle>(
        std::make_unique<Handle>(entry, *std::move(inner)));
  }

  absl::Status Stop() override { return absl::OkStatus(); }

  std::string ReleaseNext() {
    for (const auto& entry : entries_) {
      if (!entry->released && !entry->cancelled) {
        entry->released = true;
        entry->transport->Pump();
        delivered_.push_back(entry->url);
        return entry->url;
      }
    }
    return {};
  }

  [[nodiscard]] std::string NextUrl() const {
    for (const auto& entry : entries_) {
      if (!entry->released && !entry->cancelled) {
        return entry->url;
      }
    }
    return {};
  }

  [[nodiscard]] const std::vector<std::string>& Delivered() const {
    return delivered_;
  }

  std::string ReleaseNextWithout(std::string_view held) {
    for (const auto& entry : entries_) {
      if (!entry->released && !entry->cancelled &&
          entry->url.find(held) == std::string::npos) {
        entry->released = true;
        entry->transport->Pump();
        delivered_.push_back(entry->url);
        return entry->url;
      }
    }
    return {};
  }

  [[nodiscard]] std::vector<std::string> PendingUrls() const {
    std::vector<std::string> urls;
    for (const auto& entry : entries_) {
      if (!entry->released && !entry->cancelled) {
        urls.push_back(entry->url);
      }
    }
    return urls;
  }

  [[nodiscard]] std::vector<std::string> Cancelled() const {
    std::vector<std::string> urls;
    for (const auto& entry : entries_) {
      if (entry->cancelled) {
        urls.push_back(entry->url);
      }
    }
    return urls;
  }

 private:
  struct Entry {
    std::string url;
    std::unique_ptr<penumbra::test::FakeHttpTransport> transport;
    bool released = false;
    bool cancelled = false;
  };

  class Handle final : public penumbra::HttpRequestHandle {
   public:
    Handle(std::shared_ptr<Entry> entry,
           std::unique_ptr<penumbra::HttpRequestHandle> inner)
        : entry_(std::move(entry)), inner_(std::move(inner)) {}

    void Cancel() override {
      if (!entry_->released) {
        entry_->cancelled = true;
      }
      inner_->Cancel();
    }
    absl::Status Pause() override { return inner_->Pause(); }
    absl::Status Resume() override { return inner_->Resume(); }

   private:
    std::shared_ptr<Entry> entry_;
    std::unique_ptr<penumbra::HttpRequestHandle> inner_;
  };

  std::map<std::string, std::vector<uint8_t>> resources_;
  std::vector<std::shared_ptr<Entry>> entries_;
  std::vector<std::string> delivered_;
  absl::Duration timeline_end_ = absl::ZeroDuration();
};

constexpr std::string_view kSwitchBaseUrl = "https://cdn.example/";
constexpr size_t kAutomaticSwitchSegments = 8;
constexpr uint32_t kSwitchSegmentTicks = 4000;

class SplitLoadWindow final : public fetch::LoadPolicy {
 public:
  [[nodiscard]] fetch::LoadWindow WindowFor(
      fetch::StreamKind kind) const override {
    static_cast<void>(kind);
    return {.demand_until = penumbra::MediaTime::FromSeconds(16),
            .prefetch_until = penumbra::MediaTime::FromSeconds(32)};
  }
};

std::string SwitchMediaUrl(std::string_view rendition, size_t segment) {
  return absl::StrCat(kSwitchBaseUrl, rendition, "/", segment, ".m4s");
}

void AddSwitchMedia(ManualTransport& transport, std::string_view rendition,
                    uint32_t sample_bytes) {
  demux::test::TrackSpec video;
  video.codec = demux::test::TestCodec::kAvc;
  video.samples.assign(
      kAutomaticSwitchSegments,
      demux::test::MakeSample(sample_bytes, kSwitchSegmentTicks, 0, true));
  demux::test::FragmentedSpec spec;
  spec.tracks = {std::move(video)};
  spec.fragments = kAutomaticSwitchSegments;
  spec.samples_per_fragment = 1;
  const auto file = demux::test::BuildFragmented(spec);
  const auto at = [&](uint64_t offset) {
    return file.bytes.begin() + static_cast<std::ptrdiff_t>(offset);
  };
  transport.Add(absl::StrCat(kSwitchBaseUrl, rendition, "/init.mp4"),
                {file.bytes.begin(), at(file.init_size)});

  std::string playlist =
      "#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-TARGETDURATION:4\n"
      "#EXT-X-PLAYLIST-TYPE:VOD\n#EXT-X-MAP:URI=\"init.mp4\"\n";
  for (size_t segment = 0; segment < spec.fragments; ++segment) {
    const auto begin = at(file.fragment_offsets.at(segment));
    const auto end = segment + 1 < spec.fragments
                         ? at(file.fragment_offsets.at(segment + 1))
                         : file.bytes.end();
    transport.Add(SwitchMediaUrl(rendition, segment), {begin, end});
    absl::StrAppend(&playlist, "#EXTINF:4,\n", segment, ".m4s\n");
  }
  absl::StrAppend(&playlist, "#EXT-X-ENDLIST\n");
  transport.Add(absl::StrCat(kSwitchBaseUrl, rendition, "/index.m3u8"),
                {playlist.begin(), playlist.end()});
}

TEST(AdaptiveSourceTest,
     EarlyAvailableSegmentsKeepNormalSpeedAtTheTargetLatency) {
  constexpr std::size_t kSegments = 16;
  constexpr std::size_t kFramesPerSegment = 4;
  constexpr absl::Duration kStep = absl::Milliseconds(50);
  demux::test::TrackSpec video;
  video.id = 1;
  video.timescale = 1000;
  video.codec = demux::test::TestCodec::kAvc;
  for (std::size_t index = 0; index < kSegments * kFramesPerSegment; ++index) {
    video.samples.push_back(
        demux::test::MakeSample(200, 500, 0, index % kFramesPerSegment == 0));
  }
  demux::test::FragmentedSpec spec;
  spec.tracks = {std::move(video)};
  spec.fragments = kSegments;
  spec.samples_per_fragment = kFramesPerSegment;
  const auto file = demux::test::BuildFragmented(spec);
  const auto at = [&file](uint64_t offset) {
    return file.bytes.begin() + static_cast<std::ptrdiff_t>(offset);
  };
  auto transport = std::make_shared<RoutingTransport>();
  transport->Add("https://cdn.example/init.mp4",
                 {file.bytes.begin(), at(file.init_size)});
  for (std::size_t segment = 0; segment < kSegments; ++segment) {
    transport->Add(
        absl::StrCat("https://cdn.example/", segment + 1, ".m4s"),
        {at(file.fragment_offsets.at(segment)),
         segment + 1 < kSegments ? at(file.fragment_offsets.at(segment + 1))
                                 : file.bytes.end()});
  }
  auto parsed = manifest::ParseDashMpd(R"(
    <MPD type="dynamic" availabilityStartTime="1970-01-01T00:00:00Z"
         publishTime="1970-01-01T00:00:08Z"
         suggestedPresentationDelay="PT5S">
      <Period id="p" start="PT0S">
        <AdaptationSet id="v" contentType="video" mimeType="video/mp4">
          <Representation id="r" bandwidth="1000000" codecs="avc1.42E01E">
            <SegmentTemplate timescale="1" duration="2"
                availabilityTimeOffset="1.5"
                initialization="init.mp4" media="$Number$.m4s"/>
          </Representation>
        </AdaptationSet>
      </Period>
    </MPD>)",
                                       "https://cdn.example/manifest.mpd");
  ASSERT_TRUE(parsed.ok()) << parsed.status();

  base::TestTaskEnvironment environment;
  const base::TimeTicks started = environment.clock().NowTicks();
  auto config = MakeConfig(environment);
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(*parsed));
  config.transport = transport;
  config.wall_clock = [&environment, started] {
    return absl::UnixEpoch() + absl::Milliseconds(10'200) +
           (environment.clock().NowTicks() - started);
  };
  std::size_t known_segments = 0;
  config.on_dash_presentation =
      [&known_segments](
          const std::shared_ptr<const manifest::Presentation>& presentation,
          const std::string&) {
        known_segments = presentation->periods.front()
                             ->switching_sets.front()
                             ->tracks.front()
                             ->segments.Index()
                             ->size();
      };
  const auto runner = config.runner;
  auto control = std::make_shared<penumbra::test::RunnerAdapter>(runner);
  auto port = std::make_unique<penumbra::test::FakePort>(control);
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();

  PlaybackStateMachine::Config machine_config;
  machine_config.clock = &environment.clock();
  std::unique_ptr<PlaybackStateMachine> machine;
  runner->PostTask([&] {
    machine =
        std::make_unique<PlaybackStateMachine>(*port, control, machine_config);
    machine->Load(
        [&]() -> std::unique_ptr<SampleSource> { return std::move(*created); });
  });
  const auto serve = [&] {
    environment.RunUntilIdle();
    while (!transport->NextUrl().empty()) {
      transport->ReleaseNext();
      environment.RunUntilIdle();
    }
  };
  serve();
  ASSERT_NE(port->LatestPlayer(), nullptr);
  const std::size_t joined_segments = known_segments;
  int64_t position_us = 0;
  runner->PostTask([&] {
    position_us = machine->CurrentTime().InMicroseconds();
    EXPECT_TRUE(
        port->LatestPlayer()->EmitState(penumbra::PlayerState::kReady).ok());
    machine->Play([](const PlayResult&) {});
  });
  environment.RunUntilIdle();
  runner->PostTask([&] {
    EXPECT_TRUE(port->LatestPlayer()
                    ->EmitState(penumbra::PlayerState::kPresenting)
                    .ok());
  });
  serve();

  runner->PostTask([&] {
    EXPECT_EQ(machine->TargetLatency(), penumbra::TimeDelta::FromSeconds(5));
  });
  environment.RunUntilIdle();
  EXPECT_EQ(position_us, 5'200'000);
  int64_t latency_ms = 0;
  int64_t highest_ms = 0;
  for (int step = 0; step < 160; ++step) {
    runner->PostTask([&] {
      const std::vector<double>& rates = port->LatestPlayer()->Rates();
      const double rate = rates.empty() ? 1.0 : rates.back();
      position_us += static_cast<int64_t>(
          static_cast<double>(absl::ToInt64Microseconds(kStep)) * rate);
      port->LatestPlayer()->SetMediaTime(
          penumbra::MediaTime::FromMicroseconds(position_us));
      static_cast<void>(
          port->LatestPlayer()->RequestData(1, kFramesPerSegment));
    });
    environment.RunUntilIdle();
    environment.FastForwardBy(kStep);
    serve();
    runner->PostTask([&] {
      EXPECT_EQ(machine->GetLiveCatchUpRate(), 1.0) << "step " << step;
      latency_ms = machine->LiveLatency()->InMicroseconds() / 1000;
    });
    environment.RunUntilIdle();
    highest_ms = std::max(highest_ms, latency_ms);
    const int64_t clock_us =
        absl::ToInt64Microseconds(absl::Milliseconds(10'200) +
                                  (environment.clock().NowTicks() - started));
    EXPECT_EQ(clock_us - position_us, 5'000'000) << "step " << step;
  }
  EXPECT_GE(known_segments, joined_segments + 3);
  EXPECT_LE(highest_ms, 5000);
  EXPECT_FALSE(machine->GetError().has_value());
  runner->PostTask([&] { machine.reset(); });
  environment.RunUntilIdle();
}

TEST(AdaptiveSourceStartupTest, SecondVideoRequestWaitsForThePortDisplay) {
  class ViewportSink final : public RecordingSink {
   public:
    std::optional<AdaptationLimits> StartupAdaptationLimits() override {
      if (!opened) {
        return std::nullopt;
      }
      AdaptationLimits limits;
      limits.output.display_width = 160;
      limits.output.display_height = 90;
      return limits;
    }
  };

  base::TestTaskEnvironment environment;
  auto config = MakeConfig(environment);
  auto presentation = manifest::ParseDashMpd(
      ForcedSwitchManifest({"high", "low"}, kSwitchSegments),
      config.manifest_url);
  ASSERT_TRUE(presentation.ok()) << presentation.status();
  auto period = *presentation->periods.front();
  manifest::SwitchingSet audio;
  audio.id = manifest::SwitchingSetId("audio");
  audio.type = penumbra::StreamType::kAudio;
  audio.tracks.push_back(MakeAudioTrack("audio"));
  period.switching_sets.push_back(manifest::Freeze(std::move(audio)));
  presentation->periods.front() = manifest::Freeze(std::move(period));
  config.presentation =
      std::make_shared<const manifest::Presentation>(*std::move(presentation));
  auto transport = std::make_shared<ManualTransport>();
  LoadSwitchRenditions(*transport);
  const std::string audio_url = "https://cdn.example/segment0.m4s";
  transport->Add(audio_url, ReadFixture("abr_audio_en.m4a"));
  config.transport = transport;
  config.fetch.max_media_requests_per_stream = 3;
  config.fetch.link_min_sample_bytes = 1'048'576;
  StartOnTheFirstRendition(config);
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = *std::move(created);
  auto sink = std::make_shared<ViewportSink>();
  runner->PostTask([&] { source->Open(sink); });
  environment.RunUntilIdle();

  ASSERT_EQ(transport->ReleaseNext(), "https://cdn.example/high/init.mp4");
  environment.RunUntilIdle();
  ASSERT_EQ(transport->ReleaseNext(), SwitchMediaUrl("high", 0));
  environment.RunUntilIdle();
  EXPECT_FALSE(sink->opened);
  EXPECT_EQ(transport->PendingUrls(), (std::vector<std::string>{audio_url}));

  ASSERT_EQ(transport->ReleaseNext(), audio_url);
  environment.RunUntilIdle();
  EXPECT_TRUE(sink->opened);
  EXPECT_FALSE(sink->error.has_value());
  const auto pending = transport->PendingUrls();
  EXPECT_NE(std::ranges::find(pending, SwitchMediaUrl("low", 1)),
            pending.end());
  EXPECT_EQ(std::ranges::find(pending, SwitchMediaUrl("high", 1)),
            pending.end());
  runner->PostTask([&] { source->Close(); });
  environment.RunUntilIdle();
}

void ExpectAutomaticSwitchPreservesSampleTimeline(
    manifest::Presentation presentation, std::string manifest_url) {
  constexpr uint32_t kHighSampleBytes = 200;
  constexpr uint32_t kLowSampleBytes = 100;
  const auto& tracks = presentation.periods.at(0)->switching_sets.at(0)->tracks;
  ASSERT_EQ(tracks.size(), 2U);
  const std::string high_id = tracks.at(0)->id.Value();
  const std::string low_id = tracks.at(1)->id.Value();

  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(presentation));
  config.manifest_url = std::move(manifest_url);
  config.load_policy = std::make_shared<SplitLoadWindow>();
  config.fetch.max_media_requests = 2;
  config.fetch.max_prefetch_requests = 2;
  config.fetch.max_media_requests_per_stream = 2;
  config.fetch.link_min_sample_bytes = 1;
  const auto transport = std::make_shared<ManualTransport>();
  AddSwitchMedia(*transport, "high", kHighSampleBytes);
  AddSwitchMedia(*transport, "low", kLowSampleBytes);
  config.transport = transport;
  const auto runner = config.runner;
  const auto estimator = StartOnTheFirstRendition(config);
  auto source = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(source.ok()) << source.status();
  auto sink = std::make_shared<RecordingSink>();
  sink->position = penumbra::MediaTime::Zero();
  sink->on_open = [&] {
    (*source)->RequestSamples(1, 1, kAutomaticSwitchSegments);
  };
  runner->PostTask([&] {
    (*source)->Open(sink);
    SlowTheLinkToTheDefaultEstimate(*estimator);
  });
  environment.RunUntilIdle();

  for (int attempt = 0; attempt < 2; ++attempt) {
    if (transport->NextUrl().ends_with(".m4s")) {
      break;
    }
    ASSERT_FALSE(transport->ReleaseNext().empty());
    environment.RunUntilIdle();
  }
  EXPECT_EQ((*source)->SelectedVideoTrackId(), high_id);
  const std::vector<std::string> initial_requests = {
      SwitchMediaUrl("high", 0), SwitchMediaUrl("high", 1),
      SwitchMediaUrl("high", 4), SwitchMediaUrl("high", 5)};
  ASSERT_EQ(transport->PendingUrls(), initial_requests);
  ASSERT_EQ(transport->ReleaseNext(), initial_requests.front());
  environment.RunUntilIdle();
  EXPECT_EQ((*source)->SelectedVideoTrackId(), low_id);
  auto remaining = transport->PendingUrls();
  std::erase_if(remaining,
                [](const std::string& url) { return !url.ends_with(".m4s"); });
  EXPECT_TRUE(std::ranges::all_of(remaining, [](const std::string& url) {
    return url.find("/low/") != std::string::npos;
  }));
  const std::vector<std::string> abandoned = {
      initial_requests.at(1), initial_requests.at(2), initial_requests.at(3)};

  for (size_t attempt = 0; attempt < kAutomaticSwitchSegments + 2; ++attempt) {
    if (transport->ReleaseNext().empty()) {
      break;
    }
    environment.RunUntilIdle();
  }
  runner->PostTask([&] { (*source)->Close(); });
  environment.RunUntilIdle();
  auto cancelled = transport->Cancelled();
  std::erase_if(cancelled,
                [](const std::string& url) { return !url.ends_with(".m4s"); });
  EXPECT_EQ(cancelled, abandoned);
  EXPECT_FALSE(sink->error.has_value());
  EXPECT_TRUE(sink->opened);
  EXPECT_TRUE(sink->ended);

  auto delivered = transport->Delivered();
  std::erase_if(delivered,
                [](const std::string& url) { return !url.ends_with(".m4s"); });
  std::ranges::sort(delivered);
  std::vector<std::string> expected;
  expected.reserve(kAutomaticSwitchSegments);
  for (size_t segment = 0; segment < kAutomaticSwitchSegments; ++segment) {
    expected.push_back(SwitchMediaUrl(segment < 1 ? "high" : "low", segment));
  }
  EXPECT_EQ(delivered, expected);

  ASSERT_EQ(sink->samples.size(), kAutomaticSwitchSegments);
  for (size_t segment = 0; segment < sink->samples.size(); ++segment) {
    SCOPED_TRACE(segment);
    const auto& sample = sink->samples.at(segment);
    const auto start =
        penumbra::MediaTime::FromSeconds(static_cast<int64_t>(segment) * 4);
    EXPECT_EQ(penumbra::ToMediaTime(sample.pts, penumbra::Rounding::kNearest),
              start);
    EXPECT_EQ(penumbra::ToMediaTime(sample.dts, penumbra::Rounding::kNearest),
              start);
    EXPECT_EQ(
        penumbra::ToTimeDelta(sample.duration, penumbra::Rounding::kNearest),
        penumbra::TimeDelta::FromSeconds(4));
    EXPECT_EQ(sample.data.size(),
              segment < 1 ? kHighSampleBytes : kLowSampleBytes);
  }
}

TEST(AdaptiveSourceTest, HlsFmp4AutomaticSwitchPreservesSampleTimeline) {
  const std::string url = absl::StrCat(kSwitchBaseUrl, "master.m3u8");
  manifest::HlsParserOptions options;
  options.base_uri = url;
  auto presentation = manifest::ParseHlsPlaylist(
      "#EXTM3U\n#EXT-X-VERSION:7\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=8000000,RESOLUTION=1280x720,"
      "CODECS=\"avc1.64001f\"\nhigh/index.m3u8\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=500000,RESOLUTION=640x360,"
      "CODECS=\"avc1.64001f\"\nlow/index.m3u8\n",
      options);
  ASSERT_TRUE(presentation.ok()) << presentation.status();
  ExpectAutomaticSwitchPreservesSampleTimeline(*std::move(presentation), url);
}

TEST(AdaptiveSourceTest, DashAutomaticSwitchPreservesSampleTimeline) {
  const std::string url = absl::StrCat(kSwitchBaseUrl, "manifest.mpd");
  auto presentation = manifest::ParseDashMpd(
      "<MPD xmlns='urn:mpeg:dash:schema:mpd:2011' type='static' "
      "mediaPresentationDuration='PT32S' minBufferTime='PT2S' "
      "profiles='urn:mpeg:dash:profile:isoff-live:2011'>"
      "<Period><AdaptationSet mimeType='video/mp4' segmentAlignment='true'>"
      "<SegmentTemplate timescale='1' duration='4' startNumber='0' "
      "initialization='$RepresentationID$/init.mp4' "
      "media='$RepresentationID$/$Number$.m4s'/>"
      "<Representation id='high' bandwidth='8000000' width='1280' "
      "height='720' codecs='avc1.64001f'/>"
      "<Representation id='low' bandwidth='500000' width='640' "
      "height='360' codecs='avc1.64001f'/>"
      "</AdaptationSet></Period></MPD>",
      url);
  ASSERT_TRUE(presentation.ok()) << presentation.status();
  ExpectAutomaticSwitchPreservesSampleTimeline(*std::move(presentation), url);
}

penumbra::MediaTime Ms(int64_t value) {
  return penumbra::MediaTime::FromMilliseconds(value);
}

class RestartFixture {
 public:
  RestartFixture() : transport(std::make_shared<ManualTransport>()) {}

  RestartFixture(const RestartFixture&) = delete;
  RestartFixture& operator=(const RestartFixture&) = delete;

  ~RestartFixture() {
    if (runner_ != nullptr) {
      runner_->PostTask([this] { source_.reset(); });
      environment_.RunUntilIdle();
    }
  }

  bool Open(manifest::Presentation presentation,
            const std::string& manifest_url,
            std::shared_ptr<penumbra::EvidenceRecorder> evidence = nullptr) {
    AdaptiveSourceConfig config = MakeConfig(environment_);
    config.evidence = std::move(evidence);
    config.presentation =
        std::make_shared<const manifest::Presentation>(std::move(presentation));
    config.manifest_url = manifest_url;
    config.transport = transport;
    config.fetch.max_concurrent_requests = max_concurrent_requests;
    config.buffer.forward_goal_ms = 60000;
    config.abr_policy = std::make_shared<ScriptedAbrPolicy>(sink.get());
    runner_ = config.runner;
    auto created = AdaptiveSource::Create(std::move(config));
    if (!created.ok()) {
      ADD_FAILURE() << created.status();
      return false;
    }
    source_ = *std::move(created);
    Post([this] { source_->Open(sink); });
    return true;
  }

  void Post(std::function<void()> task) {
    runner_->PostTask(std::move(task));
    environment_.RunUntilIdle();
  }

  bool ReleaseUntilOpened() {
    for (int guard = 0; guard < 16 && !sink->opened; ++guard) {
      if (transport->ReleaseNext().empty()) {
        break;
      }
      environment_.RunUntilIdle();
    }
    return sink->opened;
  }

  void Request(uint32_t track_id, size_t count,
               penumbra::SeekTicket ticket = 1) {
    Post([&] { source_->RequestSamples(ticket, track_id, count); });
  }

  bool ReleaseUntil(const std::function<bool()>& done, int limit = 32) {
    for (int guard = 0; guard < limit && !done(); ++guard) {
      if (transport->ReleaseNext().empty()) {
        break;
      }
      environment_.RunUntilIdle();
    }
    return done();
  }

  void ReleaseAll() {
    ReleaseUntil([] { return false; }, 64);
  }

  void ReleaseAllWithout(std::string_view held) {
    for (int guard = 0;
         guard < 64 && !transport->ReleaseNextWithout(held).empty(); ++guard) {
      environment_.RunUntilIdle();
    }
  }

  bool SelectVideo(const std::string& id) {
    bool selected = false;
    Post([&] { selected = source_->SelectVideoTrack(id); });
    return selected;
  }

  bool SelectAudio(const std::string& id) {
    bool selected = false;
    Post([&] { selected = source_->SelectAudioTrack(id); });
    return selected;
  }

  bool Restart(uint32_t track_id, int64_t earliest_ms, int64_t latest_ms,
               penumbra::SeekTicket ticket = 1) {
    bool restarted = false;
    Post([&] {
      restarted = source_->RestartTrack(
          ticket, track_id,
          {.earliest = Ms(earliest_ms), .latest = Ms(latest_ms)});
    });
    return restarted;
  }

  void Seek(penumbra::SeekTicket ticket, int64_t position_ms) {
    Post([&] { source_->Seek(ticket, Ms(position_ms)); });
  }

  std::vector<penumbra::EncodedSample> Take(uint32_t track_id) const {
    std::vector<penumbra::EncodedSample> taken;
    std::vector<penumbra::EncodedSample> kept;
    std::vector<uint32_t> kept_tracks;
    for (size_t index = 0; index < sink->samples.size(); ++index) {
      if (sink->sample_track_ids.at(index) == track_id) {
        taken.push_back(std::move(sink->samples.at(index)));
      } else {
        kept.push_back(std::move(sink->samples.at(index)));
        kept_tracks.push_back(sink->sample_track_ids.at(index));
      }
    }
    sink->samples = std::move(kept);
    sink->sample_track_ids = std::move(kept_tracks);
    return taken;
  }

  [[nodiscard]] std::vector<std::string> DeliveredSince(size_t first) const {
    const std::vector<std::string>& all = transport->Delivered();
    return {all.begin() + static_cast<std::ptrdiff_t>(first), all.end()};
  }

  [[nodiscard]] std::vector<std::string> DeliveredMatching(
      std::string_view part) const {
    std::vector<std::string> urls;
    for (const std::string& url : transport->Delivered()) {
      if (url.find(part) != std::string::npos) {
        urls.push_back(url);
      }
    }
    return urls;
  }

  [[nodiscard]] AdaptiveSource* Source() { return source_.get(); }

  int max_concurrent_requests = 1;
  std::shared_ptr<ManualTransport> transport;
  std::shared_ptr<RecordingSink> sink = std::make_shared<RecordingSink>();

 private:
  base::TestTaskEnvironment environment_;
  std::shared_ptr<base::SequencedTaskRunner> runner_;
  std::unique_ptr<AdaptiveSource> source_;
};

void OpenMuxedAudioFixture(RestartFixture& fixture) {
  const std::string url = "https://cdn.example/master.m3u8";
  manifest::HlsParserOptions options;
  options.base_uri = url;
  auto presentation = manifest::ParseHlsPlaylist(
      "#EXTM3U\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"audio\",NAME=\"Muxed\",DEFAULT=YES,"
      "AUTOSELECT=YES\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"audio\",NAME=\"Other\",URI=\"other."
      "m3u8\"\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=400000,CODECS=\"avc1.64001f,mp4a.40.2\","
      "AUDIO=\"audio\"\n"
      "video.m3u8\n",
      options);
  ASSERT_TRUE(presentation.ok()) << presentation.status();
  const std::string header =
      "#EXTM3U\n#EXT-X-TARGETDURATION:2\n#EXT-X-PLAYLIST-TYPE:VOD\n";
  fixture.transport->Add(
      "https://cdn.example/video.m3u8",
      ToBytes(header + "#EXTINF:2,\nclip.ts\n#EXT-X-ENDLIST\n"));
  fixture.transport->Add(
      "https://cdn.example/other.m3u8",
      ToBytes(header + "#EXTINF:0.64,\nclip.aac\n#EXT-X-ENDLIST\n"));
  fixture.transport->Add("https://cdn.example/clip.ts",
                         ReadFixture("h264_aac.ts"));
  constexpr uint64_t kMuxedAudioStartTicks = 131280;
  constexpr uint64_t kHalfFrameTicks = 960;
  auto packed = PackedTimestampTag(kMuxedAudioStartTicks + kHalfFrameTicks);
  Append(packed, ReadFixture("hls_packed_audio_0.aac"));
  fixture.transport->Add("https://cdn.example/clip.aac", std::move(packed));
  ASSERT_TRUE(fixture.Open(std::move(*presentation), url));
  ASSERT_TRUE(fixture.ReleaseUntilOpened());
}

TEST(AdaptiveSourceRestartTest,
     SwitchesBetweenMuxedAndPackedAudioWhileVideoContinues) {
  RestartFixture fixture;
  ASSERT_NO_FATAL_FAILURE(OpenMuxedAudioFixture(fixture));
  const auto& tracks = fixture.sink->description.audio_tracks;
  ASSERT_EQ(tracks.size(), 2U);
  const auto muxed =
      std::ranges::find(tracks, "Muxed", &umbra::player::AudioTrack::label);
  const auto other =
      std::ranges::find(tracks, "Other", &umbra::player::AudioTrack::label);
  ASSERT_NE(muxed, tracks.end());
  ASSERT_NE(other, tracks.end());
  EXPECT_TRUE(muxed->enabled);
  EXPECT_FALSE(other->enabled);
  fixture.Request(1, 1);
  const auto first_video = fixture.Take(1);
  ASSERT_EQ(first_video.size(), 1U);
  fixture.Request(2, 30);
  const auto original = fixture.Take(2);
  ASSERT_EQ(original.size(), 30U);
  EXPECT_TRUE(fixture.DeliveredMatching(".aac").empty());
  ASSERT_TRUE(fixture.SelectAudio(other->id));
  ASSERT_TRUE(fixture.Restart(2, 100, 500));
  fixture.Request(2, 29);
  fixture.ReleaseAll();
  const auto external = fixture.Take(2);
  ASSERT_EQ(external.size(), 29U);
  ASSERT_NE(external.front().config_change, nullptr);
  EXPECT_EQ(fixture.DeliveredMatching("clip.aac").size(), 1U);
  ASSERT_TRUE(fixture.SelectAudio(muxed->id));
  fixture.Request(2, 2);
  const auto join = fixture.Take(2);
  ASSERT_EQ(join.size(), 2U);
  const auto last_external =
      penumbra::ToMediaTime(join.front().pts, penumbra::Rounding::kNearest);
  const auto duration = penumbra::ToTimeDelta(join.front().duration,
                                              penumbra::Rounding::kNearest);
  const auto first_muxed =
      penumbra::ToMediaTime(join.back().pts, penumbra::Rounding::kNearest);
  ASSERT_TRUE(last_external.has_value());
  ASSERT_TRUE(duration.has_value());
  ASSERT_TRUE(first_muxed.has_value());
  const auto frontier = *last_external + *duration;
  EXPECT_GT(*first_muxed, frontier);
  EXPECT_LT(*first_muxed - frontier, *duration);
  EXPECT_FALSE(fixture.Restart(2, 200, 200));
  ASSERT_TRUE(fixture.Restart(2, 200, 500));
  fixture.Request(2, 1);
  const auto returned = fixture.Take(2);
  ASSERT_EQ(returned.size(), 1U);
  const auto& sample = returned.front();
  EXPECT_GE(penumbra::ToMediaTime(sample.pts, penumbra::Rounding::kNearest),
            Ms(200));
  ASSERT_NE(sample.config_change, nullptr);
  const auto same =
      std::ranges::find(original, sample.pts, &penumbra::EncodedSample::pts);
  ASSERT_NE(same, original.end());
  EXPECT_TRUE(std::ranges::equal(sample.data.span(), same->data.span()));
  EXPECT_FALSE(
      std::ranges::equal(sample.data.span(), external.front().data.span()));
  fixture.Request(1, 1);
  const auto next_video = fixture.Take(1);
  ASSERT_EQ(next_video.size(), 1U);
  EXPECT_EQ(next_video.front().dts.value,
            first_video.front().dts.value + first_video.front().duration.value);
  EXPECT_EQ(fixture.DeliveredMatching("clip.ts").size(), 1U);
  EXPECT_FALSE(fixture.sink->error.has_value());
}

TEST(AdaptiveSourceRestartTest, RetainsMuxedAudioAfterSwitchingToAMixedGroup) {
  const std::string url = "https://cdn.example/master.m3u8";
  manifest::HlsParserOptions options;
  options.base_uri = url;
  auto presentation = manifest::ParseHlsPlaylist(
      "#EXTM3U\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"low\",NAME=\"Muxed\",DEFAULT=YES\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"high\",NAME=\"Muxed\",DEFAULT=YES\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"high\",NAME=\"Other\",URI=\"other."
      "m3u8\"\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=400000,CODECS=\"avc1.64001f,mp4a.40.2\","
      "AUDIO=\"low\"\nlow.m3u8\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=2500000,CODECS=\"avc1.64001f,mp4a.40.2\","
      "AUDIO=\"high\"\nhigh.m3u8\n",
      options);
  ASSERT_TRUE(presentation.ok()) << presentation.status();
  RestartFixture fixture;
  const auto playlist = ToBytes(
      "#EXTM3U\n#EXT-X-TARGETDURATION:2\n#EXTINF:2,\nclip.ts\n"
      "#EXTINF:2,\nclip.ts\n#EXT-X-ENDLIST\n");
  fixture.transport->Add("https://cdn.example/low.m3u8", playlist);
  fixture.transport->Add("https://cdn.example/high.m3u8", playlist);
  fixture.transport->Add("https://cdn.example/clip.ts",
                         ReadFixture("h264_aac.ts"));
  ASSERT_TRUE(fixture.Open(std::move(*presentation), url));
  ASSERT_TRUE(fixture.ReleaseUntilOpened());
  fixture.Request(1, 1);
  ASSERT_EQ(fixture.Take(1).size(), 1U);
  const auto& variants = fixture.sink->description.video_tracks;
  const auto high = std::ranges::find(variants, 2'500'000,
                                      &umbra::player::VideoTrack::bitrate_bps);
  ASSERT_NE(high, variants.end());
  ASSERT_TRUE(fixture.SelectVideo(high->id));
  fixture.ReleaseAll();
  EXPECT_FALSE(fixture.sink->error.has_value());
  EXPECT_TRUE(fixture.Restart(2, 2000, 2400));
}

TEST(AdaptiveSourceRestartTest, AudioOnlyVariantRoutesOneEmbeddedStream) {
  const std::string url = "https://cdn.example/master.m3u8";
  manifest::HlsParserOptions options;
  options.base_uri = url;
  auto presentation = manifest::ParseHlsPlaylist(
      "#EXTM3U\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"g\",NAME=\"English\",LANGUAGE="
      "\"en\"\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"g\",NAME=\"French\",LANGUAGE=\"fr\"\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=128000,CODECS=\"mp4a.40.2\",AUDIO=\"g\"\n"
      "audio.m3u8\n",
      options);
  ASSERT_TRUE(presentation.ok()) << presentation.status();
  demux::test::TsWriter writer;
  auto segment = demux::test::Flatten(writer.Pat({{1, 0x100}}));
  Append(segment,
         demux::test::Flatten(writer.Pmt(
             0x100, 1, 0x101, {{0x0F, 0x101, {}}, {0x0F, 0x102, {}}})));
  demux::test::PesOptions pes;
  pes.pts = 90000;
  pes.stream_id = 0xC0;
  pes.bounded = true;
  const auto first_stream = demux::test::AdtsFrames(3, 32);
  Append(segment, demux::test::Flatten(writer.Pes(0x101, first_stream, pes)));
  Append(segment, demux::test::Flatten(
                      writer.Pes(0x102, demux::test::AdtsFrames(3, 64), pes)));

  RestartFixture fixture;
  fixture.transport->Add("https://cdn.example/audio.m3u8",
                         ToBytes("#EXTM3U\n#EXT-X-TARGETDURATION:1\n#EXTINF:1,"
                                 "\naudio.ts\n#EXT-X-ENDLIST\n"));
  fixture.transport->Add("https://cdn.example/audio.ts", std::move(segment));
  ASSERT_TRUE(fixture.Open(std::move(*presentation), url));
  ASSERT_TRUE(fixture.ReleaseUntilOpened());
  ASSERT_EQ(fixture.sink->description.audio_tracks.size(), 1U);
  EXPECT_EQ(fixture.sink->description.audio_tracks.front().id,
            manifest::HlsEmbeddedAudioTrackId("g").Value());
  fixture.Request(2, std::numeric_limits<size_t>::max());
  fixture.ReleaseAll();
  const auto samples = fixture.Take(2);
  ASSERT_EQ(samples.size(), 3U);
  std::vector<uint8_t> delivered;
  for (const auto& sample : samples) {
    const auto bytes = sample.data.span();
    delivered.insert(delivered.end(), bytes.begin(), bytes.end());
  }
  EXPECT_EQ(delivered, first_stream);
}

TEST(AdaptiveSourceRestartTest,
     DeclaredMuxedAudioOnlyVariantKeepsAudioAcrossSeek) {
  const std::string url = "https://cdn.example/master.m3u8";
  manifest::HlsParserOptions options;
  options.base_uri = url;
  auto presentation = manifest::ParseHlsPlaylist(
      "#EXTM3U\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"audio\",NAME=\"Muxed\",DEFAULT=YES,"
      "AUTOSELECT=YES\n"
      "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"audio\",NAME=\"Other\",URI=\"other."
      "m3u8\"\n"
      "#EXT-X-STREAM-INF:BANDWIDTH=64000,CODECS=\"mp4a.40.2\",AUDIO=\"audio\"\n"
      "primary.m3u8\n",
      options);
  ASSERT_TRUE(presentation.ok()) << presentation.status();
  RestartFixture fixture;
  fixture.transport->Add("https://cdn.example/primary.m3u8",
                         ToBytes("#EXTM3U\n#EXT-X-TARGETDURATION:1\n#EXTINF:1,"
                                 "\ninband.aac\n#EXT-X-ENDLIST\n"));
  fixture.transport->Add("https://cdn.example/inband.aac",
                         PackedAdtsSegment(0, 6));
  ASSERT_TRUE(fixture.Open(std::move(*presentation), url));
  ASSERT_TRUE(fixture.ReleaseUntilOpened());
  ASSERT_EQ(fixture.sink->description.streams.size(), 1U);
  EXPECT_EQ(fixture.sink->description.streams.front().info.track_id, 2U);
  ASSERT_EQ(fixture.sink->description.audio_tracks.size(), 2U);
  EXPECT_TRUE(fixture.sink->description.audio_tracks.front().enabled);
  fixture.Request(2, 1);
  const auto first = fixture.Take(2);
  ASSERT_EQ(first.size(), 1U);
  fixture.Seek(2, 0);
  fixture.ReleaseAll();
  fixture.Request(2, std::numeric_limits<size_t>::max(), 2);
  const auto replay = fixture.Take(2);
  ASSERT_EQ(replay.size(), 6U);
  EXPECT_EQ(replay.front().pts, first.front().pts);
  EXPECT_EQ(std::ranges::count(fixture.sink->ended_tracks, 2U), 1);
  EXPECT_TRUE(fixture.DeliveredMatching("other.m3u8").empty());
}

TEST(AdaptiveSourceRestartTest,
     ReturningToMuxedFulfilsPendingGrantAfterVideoEnds) {
  RestartFixture fixture;
  ASSERT_NO_FATAL_FAILURE(OpenMuxedAudioFixture(fixture));
  const auto& tracks = fixture.sink->description.audio_tracks;
  ASSERT_EQ(tracks.size(), 2U);
  const auto muxed =
      std::ranges::find(tracks, "Muxed", &umbra::player::AudioTrack::label);
  const auto other =
      std::ranges::find(tracks, "Other", &umbra::player::AudioTrack::label);
  ASSERT_NE(muxed, tracks.end());
  ASSERT_NE(other, tracks.end());
  fixture.Request(1, std::numeric_limits<size_t>::max());
  ASSERT_EQ(std::ranges::count(fixture.sink->ended_tracks, 1U), 1);
  fixture.Request(2, 8);
  ASSERT_EQ(fixture.Take(2).size(), 8U);
  ASSERT_TRUE(fixture.SelectAudio(other->id));
  ASSERT_TRUE(fixture.Restart(2, 100, 500));
  fixture.Request(2, std::numeric_limits<size_t>::max());
  ASSERT_TRUE(fixture.Take(2).empty());
  ASSERT_TRUE(fixture.SelectAudio(muxed->id));
  EXPECT_FALSE(fixture.Take(2).empty());
  EXPECT_EQ(std::ranges::count(fixture.sink->ended_tracks, 2U), 1);
  EXPECT_TRUE(fixture.DeliveredMatching("clip.aac").empty());
  EXPECT_EQ(fixture.DeliveredMatching("clip.ts").size(), 1U);
}

std::optional<manifest::Presentation> ParseSwitchPresentation(
    manifest::Protocol protocol, const std::vector<std::string>& ids,
    const std::string& manifest_url) {
  const bool hls = protocol == manifest::Protocol::kHls;
  auto parsed =
      hls ? manifest::ParseHlsPlaylist(ForcedSwitchHlsMultivariant(ids),
                                       {.base_uri = manifest_url,
                                        .query_parameters = {},
                                        .imported_variables = {},
                                        .strict = true,
                                        .warning_sink = {}})
          : manifest::ParseDashMpd(ForcedSwitchManifest(ids, kSwitchSegments),
                                   manifest_url);
  if (!parsed.ok()) {
    ADD_FAILURE() << parsed.status();
    return std::nullopt;
  }
  if (hls) {
    parsed->type = manifest::PresentationType::kStatic;
  }
  return *std::move(parsed);
}

std::vector<std::string> VideoTrackIds(
    const manifest::Presentation& presentation) {
  std::vector<std::string> ids;
  for (const auto& set : presentation.periods.front()->switching_sets) {
    if (set->type != penumbra::StreamType::kVideo) {
      continue;
    }
    for (const auto& track : set->tracks) {
      ids.push_back(track->id.Value());
    }
  }
  return ids;
}

void ExpectRestartedVideo(const std::vector<penumbra::EncodedSample>& samples,
                          const SwitchRendition& rendition,
                          size_t first_index) {
  ASSERT_FALSE(samples.empty());
  for (size_t index = 0; index < samples.size(); ++index) {
    SCOPED_TRACE(index);
    const penumbra::EncodedSample& sample = samples.at(index);
    const GoldenPacket& expected = rendition.golden.at(first_index + index);
    const auto pts =
        penumbra::ToMediaTime(sample.pts, penumbra::Rounding::kNearest);
    ASSERT_TRUE(pts.has_value());
    EXPECT_EQ(pts->InMicroseconds(),
              (expected.pts - rendition.golden.front().pts) * 1'000'000 /
                  rendition.timescale);
    EXPECT_EQ(sample.data.size(), expected.size);
    EXPECT_EQ(sample.key_frame, expected.key);
    EXPECT_EQ(sample.track_id, 1U);
    EXPECT_EQ(sample.config_change, samples.front().config_change);
  }
  ASSERT_NE(samples.front().config_change, nullptr);
  const auto* video =
      std::get_if<penumbra::VideoInfo>(&samples.front().config_change->format);
  ASSERT_NE(video, nullptr);
  EXPECT_EQ(video->display_width, rendition.width);
  EXPECT_EQ(video->display_height, rendition.height);
  EXPECT_EQ(samples.front().config_change->track_id, 1U);
  EXPECT_TRUE(samples.front().key_frame);
}

void ExpectVideoRestart(manifest::Protocol protocol,
                        SwitchContainer container) {
  RestartFixture fixture;
  const std::vector<SwitchRendition> renditions =
      LoadSwitchRenditions(*fixture.transport, container);
  ASSERT_EQ(renditions.size(), 2U);
  const bool hls = protocol == manifest::Protocol::kHls;
  const std::string manifest_url = hls ? "https://cdn.example/master.m3u8"
                                       : "https://cdn.example/manifest.mpd";
  auto presentation = ParseSwitchPresentation(
      protocol, {renditions[0].id, renditions[1].id}, manifest_url);
  ASSERT_TRUE(presentation.has_value());
  const std::string high_id = hls ? VideoTrackIds(*presentation).at(1)
                                  : manifest::DashTrackId("v", "high").Value();
  ASSERT_TRUE(fixture.Open(*std::move(presentation), manifest_url));
  ASSERT_TRUE(fixture.ReleaseUntilOpened());

  fixture.Request(1, kSwitchFramesPerSegment);
  ASSERT_TRUE(fixture.ReleaseUntil(
      [&] { return fixture.sink->samples.size() == kSwitchFramesPerSegment; }));
  EXPECT_NE(fixture.sink->samples.back().config_change, nullptr);
  ASSERT_FALSE(fixture.transport->NextUrl().empty());
  const std::string in_flight = fixture.transport->NextUrl();
  fixture.sink->samples.clear();
  fixture.sink->sample_track_ids.clear();
  const size_t delivered_before = fixture.transport->Delivered().size();

  ASSERT_TRUE(fixture.SelectVideo(high_id));
  ASSERT_TRUE(fixture.Restart(1, 3000, 7000));
  fixture.Request(1, 4 * kSwitchFramesPerSegment);
  fixture.ReleaseAll();

  EXPECT_EQ(fixture.transport->Cancelled(),
            (std::vector<std::string>{in_flight}));
  const std::string suffix(SwitchSegmentSuffix(container));
  std::vector<std::string> expected_urls;
  if (hls) {
    expected_urls.emplace_back("https://cdn.example/high/index.m3u8");
  }
  if (container == SwitchContainer::kFmp4) {
    expected_urls.emplace_back("https://cdn.example/high/init.mp4");
  }
  expected_urls.push_back("https://cdn.example/high/2" + suffix);
  expected_urls.push_back("https://cdn.example/high/3" + suffix);
  EXPECT_EQ(fixture.DeliveredSince(delivered_before), expected_urls);

  const std::vector<penumbra::EncodedSample> samples = fixture.Take(1);
  ASSERT_EQ(samples.size(), 2 * kSwitchFramesPerSegment);
  ExpectRestartedVideo(samples, renditions[1], 2 * kSwitchFramesPerSegment);
  EXPECT_EQ(fixture.sink->ended_tracks, (std::vector<uint32_t>{1}));
  EXPECT_FALSE(fixture.sink->error.has_value());
}

TEST(AdaptiveSourceRestartTest,
     ADashVideoRestartPlaysTheNewRenditionFromTheNextSegment) {
  ExpectVideoRestart(manifest::Protocol::kDash, SwitchContainer::kFmp4);
}

class ReentrantDeliveryTest : public ::testing::Test {
 protected:
  void SetUp() override {
    renditions = LoadSwitchRenditions(*fixture.transport);
    ASSERT_EQ(renditions.size(), 2U);
    const std::string manifest_url = "https://cdn.example/manifest.mpd";
    auto presentation = ParseSwitchPresentation(manifest::Protocol::kDash,
                                                {"low", "high"}, manifest_url);
    ASSERT_TRUE(presentation.has_value());
    ASSERT_TRUE(fixture.Open(*std::move(presentation), manifest_url, evidence));
    ASSERT_TRUE(fixture.ReleaseUntilOpened());
    ASSERT_TRUE(fixture.ReleaseUntil(
        [this] { return !fixture.DeliveredMatching("/low/0.m4s").empty(); }));
    ASSERT_TRUE(fixture.sink->samples.empty());
  }

  RestartFixture fixture;
  std::vector<SwitchRendition> renditions;
  std::shared_ptr<EvidenceCollector> evidence =
      std::make_shared<EvidenceCollector>();
};

TEST_F(ReentrantDeliveryTest, NestedGrantDeliversSamplesInStreamOrder) {
  fixture.sink->on_first_delivery = [this] {
    fixture.Source()->RequestSamples(1, 1, 1);
  };
  fixture.Request(1, 1);
  const auto samples = fixture.Take(1);
  ASSERT_EQ(samples.size(), 2U);
  ExpectRestartedVideo(samples, renditions.front(), 0);
  const auto records = evidence->Renditions();
  ASSERT_EQ(records.size(), 1U);
  EXPECT_EQ(records.front().count, 0);
  EXPECT_EQ(records.front().media_time_us, SamplePtsUs(samples.front()));
}

TEST_F(ReentrantDeliveryTest, SameTicketRestartDiscardsTheInterruptedBatch) {
  fixture.sink->on_first_delivery = [this] {
    ASSERT_TRUE(fixture.Source()->SelectVideoTrack(
        manifest::DashTrackId("v", "high").Value()));
    ASSERT_TRUE(fixture.Source()->RestartTrack(
        1, 1, {.earliest = Ms(3000), .latest = Ms(7000)}));
    fixture.Source()->RequestSamples(1, 1, kSwitchFramesPerSegment);
  };
  fixture.Request(1, kSwitchFramesPerSegment);
  EXPECT_TRUE(fixture.sink->samples.empty());
  EXPECT_TRUE(evidence->Renditions().empty());
  fixture.ReleaseAll();
  const auto samples = fixture.Take(1);
  ASSERT_EQ(samples.size(), kSwitchFramesPerSegment);
  ExpectRestartedVideo(samples, renditions.back(), 2 * kSwitchFramesPerSegment);
  const auto records = evidence->Renditions();
  ASSERT_EQ(records.size(), 1U);
  EXPECT_EQ(records.front().ticket, 1U);
  EXPECT_EQ(records.front().count, 1);
  EXPECT_EQ(records.front().media_time_us, SamplePtsUs(samples.front()));
}

TEST(AdaptiveSourceRestartTest,
     AnHlsFmp4VideoRestartPlaysTheNewRenditionFromTheNextSegment) {
  ExpectVideoRestart(manifest::Protocol::kHls, SwitchContainer::kFmp4);
}

TEST(AdaptiveSourceRestartTest,
     AnHlsTransportStreamVideoRestartPlaysTheNewRenditionFromTheNextSegment) {
  ExpectVideoRestart(manifest::Protocol::kHls, SwitchContainer::kTs);
}

TEST(AdaptiveSourceRestartTest,
     VideoNeverRestartsPastTheSegmentHoldingTheLatestTime) {
  RestartFixture fixture;
  const std::vector<SwitchRendition> renditions =
      LoadSwitchRenditions(*fixture.transport);
  ASSERT_EQ(renditions.size(), 2U);
  const std::string manifest_url = "https://cdn.example/manifest.mpd";
  auto presentation = ParseSwitchPresentation(
      manifest::Protocol::kDash, {renditions[0].id, renditions[1].id},
      manifest_url);
  ASSERT_TRUE(presentation.has_value());
  ASSERT_TRUE(fixture.Open(*std::move(presentation), manifest_url));
  ASSERT_TRUE(fixture.ReleaseUntilOpened());
  fixture.Request(1, kSwitchFramesPerSegment);
  ASSERT_TRUE(fixture.ReleaseUntil(
      [&] { return fixture.sink->samples.size() == kSwitchFramesPerSegment; }));
  fixture.sink->samples.clear();
  fixture.sink->sample_track_ids.clear();

  ASSERT_TRUE(fixture.SelectVideo(manifest::DashTrackId("v", "high").Value()));
  ASSERT_TRUE(fixture.Restart(1, 2500, 3500));
  fixture.Request(1, 4 * kSwitchFramesPerSegment);
  fixture.ReleaseAll();
  const std::vector<penumbra::EncodedSample> samples = fixture.Take(1);
  ASSERT_EQ(samples.size(), 3 * kSwitchFramesPerSegment);
  ExpectRestartedVideo(samples, renditions[1], kSwitchFramesPerSegment);
}

TEST(AdaptiveSourceRestartTest,
     ARestartThatCannotStartBeforeTheEndOfThePresentationEndsTheTrack) {
  RestartFixture fixture;
  const std::vector<SwitchRendition> renditions =
      LoadSwitchRenditions(*fixture.transport);
  ASSERT_EQ(renditions.size(), 2U);
  const std::string manifest_url = "https://cdn.example/manifest.mpd";
  auto presentation = ParseSwitchPresentation(
      manifest::Protocol::kDash, {renditions[0].id, renditions[1].id},
      manifest_url);
  ASSERT_TRUE(presentation.has_value());
  ASSERT_TRUE(fixture.Open(*std::move(presentation), manifest_url));
  ASSERT_TRUE(fixture.ReleaseUntilOpened());
  fixture.Request(1, kSwitchFramesPerSegment);
  ASSERT_TRUE(fixture.ReleaseUntil(
      [&] { return fixture.sink->samples.size() == kSwitchFramesPerSegment; }));
  fixture.sink->samples.clear();
  fixture.sink->sample_track_ids.clear();

  ASSERT_TRUE(fixture.Restart(1, 8000, 8000));
  fixture.Request(1, 100);
  fixture.ReleaseAll();
  EXPECT_TRUE(fixture.sink->samples.empty());
  EXPECT_EQ(fixture.sink->ended_tracks, (std::vector<uint32_t>{1}));
}

AudioLanguage MakeAudioLanguage(std::string id) {
  const std::string fixture = "abr_audio_" + id + ".m4a";
  return {.id = std::move(id),
          .fixture = fixture,
          .golden = ReadGoldenPackets(fixture)};
}

struct AudioRestartFixture {
  AudioRestartFixture() : video(LoadSwitchRenditions(*fixture.transport)) {
    languages.emplace_back(MakeAudioLanguage("en"));
    languages.emplace_back(MakeAudioLanguage("es"));
    for (const AudioLanguage& language : languages) {
      const CmafRendition cmaf =
          SplitFragmentedMp4(ReadFixture(language.fixture));
      if (cmaf.segments.size() != kSwitchSegments) {
        languages.clear();
        return;
      }
      const std::string base = "https://cdn.example/a-" + language.id;
      fixture.transport->Add(base + "/init.mp4", cmaf.init);
      for (size_t segment = 0; segment < kSwitchSegments; ++segment) {
        fixture.transport->Add(base + "/" + std::to_string(segment) + ".m4s",
                               cmaf.segments.at(segment));
      }
    }
  }

  [[nodiscard]] bool Ready() const {
    return video.size() == 2U && languages.size() == 2U;
  }

  bool Open() {
    constexpr auto kManifestUrl = "https://cdn.example/manifest.mpd";
    auto parsed = manifest::ParseDashMpd(AudioSwitchManifest(), kManifestUrl);
    if (!parsed.ok()) {
      ADD_FAILURE() << parsed.status();
      return false;
    }
    return fixture.Open(*std::move(parsed), kManifestUrl) &&
           fixture.ReleaseUntilOpened();
  }

  bool PlayFirstSegments() {
    fixture.Request(kVideoPipelineTrackId, kSwitchFramesPerSegment);
    fixture.Request(kAudioPipelineTrackId, kAudioFramesPerSegment);
    return fixture.ReleaseUntil([&] {
      return fixture.sink->samples.size() ==
             kSwitchFramesPerSegment + kAudioFramesPerSegment;
    });
  }

  void ForgetSamples() const {
    fixture.sink->samples.clear();
    fixture.sink->sample_track_ids.clear();
    fixture.sink->sample_tickets.clear();
  }

  void ExpectAudio(const std::vector<penumbra::EncodedSample>& samples,
                   size_t first_index, size_t language_index) const {
    const AudioLanguage& language = languages.at(language_index);
    ASSERT_FALSE(samples.empty());
    for (size_t index = 0; index < samples.size(); ++index) {
      SCOPED_TRACE(index);
      const penumbra::EncodedSample& sample = samples.at(index);
      const size_t frame = first_index + index;
      EXPECT_EQ(sample.pts,
                (penumbra::Timestamp{
                    .value = static_cast<int64_t>(frame) * kAudioFrameTicks,
                    .time_base = penumbra::Rational::Of(1, 48000)}));
      EXPECT_EQ(sample.data.size(), language.golden.at(frame).size);
      EXPECT_EQ(sample.config_change, samples.front().config_change);
    }
    EXPECT_EQ(samples.front().track_id, kAudioPipelineTrackId);
    ASSERT_NE(samples.front().config_change, nullptr);
    EXPECT_EQ(samples.front().config_change->track_id, kAudioPipelineTrackId);
    EXPECT_TRUE(samples.front().key_frame);
  }

  RestartFixture fixture;
  std::vector<SwitchRendition> video;
  std::vector<AudioLanguage> languages;
};

TEST(AdaptiveSourceRestartTest,
     AnAudioRestartStartsInTheSegmentHoldingTheEarliestTime) {
  AudioRestartFixture audio;
  ASSERT_TRUE(audio.Ready());
  ASSERT_TRUE(audio.Open());
  ASSERT_TRUE(audio.PlayFirstSegments());
  ASSERT_TRUE(audio.fixture.ReleaseUntil([&] {
    return audio.fixture.transport->NextUrl().ends_with("a-en/1.m4s");
  }));
  audio.ForgetSamples();

  ASSERT_TRUE(audio.fixture.SelectAudio("dash/a-es/a-es"));
  ASSERT_TRUE(audio.fixture.Restart(kAudioPipelineTrackId, 3000, 7000));
  audio.fixture.Request(kVideoPipelineTrackId, 3 * kSwitchFramesPerSegment);
  audio.fixture.Request(kAudioPipelineTrackId, 3 * kAudioFramesPerSegment);
  audio.fixture.ReleaseAll();

  EXPECT_EQ(audio.fixture.transport->Cancelled(),
            (std::vector<std::string>{"https://cdn.example/a-en/1.m4s"}));
  const std::vector<std::string> audio_urls =
      audio.fixture.DeliveredMatching("/a-");
  EXPECT_EQ(
      audio_urls,
      (std::vector<std::string>{
          "https://cdn.example/a-en/init.mp4", "https://cdn.example/a-en/0.m4s",
          "https://cdn.example/a-es/init.mp4", "https://cdn.example/a-es/1.m4s",
          "https://cdn.example/a-es/2.m4s", "https://cdn.example/a-es/3.m4s"}));
  const std::vector<penumbra::EncodedSample> samples =
      audio.fixture.Take(kAudioPipelineTrackId);
  ASSERT_EQ(samples.size(), 3 * kAudioFramesPerSegment);
  audio.ExpectAudio(samples, kAudioFramesPerSegment, 1);
  EXPECT_FALSE(audio.fixture.sink->error.has_value());
}

TEST(AdaptiveSourceRestartTest,
     TheOtherTrackKeepsItsRequestsSamplesAndConfiguration) {
  AudioRestartFixture audio;
  ASSERT_TRUE(audio.Ready());
  ASSERT_TRUE(audio.Open());
  ASSERT_TRUE(audio.PlayFirstSegments());
  ASSERT_TRUE(audio.fixture.ReleaseUntil([&] {
    return audio.fixture.transport->NextUrl().ends_with("a-en/1.m4s");
  }));
  audio.ForgetSamples();

  ASSERT_TRUE(audio.fixture.SelectAudio("dash/a-es/a-es"));
  ASSERT_TRUE(audio.fixture.Restart(kAudioPipelineTrackId, 3000, 7000));
  audio.fixture.Request(kVideoPipelineTrackId, 3 * kSwitchFramesPerSegment);
  audio.fixture.Request(kAudioPipelineTrackId, 3 * kAudioFramesPerSegment);
  audio.fixture.ReleaseAll();

  EXPECT_EQ(
      audio.fixture.DeliveredMatching("/low/"),
      (std::vector<std::string>{
          "https://cdn.example/low/init.mp4", "https://cdn.example/low/0.m4s",
          "https://cdn.example/low/1.m4s", "https://cdn.example/low/2.m4s",
          "https://cdn.example/low/3.m4s"}));
  const std::vector<penumbra::EncodedSample> samples =
      audio.fixture.Take(kVideoPipelineTrackId);
  ASSERT_EQ(samples.size(), 3 * kSwitchFramesPerSegment);
  for (size_t index = 0; index < samples.size(); ++index) {
    SCOPED_TRACE(index);
    const size_t frame = kSwitchFramesPerSegment + index;
    const GoldenPacket& expected = audio.video.front().golden.at(frame);
    EXPECT_EQ(
        samples.at(index).pts,
        (penumbra::Timestamp{.value = expected.pts,
                             .time_base = penumbra::Rational::Of(1, 12800)}));
    EXPECT_EQ(samples.at(index).data.size(), expected.size);
    EXPECT_NE(samples.at(index).config_change, nullptr);
  }
  EXPECT_EQ(audio.fixture.sink->ended_tracks.size(), 2U);
}

TEST(AdaptiveSourceRestartTest,
     ARestartWhoseBufferedEndPassesThePeriodEndReplacesTheRest) {
  AudioRestartFixture audio;
  ASSERT_TRUE(audio.Ready());
  ASSERT_TRUE(audio.Open());
  audio.fixture.Request(kVideoPipelineTrackId,
                        kSwitchSegments * kSwitchFramesPerSegment);
  audio.fixture.Request(kAudioPipelineTrackId,
                        kSwitchSegments * kAudioFramesPerSegment);
  audio.fixture.ReleaseAll();
  ASSERT_EQ(
      audio.fixture.sink->samples.size(),
      kSwitchSegments * (kSwitchFramesPerSegment + kAudioFramesPerSegment));
  audio.ForgetSamples();
  const size_t delivered = audio.fixture.transport->Delivered().size();

  ASSERT_TRUE(audio.fixture.SelectAudio("dash/a-es/a-es"));
  ASSERT_TRUE(audio.fixture.Restart(kAudioPipelineTrackId, 3000, 8021));
  audio.fixture.Request(kAudioPipelineTrackId, 3 * kAudioFramesPerSegment);
  audio.fixture.ReleaseAll();

  EXPECT_EQ(
      audio.fixture.DeliveredSince(delivered),
      (std::vector<std::string>{
          "https://cdn.example/a-es/init.mp4", "https://cdn.example/a-es/1.m4s",
          "https://cdn.example/a-es/2.m4s", "https://cdn.example/a-es/3.m4s"}));
  const std::vector<penumbra::EncodedSample> samples =
      audio.fixture.Take(kAudioPipelineTrackId);
  ASSERT_EQ(samples.size(), 3 * kAudioFramesPerSegment);
  audio.ExpectAudio(samples, kAudioFramesPerSegment, 1);
  EXPECT_FALSE(audio.fixture.sink->error.has_value());
}

TEST(AdaptiveSourceRestartTest, ARestartThatBeginsAfterThePeriodEndIsRefused) {
  AudioRestartFixture audio;
  ASSERT_TRUE(audio.Ready());
  ASSERT_TRUE(audio.Open());
  ASSERT_TRUE(audio.PlayFirstSegments());

  ASSERT_TRUE(audio.fixture.SelectAudio("dash/a-es/a-es"));
  EXPECT_FALSE(audio.fixture.Restart(kAudioPipelineTrackId, 8001, 8021));
}

TEST(AdaptiveSourceRestartTest, ALaterRestartSupersedesAnEarlierOne) {
  AudioRestartFixture audio;
  ASSERT_TRUE(audio.Ready());
  ASSERT_TRUE(audio.Open());
  ASSERT_TRUE(audio.PlayFirstSegments());
  audio.ForgetSamples();

  ASSERT_TRUE(audio.fixture.SelectAudio("dash/a-es/a-es"));
  ASSERT_TRUE(audio.fixture.Restart(kAudioPipelineTrackId, 5000, 7000));
  ASSERT_TRUE(audio.fixture.Restart(kAudioPipelineTrackId, 500, 3000));
  audio.fixture.Request(kAudioPipelineTrackId, 4 * kAudioFramesPerSegment);
  audio.fixture.ReleaseAll();

  const std::vector<std::string> urls =
      audio.fixture.DeliveredMatching("/a-es/");
  EXPECT_EQ(urls, (std::vector<std::string>{"https://cdn.example/a-es/init.mp4",
                                            "https://cdn.example/a-es/0.m4s",
                                            "https://cdn.example/a-es/1.m4s",
                                            "https://cdn.example/a-es/2.m4s",
                                            "https://cdn.example/a-es/3.m4s"}));
  const std::vector<penumbra::EncodedSample> samples =
      audio.fixture.Take(kAudioPipelineTrackId);
  ASSERT_EQ(samples.size(), 4 * kAudioFramesPerSegment);
  audio.ExpectAudio(samples, 0, 1);
}

TEST(AdaptiveSourceRestartTest, ASeekSupersedesARestart) {
  AudioRestartFixture audio;
  ASSERT_TRUE(audio.Ready());
  ASSERT_TRUE(audio.Open());
  ASSERT_TRUE(audio.PlayFirstSegments());
  audio.ForgetSamples();

  ASSERT_TRUE(audio.fixture.SelectAudio("dash/a-es/a-es"));
  ASSERT_TRUE(audio.fixture.Restart(kAudioPipelineTrackId, 5000, 7000));
  audio.fixture.Seek(2, 2500);
  audio.fixture.Request(kAudioPipelineTrackId, 4 * kAudioFramesPerSegment, 2);
  audio.fixture.ReleaseAll();

  const std::vector<penumbra::EncodedSample> samples =
      audio.fixture.Take(kAudioPipelineTrackId);
  ASSERT_FALSE(samples.empty());
  EXPECT_EQ(samples.front().pts.value / kAudioFrameTicks,
            static_cast<int64_t>(kAudioFramesPerSegment));
  EXPECT_NE(samples.front().config_change, nullptr);
  for (const penumbra::SeekTicket ticket : audio.fixture.sink->sample_tickets) {
    EXPECT_EQ(ticket, 2U);
  }
  EXPECT_FALSE(audio.fixture.sink->error.has_value());
}

TEST(AdaptiveSourceRestartTest, ARefusedRestartChangesNothing) {
  RestartFixture fixture;
  const std::vector<SwitchRendition> renditions =
      LoadSwitchRenditions(*fixture.transport);
  ASSERT_EQ(renditions.size(), 2U);
  const std::string manifest_url = "https://cdn.example/manifest.mpd";
  auto presentation = ParseSwitchPresentation(
      manifest::Protocol::kDash, {renditions[0].id, renditions[1].id},
      manifest_url);
  ASSERT_TRUE(presentation.has_value());
  ASSERT_TRUE(fixture.Open(*std::move(presentation), manifest_url));
  EXPECT_FALSE(fixture.Restart(1, 0, 1000));
  ASSERT_TRUE(fixture.ReleaseUntilOpened());
  EXPECT_FALSE(fixture.Restart(1, 0, 1000));
  fixture.Request(1, kSwitchFramesPerSegment);
  ASSERT_TRUE(fixture.ReleaseUntil(
      [&] { return fixture.sink->samples.size() == kSwitchFramesPerSegment; }));
  fixture.sink->samples.clear();
  fixture.sink->sample_track_ids.clear();

  EXPECT_FALSE(fixture.Restart(1, 3000, 7000, 9));
  EXPECT_FALSE(fixture.Restart(3, 3000, 7000));
  EXPECT_FALSE(fixture.Restart(2, 3000, 7000));
  EXPECT_FALSE(fixture.Restart(1, 7000, 3000));
  EXPECT_FALSE(fixture.Restart(1, 8500, 9000));
  EXPECT_FALSE(fixture.Restart(1, -1000, 3000));
  bool unknown = true;
  fixture.Post([&] {
    unknown = fixture.Source()->RestartTrack(
        1, 1, {.earliest = penumbra::MediaTime::Unknown(), .latest = Ms(1000)});
  });
  EXPECT_FALSE(unknown);
  bool infinite = true;
  fixture.Post([&] {
    infinite = fixture.Source()->RestartTrack(
        1, 1,
        {.earliest = Ms(1000), .latest = penumbra::MediaTime::Infinite()});
  });
  EXPECT_FALSE(infinite);

  fixture.Request(1, 3 * kSwitchFramesPerSegment);
  fixture.ReleaseAll();
  EXPECT_TRUE(fixture.transport->Cancelled().empty());
  const std::vector<penumbra::EncodedSample> samples = fixture.Take(1);
  ASSERT_EQ(samples.size(), 3 * kSwitchFramesPerSegment);
  for (size_t index = 0; index < samples.size(); ++index) {
    EXPECT_EQ(samples.at(index).data.size(),
              renditions[0].golden.at(kSwitchFramesPerSegment + index).size);
    EXPECT_NE(samples.at(index).config_change, nullptr);
  }
  EXPECT_EQ(
      fixture.DeliveredMatching(".m4s"),
      (std::vector<std::string>{
          "https://cdn.example/low/0.m4s", "https://cdn.example/low/1.m4s",
          "https://cdn.example/low/2.m4s", "https://cdn.example/low/3.m4s"}));
  fixture.Post([&] { fixture.Source()->Close(); });
  EXPECT_FALSE(fixture.Restart(1, 3000, 7000));
}

TEST(AdaptiveSourceRestartTest,
     ALiveRestartNeedsAWindowInsideTheAvailableRange) {
  const auto fixture = ReadFixture("fragmented_sidx.mp4");
  const std::array<uint8_t, 4> moof = {'m', 'o', 'o', 'f'};
  const auto box = std::ranges::search(fixture, moof).begin();
  ASSERT_NE(box, fixture.end());
  const auto media_begin = box - 4;
  auto parsed = manifest::ParseDashMpd(LivesimTestpicMpd());
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  base::TestTaskEnvironment environment;
  auto config = MakeConfig(environment);
  config.presentation =
      std::make_shared<const manifest::Presentation>(std::move(*parsed));
  auto transport = std::make_shared<LiveSimTransport>(
      LivesimTestpicMpd(), std::vector<uint8_t>(fixture.begin(), media_begin),
      std::vector<uint8_t>(media_begin, fixture.end()), 2);
  transport->true_now = absl::FromUnixSeconds(1'700'000'001);
  config.wall_clock = [&transport] { return transport->true_now; };
  config.dash_start_delay_ms = 4000;
  config.transport = transport;
  const auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&] { source->Open(sink); });
  const auto advance = [&](int steps) {
    for (int step = 0; step < steps; ++step) {
      for (int pump = 0; pump < 4; ++pump) {
        transport->inner.Pump();
        environment.RunUntilIdle();
      }
      transport->true_now += absl::Seconds(2);
      environment.FastForwardBy(absl::Seconds(2));
    }
  };
  advance(8);
  ASSERT_TRUE(sink->opened);
  runner->PostTask([&] { source->RequestSamples(1, 1, 1); });
  environment.RunUntilIdle();

  const int64_t now_seconds = absl::ToUnixSeconds(transport->true_now);
  const int64_t earliest = ((now_seconds - 20) / 2) * 2;
  bool before_window = true;
  bool after_window = true;
  bool inside_window = false;
  runner->PostTask([&] {
    before_window = source->RestartTrack(
        1, 1,
        {.earliest = penumbra::MediaTime::FromSeconds(earliest - 3600),
         .latest = penumbra::MediaTime::FromSeconds(earliest - 3598)});
    after_window = source->RestartTrack(
        1, 1,
        {.earliest = penumbra::MediaTime::FromSeconds(earliest),
         .latest = penumbra::MediaTime::FromSeconds(now_seconds + 3600)});
  });
  environment.RunUntilIdle();
  EXPECT_FALSE(before_window);
  EXPECT_FALSE(after_window);

  const size_t requests_before = transport->media_numbers.size();
  runner->PostTask([&] {
    inside_window = source->RestartTrack(
        1, 1,
        {.earliest = penumbra::MediaTime::FromSeconds(earliest),
         .latest = penumbra::MediaTime::FromSeconds(earliest + 2)});
  });
  environment.RunUntilIdle();
  EXPECT_TRUE(inside_window);
  advance(2);
  ASSERT_GT(transport->media_numbers.size(), requests_before);
  EXPECT_EQ(transport->media_numbers.at(requests_before), earliest / 2);
  EXPECT_EQ(transport->unavailable_requests, 0);
  EXPECT_FALSE(sink->error.has_value());
  runner->PostTask([&] { source->Close(); });
  environment.RunUntilIdle();
}

struct TimedSegment {
  int64_t start_ms;
  int64_t duration_ms;
  std::string uri;
};

penumbra::MediaTime Millis(int64_t value) {
  return penumbra::MediaTime::FromMicroseconds(value * 1000);
}

std::shared_ptr<const manifest::Track> MakeTimedTrack(
    const std::string& id, penumbra::StreamType type, int64_t origin_ms,
    const std::vector<TimedSegment>& segments) {
  manifest::Track track = type == penumbra::StreamType::kAudio
                              ? *MakeAudioTrack(id)
                              : *MakeVideoTrack("m4s", 1, id);
  track.timeline = {.media_origin = penumbra::MediaTime::Zero(),
                    .presentation_origin = Millis(origin_ms)};
  manifest::ExplicitSegmentIndexParameters parameters;
  int64_t sequence = 0;
  for (const TimedSegment& timed : segments) {
    manifest::Segment segment;
    segment.sequence_number = sequence++;
    segment.start = Millis(timed.start_ms);
    segment.duration = penumbra::TimeDelta::FromMilliseconds(timed.duration_ms);
    segment.uri = timed.uri;
    parameters.segments.push_back(std::move(segment));
  }
  auto index = manifest::ExplicitSegmentIndex::Create(std::move(parameters));
  EXPECT_TRUE(index.ok());
  track.segments = manifest::SegmentIndexProvider::Resolved(*index);
  return manifest::Freeze(std::move(track));
}

std::shared_ptr<const manifest::Period> MakeTimedPeriod(
    const std::string& id, int64_t start_ms, int64_t duration_ms,
    const std::vector<std::vector<std::shared_ptr<const manifest::Track>>>&
        sets) {
  manifest::Period period;
  period.id = manifest::PeriodId(id);
  period.start = Millis(start_ms);
  period.duration = penumbra::TimeDelta::FromMilliseconds(duration_ms);
  for (const auto& tracks : sets) {
    manifest::SwitchingSet set;
    const bool audio = tracks.front()->type() == penumbra::StreamType::kAudio;
    set.id = manifest::SwitchingSetId(audio ? "audio" : "video");
    set.type = tracks.front()->type();
    set.tracks = tracks;
    period.switching_sets.push_back(manifest::Freeze(std::move(set)));
  }
  return manifest::Freeze(std::move(period));
}

std::shared_ptr<const manifest::Presentation> MakeTimedPresentation(
    const manifest::Presentation& base,
    std::vector<std::shared_ptr<const manifest::Period>> periods, bool live) {
  manifest::Presentation presentation = base;
  presentation.periods = std::move(periods);
  const manifest::Period& last = *presentation.periods.back();
  if (live) {
    presentation.type = manifest::PresentationType::kDynamic;
    presentation.duration = penumbra::TimeDelta::Infinite();
    manifest::LiveInfo info;
    info.availability_start_time = absl::UnixEpoch();
    info.window_start = penumbra::MediaTime::Zero();
    info.window_end = last.End();
    info.suggested_presentation_delay = penumbra::TimeDelta::FromSeconds(0);
    presentation.live = info;
  } else {
    presentation.type = manifest::PresentationType::kStatic;
    presentation.duration = last.End() - penumbra::MediaTime::Zero();
    presentation.live.reset();
  }
  return std::make_shared<const manifest::Presentation>(
      std::move(presentation));
}

std::vector<int64_t> SamplePresentationMicroseconds(const RecordingSink& sink) {
  std::vector<int64_t> values;
  for (const penumbra::EncodedSample& sample : sink.samples) {
    const auto time =
        penumbra::ToMediaTime(sample.pts, penumbra::Rounding::kNearest);
    EXPECT_TRUE(time.has_value());
    values.push_back(time.has_value() ? time->InMicroseconds() : -1);
  }
  return values;
}

struct TimedHarness {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  std::shared_ptr<penumbra::test::FakeHttpTransport> transport =
      std::make_shared<penumbra::test::FakeHttpTransport>();
  std::shared_ptr<RecordingSink> sink = std::make_shared<RecordingSink>();
  std::unique_ptr<AdaptiveSource> source;
  std::shared_ptr<base::SequencedTaskRunner> runner = config.runner;

  void Start(std::shared_ptr<const manifest::Presentation> presentation,
             absl::Time now = absl::UnixEpoch() + absl::Seconds(3),
             int64_t start_delay_ms = 2500) {
    config.presentation = std::move(presentation);
    config.transport = transport;
    config.dash_start_delay_ms = start_delay_ms;
    config.wall_clock = [now] { return now; };
    EXPECT_TRUE(transport->SetScript(RepeatingFixtureScript()).ok());
    auto created = AdaptiveSource::Create(std::move(config));
    ASSERT_TRUE(created.ok()) << created.status();
    source = std::move(*created);
    runner->PostTask([this] { source->Open(sink); });
    environment.RunUntilIdle();
  }

  void Drain(int rounds) {
    DrainAndRequest(environment, *transport, runner, *source, *sink, rounds);
  }

  void Update(std::shared_ptr<const manifest::Presentation> presentation) {
    runner->PostTask([this, presentation = std::move(presentation)] {
      const absl::Status status = source->UpdatePresentation(presentation);
      EXPECT_TRUE(status.ok()) << status;
    });
    environment.RunUntilIdle();
  }

  [[nodiscard]] std::vector<std::string> Urls() const {
    return RequestedUrls(*transport);
  }

  [[nodiscard]] static std::ptrdiff_t IndexOf(
      const std::vector<std::string>& urls, const std::string& url) {
    const auto found = std::ranges::find(urls, url);
    return found == urls.end() ? -1 : found - urls.begin();
  }

  TimedHarness() = default;
  TimedHarness(const TimedHarness&) = delete;
  TimedHarness& operator=(const TimedHarness&) = delete;

  ~TimedHarness() {
    if (source != nullptr) {
      source->Close();
    }
  }
};

constexpr std::string_view kCdn = "https://cdn.example/";

std::string Cdn(std::string_view name) { return absl::StrCat(kCdn, name); }

TEST(AdaptiveSourceTest, OverhangingSegmentDoesNotSkipTheNextPeriodStart) {
  TimedHarness harness;
  const auto base = *harness.config.presentation;
  const auto first = MakeTimedTrack("video", penumbra::StreamType::kVideo, 0,
                                    {{0, 2000, Cdn("p0-0.m4s")}});
  const auto second = MakeTimedTrack("video", penumbra::StreamType::kVideo,
                                     1000, {{1000, 1000, Cdn("p1-0.m4s")}});
  harness.Start(
      MakeTimedPresentation(base,
                            {MakeTimedPeriod("p0", 0, 1000, {{first}}),
                             MakeTimedPeriod("p1", 1000, 1000, {{second}})},
                            false));
  harness.Drain(12);
  const std::vector<std::string> urls = harness.Urls();
  EXPECT_GE(TimedHarness::IndexOf(urls, Cdn("p1-0.m4s")), 0);
  EXPECT_TRUE(harness.sink->ended);
  EXPECT_FALSE(harness.sink->error.has_value());
  const std::vector<int64_t> times =
      SamplePresentationMicroseconds(*harness.sink);
  const std::set<int64_t> distinct(times.begin(), times.end());
  EXPECT_EQ(distinct.size(), times.size());
  EXPECT_EQ(std::ranges::count_if(times, [](int64_t t) { return t < 1000000; }),
            23);
  EXPECT_EQ(std::ranges::count_if(times, [](int64_t t) { return t > 1000000; }),
            50);
}

TEST(AdaptiveSourceTest, ExhaustedSuccessorPeriodsAreSkippedWithoutStalling) {
  TimedHarness harness;
  const auto base = *harness.config.presentation;
  const auto first = MakeTimedTrack("video", penumbra::StreamType::kVideo, 0,
                                    {{0, 1000, Cdn("p0-0.m4s")}});
  const auto empty = MakeTimedTrack("video", penumbra::StreamType::kVideo, 1000,
                                    {{0, 500, Cdn("p1-0.m4s")}});
  const auto last = MakeTimedTrack("video", penumbra::StreamType::kVideo, 2000,
                                   {{2000, 1000, Cdn("p2-0.m4s")}});
  const auto fetched_in_order =
      MakeTimedPresentation(base,
                            {MakeTimedPeriod("p0", 0, 1000, {{first}}),
                             MakeTimedPeriod("p1", 1000, 1000, {{empty}}),
                             MakeTimedPeriod("p2", 2000, 1000, {{last}})},
                            false);
  harness.Start(fetched_in_order);
  harness.Drain(16);
  const std::vector<std::string> urls = harness.Urls();
  EXPECT_GE(TimedHarness::IndexOf(urls, Cdn("p2-0.m4s")), 0);
  EXPECT_EQ(TimedHarness::IndexOf(urls, Cdn("p1-0.m4s")), -1);
  EXPECT_TRUE(harness.sink->ended);
  EXPECT_FALSE(harness.sink->error.has_value());
  EXPECT_EQ(harness.source->SelectedVideoTrackId(), "video");
}

TEST(AdaptiveSourceTest, LiveTimelineEndingBeforeItsPeriodHandsOverToTheNext) {
  for (const bool successor_available : {false, true}) {
    SCOPED_TRACE(successor_available);
    TimedHarness harness;
    const auto base = *harness.config.presentation;
    const auto first = MakeTimedTrack("video", penumbra::StreamType::kVideo, 0,
                                      {{0, 1000, Cdn("p0-0.m4s")}});
    const auto second = MakeTimedTrack("video", penumbra::StreamType::kVideo,
                                       2000, {{2000, 1000, Cdn("p1-0.m4s")}});
    harness.Start(
        MakeTimedPresentation(base,
                              {MakeTimedPeriod("p0", 0, 2000, {{first}}),
                               MakeTimedPeriod("p1", 2000, 1000, {{second}})},
                              true),
        absl::UnixEpoch() + absl::Seconds(successor_available ? 20 : 1),
        successor_available ? 19500 : 500);
    harness.Drain(10);
    const std::vector<std::string> urls = harness.Urls();
    EXPECT_EQ(TimedHarness::IndexOf(urls, Cdn("p1-0.m4s")) >= 0,
              successor_available);
    EXPECT_FALSE(harness.sink->ended);
    EXPECT_FALSE(harness.sink->error.has_value());
  }
}

TEST(AdaptiveSourceTest, RefreshExtendingTheCurrentPeriodFetchesTheExtension) {
  TimedHarness harness;
  const auto base = *harness.config.presentation;
  const auto first = MakeTimedTrack("video", penumbra::StreamType::kVideo, 0,
                                    {{0, 1000, Cdn("p0-0.m4s")}});
  harness.Start(MakeTimedPresentation(
      base, {MakeTimedPeriod("p0", 0, 1000, {{first}})}, true));
  harness.Drain(8);
  EXPECT_FALSE(harness.sink->ended);
  const auto extended = MakeTimedTrack(
      "video", penumbra::StreamType::kVideo, 0,
      {{0, 1000, Cdn("p0-0.m4s")}, {1000, 1000, Cdn("p0-1.m4s")}});
  const auto second = MakeTimedTrack("video", penumbra::StreamType::kVideo,
                                     2000, {{2000, 1000, Cdn("p1-0.m4s")}});
  harness.Update(
      MakeTimedPresentation(base,
                            {MakeTimedPeriod("p0", 0, 2000, {{extended}}),
                             MakeTimedPeriod("p1", 2000, 1000, {{second}})},
                            true));
  harness.Drain(16);
  const std::vector<std::string> urls = harness.Urls();
  const std::ptrdiff_t extension = TimedHarness::IndexOf(urls, Cdn("p0-1.m4s"));
  const std::ptrdiff_t next = TimedHarness::IndexOf(urls, Cdn("p1-0.m4s"));
  ASSERT_GE(extension, 0);
  ASSERT_GE(next, 0);
  EXPECT_LT(extension, next);
  EXPECT_FALSE(harness.sink->error.has_value());
}

TEST(AdaptiveSourceTest, SlidingRefreshDroppingTheExhaustedPeriodHandsOver) {
  TimedHarness harness;
  harness.sink->wants_provenance = true;
  const auto base = *harness.config.presentation;
  const auto first = MakeTimedTrack("video-0", penumbra::StreamType::kVideo, 0,
                                    {{0, 1000, Cdn("p0-0.m4s")}});
  harness.Start(MakeTimedPresentation(
      base, {MakeTimedPeriod("p0", 0, 1000, {{first}})}, true));
  harness.Drain(8);
  const auto second = MakeTimedTrack("video-1", penumbra::StreamType::kVideo,
                                     1000, {{1000, 1000, Cdn("p1-0.m4s")}});
  harness.Update(MakeTimedPresentation(
      base, {MakeTimedPeriod("p1", 1000, 1000, {{second}})}, true));
  harness.Drain(8);
  EXPECT_FALSE(harness.sink->error.has_value());
  EXPECT_EQ(harness.source->SelectedVideoTrackId(), "video-1");
  EXPECT_GE(TimedHarness::IndexOf(harness.Urls(), Cdn("p1-0.m4s")), 0);
  ASSERT_FALSE(harness.sink->periods.empty());
  EXPECT_EQ(harness.sink->periods.front(), 0);
  EXPECT_EQ(harness.sink->periods.back(), 1'000'000);
}

TEST(AdaptiveSourceTest, JumpPastTheDefaultFetchWindowKeepsFetching) {
  for (const int start_ms : {0, 1500}) {
    SCOPED_TRACE(start_ms);
    TimedHarness harness;
    harness.config.initial_position =
        penumbra::MediaTime::FromMilliseconds(start_ms);
    const auto base = *harness.config.presentation;
    const auto first = MakeTimedTrack("video", penumbra::StreamType::kVideo, 0,
                                      {{0, 1000, Cdn("p0-0.m4s")}});
    const auto second = MakeTimedTrack("video", penumbra::StreamType::kVideo,
                                       64000, {{64000, 1000, Cdn("p1-0.m4s")}});
    harness.Start(
        MakeTimedPresentation(base,
                              {MakeTimedPeriod("p0", 0, 2000, {{first}}),
                               MakeTimedPeriod("p1", 64000, 1000, {{second}})},
                              false));
    harness.runner->PostTask([&harness] {
      harness.source->RequestSamples(1, 1, std::numeric_limits<size_t>::max());
    });
    harness.environment.RunUntilIdle();
    for (int round = 0; round < 12 && !harness.sink->ended; ++round) {
      harness.transport->Pump();
      harness.environment.RunUntilIdle();
    }
    const auto urls = harness.Urls();
    EXPECT_EQ(TimedHarness::IndexOf(urls, Cdn("p0-0.m4s")) >= 0, start_ms == 0);
    EXPECT_GE(TimedHarness::IndexOf(urls, Cdn("p1-0.m4s")), 0);
    EXPECT_TRUE(harness.sink->ended);
    EXPECT_FALSE(harness.sink->error.has_value());
  }
}

struct SplitPeriodHarness {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  std::shared_ptr<RoutedTransport> transport =
      std::make_shared<RoutedTransport>();
  std::shared_ptr<RecordingSink> sink = std::make_shared<RecordingSink>();
  std::unique_ptr<AdaptiveSource> source;
  std::shared_ptr<base::SequencedTaskRunner> runner = config.runner;

  void Start(bool fail_next_audio) {
    transport->primary = std::make_shared<penumbra::test::FakeHttpTransport>();
    transport->alternative =
        std::make_shared<penumbra::test::FakeHttpTransport>();
    transport->steering = std::make_shared<penumbra::test::FakeHttpTransport>();
    EXPECT_TRUE(transport->primary->SetScript(RepeatingFixtureScript()).ok());
    penumbra::test::HttpScript missing;
    missing.status = 404;
    EXPECT_TRUE(transport->steering->SetScript(std::move(missing)).ok());
    const auto base = *config.presentation;
    const auto video0 =
        MakeTimedTrack("video", penumbra::StreamType::kVideo, 0,
                       {{0, 500, "https://primary.example/v0-0.m4s"},
                        {500, 500, "https://cdn.example/v0-1.m4s"}});
    const auto video1 =
        MakeTimedTrack("video", penumbra::StreamType::kVideo, 1000,
                       {{1000, 1000, "https://cdn.example/v1-0.m4s"}});
    const auto audio0 =
        MakeTimedTrack("a-main", penumbra::StreamType::kAudio, 0,
                       {{0, 1000, "https://primary.example/a0.m4s"}});
    const auto spare0 =
        MakeTimedTrack("a-spare", penumbra::StreamType::kAudio, 0,
                       {{0, 1000, "https://primary.example/spare0.m4s"}});
    const auto audio1 =
        MakeTimedTrack("a-main", penumbra::StreamType::kAudio, 1000,
                       {{1000, 1000,
                         fail_next_audio ? "https://steering.example/a1.m4s"
                                         : "https://primary.example/a1.m4s"}});
    const auto next1 =
        MakeTimedTrack("a-next", penumbra::StreamType::kAudio, 1000,
                       {{1000, 1000, "https://primary.example/a1-next.m4s"}});
    config.presentation = MakeTimedPresentation(
        base,
        {MakeTimedPeriod("p0", 0, 1000, {{video0}, {audio0, spare0}}),
         MakeTimedPeriod("p1", 1000, 1000, {{video1}, {audio1, next1}})},
        false);
    config.transport = transport;
    auto created = AdaptiveSource::Create(std::move(config));
    ASSERT_TRUE(created.ok()) << created.status();
    source = std::move(*created);
    runner->PostTask([this] { source->Open(sink); });
    environment.RunUntilIdle();
    for (int round = 0; round < 12; ++round) {
      transport->primary->Pump();
      transport->steering->Pump();
      environment.RunUntilIdle();
      runner->PostTask([this] {
        for (const uint32_t track : {1U, 2U}) {
          source->RequestSamples(1, track, std::numeric_limits<size_t>::max());
        }
      });
      environment.RunUntilIdle();
    }
  }

  SplitPeriodHarness() = default;
  SplitPeriodHarness(const SplitPeriodHarness&) = delete;
  SplitPeriodHarness& operator=(const SplitPeriodHarness&) = delete;

  ~SplitPeriodHarness() {
    if (source != nullptr) {
      source->Close();
    }
  }
};

TEST(AdaptiveSourceTest, AudioRecoveryUsesTheAudioStreamPeriod) {
  SplitPeriodHarness harness;
  harness.Start(true);
  const std::vector<std::string>& urls = harness.transport->urls;
  EXPECT_NE(std::ranges::find(urls, "https://steering.example/a1.m4s"),
            urls.end());
  EXPECT_NE(std::ranges::find(urls, "https://primary.example/a1-next.m4s"),
            urls.end());
  EXPECT_EQ(std::ranges::find(urls, "https://primary.example/spare0.m4s"),
            urls.end());
  EXPECT_EQ(harness.source->SelectedVideoTrackId(), "video");
  EXPECT_FALSE(harness.sink->error.has_value());
}

TEST(AdaptiveSourceTest, ManualAudioSelectionUsesTheAudioStreamPeriod) {
  SplitPeriodHarness harness;
  harness.Start(false);
  EXPECT_NE(std::ranges::find(harness.transport->urls,
                              "https://primary.example/a1.m4s"),
            harness.transport->urls.end());
  EXPECT_EQ(harness.source->SelectedAudioTrackId(), "a-main");
  bool selected = false;
  harness.runner->PostTask(
      [&] { selected = harness.source->SelectAudioTrack("a-next"); });
  harness.environment.RunUntilIdle();
  EXPECT_TRUE(selected);
  EXPECT_EQ(harness.source->SelectedAudioTrackId(), "a-next");
  EXPECT_EQ(harness.source->SelectedVideoTrackId(), "video");
}

struct PeriodSpec {
  std::string id;
  std::string fixture;
  std::string codecs;
  int32_t width = 0;
  int32_t height = 0;
  std::string descriptors;
  std::string language;
  int64_t bandwidth = 300000;
};

constexpr int64_t kPeriodSegments = 4;
constexpr int64_t kPeriodFrames = 200;
constexpr int64_t kPeriodSeconds = 8;

std::string MultiPeriodManifest(const std::vector<PeriodSpec>& periods) {
  std::string xml = "<MPD type='static' mediaPresentationDuration='PT" +
                    std::to_string(kPeriodSeconds * periods.size()) +
                    "S' minBufferTime='PT1S'>";
  int64_t start = 0;
  for (const PeriodSpec& period : periods) {
    xml += "<Period id='" + period.id + "' start='PT" + std::to_string(start) +
           "S' duration='PT" + std::to_string(kPeriodSeconds) + "S'>" +
           period.descriptors +
           "<AdaptationSet id='v' mimeType='video/mp4' "
           "segmentAlignment='true' startWithSAP='1'><Representation id='r' "
           "bandwidth='" +
           std::to_string(period.bandwidth) + "' width='" +
           std::to_string(period.width) + "' height='" +
           std::to_string(period.height) + "' frameRate='25' codecs='" +
           period.codecs +
           "'><SegmentList timescale='12800' duration='25600'>"
           "<Initialization sourceURL='" +
           period.id + "/init.mp4'/>";
    for (int64_t segment = 0; segment < kPeriodSegments; ++segment) {
      xml += "<SegmentURL media='" + period.id + "/" + std::to_string(segment) +
             ".m4s'/>";
    }
    xml += "</SegmentList></Representation></AdaptationSet></Period>";
    start += kPeriodSeconds;
  }
  return xml + "</MPD>";
}

std::vector<uint8_t> WithMovieLanguage(std::vector<uint8_t> init,
                                       std::string_view language) {
  const std::string_view bytes(reinterpret_cast<const char*>(init.data()),
                               init.size());
  const size_t box = bytes.find("mdhd");
  EXPECT_NE(box, std::string_view::npos);
  EXPECT_EQ(language.size(), 3U);
  if (box == std::string_view::npos || language.size() != 3U) {
    return init;
  }
  const size_t offset = box + 4 + 20;
  const uint32_t packed =
      ((static_cast<uint32_t>(language[0] - 0x60) & 0x1F) << 10) |
      ((static_cast<uint32_t>(language[1] - 0x60) & 0x1F) << 5) |
      (static_cast<uint32_t>(language[2] - 0x60) & 0x1F);
  init.at(offset) = static_cast<uint8_t>(packed >> 8);
  init.at(offset + 1) = static_cast<uint8_t>(packed & 0xFF);
  return init;
}

class MultiPeriodHarness {
 public:
  explicit MultiPeriodHarness(const std::vector<PeriodSpec>& periods)
      : transport_(std::make_shared<RoutingTransport>()) {
    for (const PeriodSpec& period : periods) {
      CmafRendition rendition = SplitFragmentedMp4(ReadFixture(period.fixture));
      EXPECT_EQ(rendition.segments.size(),
                static_cast<size_t>(kPeriodSegments));
      if (!period.language.empty()) {
        rendition.init =
            WithMovieLanguage(std::move(rendition.init), period.language);
      }
      const std::string base = "https://cdn.example/" + period.id;
      transport_->Add(base + "/init.mp4", rendition.init);
      for (size_t segment = 0; segment < rendition.segments.size(); ++segment) {
        transport_->Add(base + "/" + std::to_string(segment) + ".m4s",
                        rendition.segments.at(segment));
      }
    }
    auto parsed = manifest::ParseDashMpd(MultiPeriodManifest(periods),
                                         "https://cdn.example/manifest.mpd");
    EXPECT_TRUE(parsed.ok()) << parsed.status();
    AdaptiveSourceConfig config = MakeConfig(environment_);
    config.presentation =
        std::make_shared<const manifest::Presentation>(std::move(*parsed));
    config.manifest_url = "https://cdn.example/manifest.mpd";
    config.transport = transport_;
    config.initial_audio_track.reset();
    config.evidence = evidence_;
    runner_ = config.runner;
    auto created = AdaptiveSource::Create(std::move(config));
    EXPECT_TRUE(created.ok()) << created.status();
    source_ = std::move(*created);
    sink_ = std::make_shared<RecordingSink>();
    runner_->PostTask([this] { source_->Open(sink_); });
    environment_.RunUntilIdle();
  }

  ~MultiPeriodHarness() { source_->Close(); }

  MultiPeriodHarness(const MultiPeriodHarness&) = delete;
  MultiPeriodHarness& operator=(const MultiPeriodHarness&) = delete;

  void PlayToEnd() {
    for (int round = 0; round < 400 && !sink_->ended && !sink_->error;
         ++round) {
      while (!transport_->NextUrl().empty()) {
        transport_->ReleaseNext();
        environment_.RunUntilIdle();
      }
      runner_->PostTask([this] {
        source_->RequestSamples(1, 1, std::numeric_limits<size_t>::max());
      });
      environment_.RunUntilIdle();
    }
  }

  [[nodiscard]] std::vector<size_t> ConfigChanges() const {
    std::vector<size_t> positions;
    for (size_t index = 1; index < sink_->samples.size(); ++index) {
      if (sink_->samples.at(index).config_change !=
          sink_->samples.at(index - 1).config_change) {
        positions.push_back(index);
      }
    }
    return positions;
  }

  [[nodiscard]] size_t Position(const std::string& url) const {
    const auto& released = transport_->Released();
    return static_cast<size_t>(std::ranges::find(released, url) -
                               released.begin());
  }

  base::TestTaskEnvironment environment_;
  std::shared_ptr<RoutingTransport> transport_;
  std::shared_ptr<base::SequencedTaskRunner> runner_;
  std::unique_ptr<AdaptiveSource> source_;
  std::shared_ptr<RecordingSink> sink_;
  std::shared_ptr<EvidenceCollector> evidence_ =
      std::make_shared<EvidenceCollector>();
};

TEST(AdaptiveSourceTest, DashRenditionEvidenceUsesTheMediaPeriodsBandwidth) {
  const PeriodSpec first{.id = "a",
                         .fixture = "abr_baseline_160x90.mp4",
                         .codecs = "avc1.42c00a",
                         .width = 160,
                         .height = 90,
                         .descriptors = "",
                         .language = "",
                         .bandwidth = 300000};
  PeriodSpec second = first;
  second.id = "b";
  second.bandwidth = 450000;
  MultiPeriodHarness harness({first, second});
  harness.PlayToEnd();
  ASSERT_TRUE(harness.sink_->ended);
  const auto records = harness.evidence_->Renditions();
  ASSERT_EQ(records.size(), 2U);
  EXPECT_EQ(records[0].value, first.bandwidth);
  EXPECT_EQ(records[1].value, second.bandwidth);
  EXPECT_EQ(records[1].count, 0);
  EXPECT_EQ(records[1].media_time_us, kPeriodSeconds * 1'000'000);
}

TEST(AdaptiveSourceTest, MixedCodecPeriodsPlayOnOneContinuousTimeline) {
  MultiPeriodHarness harness({{.id = "a",
                               .fixture = "abr_baseline_160x90.mp4",
                               .codecs = "avc1.42c00a",
                               .width = 160,
                               .height = 90,
                               .descriptors = "",
                               .language = ""},
                              {.id = "b",
                               .fixture = "abr_hevc_160x90.mp4",
                               .codecs = "hvc1.1.6.L30.B0",
                               .width = 160,
                               .height = 90,
                               .descriptors = "",
                               .language = ""},
                              {.id = "c",
                               .fixture = "abr_high_320x180.mp4",
                               .codecs = "avc1.64000d",
                               .width = 320,
                               .height = 180,
                               .descriptors = "",
                               .language = ""}});
  harness.PlayToEnd();
  ASSERT_FALSE(harness.sink_->error.has_value());
  EXPECT_TRUE(harness.sink_->ended);
  const auto& samples = harness.sink_->samples;
  ASSERT_EQ(samples.size(), static_cast<size_t>(3 * kPeriodFrames));
  for (size_t index = 0; index < samples.size(); ++index) {
    const auto pts = penumbra::ToMediaTime(samples.at(index).pts,
                                           penumbra::Rounding::kNearest);
    ASSERT_TRUE(pts.has_value());
    EXPECT_EQ(pts->InMicroseconds(), static_cast<int64_t>(index) * 40'000)
        << index;
  }
  EXPECT_EQ(harness.ConfigChanges(),
            (std::vector<size_t>{static_cast<size_t>(kPeriodFrames),
                                 static_cast<size_t>(2 * kPeriodFrames)}));
  for (size_t index = 0; index < samples.size(); ++index) {
    ASSERT_NE(samples.at(index).config_change, nullptr) << index;
    const bool second_period = index >= static_cast<size_t>(kPeriodFrames) &&
                               index < static_cast<size_t>(2 * kPeriodFrames);
    EXPECT_EQ(
        samples.at(index).config_change->codec,
        second_period ? penumbra::CodecId::kHevc : penumbra::CodecId::kH264)
        << index;
  }
  EXPECT_TRUE(samples.at(kPeriodFrames).key_frame);
  EXPECT_TRUE(samples.at(2 * kPeriodFrames).key_frame);
}

TEST(AdaptiveSourceTest, NextPeriodInitialisationIsFetchedBeforeItsMedia) {
  MultiPeriodHarness harness({{.id = "a",
                               .fixture = "abr_baseline_160x90.mp4",
                               .codecs = "avc1.42c00a",
                               .width = 160,
                               .height = 90,
                               .descriptors = "",
                               .language = ""},
                              {.id = "b",
                               .fixture = "abr_hevc_160x90.mp4",
                               .codecs = "hvc1.1.6.L30.B0",
                               .width = 160,
                               .height = 90,
                               .descriptors = "",
                               .language = ""}});
  harness.PlayToEnd();
  ASSERT_FALSE(harness.sink_->error.has_value());
  const auto& released = harness.transport_->Released();
  EXPECT_EQ(std::ranges::count(released, "https://cdn.example/b/init.mp4"), 1);
  EXPECT_LT(harness.Position("https://cdn.example/b/init.mp4"),
            harness.Position("https://cdn.example/b/0.m4s"));
  EXPECT_LT(harness.Position("https://cdn.example/b/init.mp4"),
            harness.Position("https://cdn.example/a/3.m4s"));
}

TEST(AdaptiveSourceTest,
     ContinuitySuppressesReconfigurationForCosmeticChanges) {
  for (const bool signalled : {false, true}) {
    SCOPED_TRACE(signalled);
    MultiPeriodHarness harness(
        {{.id = "a",
          .fixture = "abr_baseline_160x90.mp4",
          .codecs = "avc1.42c00a",
          .width = 160,
          .height = 90,
          .descriptors = "",
          .language = "eng"},
         {.id = "b",
          .fixture = "abr_baseline_160x90.mp4",
          .codecs = "avc1.42c00a",
          .width = 160,
          .height = 90,
          .descriptors =
              signalled ? "<SupplementalProperty "
                          "schemeIdUri='urn:mpeg:dash:period-continuity:2015' "
                          "value='a'/>"
                        : "",
          .language = "spa"}});
    harness.PlayToEnd();
    ASSERT_FALSE(harness.sink_->error.has_value());
    EXPECT_EQ(harness.sink_->samples.size(),
              static_cast<size_t>(2 * kPeriodFrames));
    if (signalled) {
      EXPECT_TRUE(harness.ConfigChanges().empty());
    } else {
      EXPECT_EQ(harness.ConfigChanges(),
                (std::vector<size_t>{static_cast<size_t>(kPeriodFrames)}));
    }
  }
}

TEST(AdaptiveSourceTest, ContinuityDoesNotHideACodecChange) {
  MultiPeriodHarness harness(
      {{.id = "a",
        .fixture = "abr_baseline_160x90.mp4",
        .codecs = "avc1.42c00a",
        .width = 160,
        .height = 90,
        .descriptors = "",
        .language = ""},
       {.id = "b",
        .fixture = "abr_hevc_160x90.mp4",
        .codecs = "hvc1.1.6.L30.B0",
        .width = 160,
        .height = 90,
        .descriptors = "<SupplementalProperty "
                       "schemeIdUri='urn:mpeg:dash:period-continuity:2015' "
                       "value='a'/>",
        .language = ""}});
  harness.PlayToEnd();
  ASSERT_FALSE(harness.sink_->error.has_value());
  EXPECT_EQ(harness.ConfigChanges(),
            (std::vector<size_t>{static_cast<size_t>(kPeriodFrames)}));
}

struct ContainerSegments {
  std::string mime_type;
  std::string codecs;
  penumbra::CodecId codec;
  std::vector<uint8_t> init;
  std::vector<std::vector<uint8_t>> media;
};

constexpr uint64_t kWebmFirstTicks = 10000;

ContainerSegments WebmVideoSegments(int segments) {
  demux::test::MkvTrackSpec track;
  track.number = 1;
  track.codec = demux::test::MkvTestCodec::kVp9;
  track.default_duration_ns = 500000000;
  demux::test::MkvFileSpec file;
  file.tracks = {track};
  file.seek_head = false;
  file.unknown_segment_size = true;
  ContainerSegments result{.mime_type = "video/webm",
                           .codecs = "vp09.00.10.08",
                           .codec = penumbra::CodecId::kVp9,
                           .init = demux::test::BuildMkv(file).bytes,
                           .media = {}};
  for (int segment = 0; segment < segments; ++segment) {
    demux::test::MkvClusterSpec cluster;
    cluster.timestamp =
        kWebmFirstTicks + (static_cast<uint64_t>(segment) * 2000);
    for (size_t index = 0; index < 4; ++index) {
      demux::test::MkvBlockSpec block;
      block.track = 1;
      block.relative_ticks = static_cast<int16_t>(index * 500);
      block.key = index == 0;
      block.frames = {demux::test::FrameBytes(1, index, 100 + index)};
      cluster.blocks.push_back(std::move(block));
    }
    result.media.push_back(demux::test::ClusterElement(cluster));
  }
  return result;
}

ContainerSegments Mp4VideoSegments() {
  demux::test::TrackSpec video;
  video.id = 1;
  video.timescale = 1000;
  video.codec = demux::test::TestCodec::kAvc;
  for (size_t index = 0; index < 4; ++index) {
    video.samples.push_back(demux::test::MakeSample(
        200 + static_cast<uint32_t>(index), 500, 0, index == 0));
  }
  demux::test::FragmentedSpec spec;
  spec.tracks = {video};
  spec.fragments = 1;
  spec.samples_per_fragment = 4;
  const demux::test::FragmentedFile file = demux::test::BuildFragmented(spec);
  const auto split = static_cast<std::ptrdiff_t>(file.init_size);
  return {.mime_type = "video/mp4",
          .codecs = "avc1.64000d",
          .codec = penumbra::CodecId::kH264,
          .init = {file.bytes.begin(), file.bytes.begin() + split},
          .media = {{file.bytes.begin() + split, file.bytes.end()}}};
}

struct DashContainerPlayback {
  std::vector<penumbra::EncodedSample> video;
  std::vector<penumbra::CodecId> codecs;
  std::optional<penumbra::StreamInfo> opened_video;
  bool ended = false;
  std::optional<base::ErrorDetail> error;
};

DashContainerPlayback PlayDashContainers(
    const std::vector<ContainerSegments>& periods) {
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  auto transport = std::make_shared<SegmentBodyTransport>();
  int64_t total_seconds = 0;
  std::string body;
  for (size_t index = 0; index < periods.size(); ++index) {
    const ContainerSegments& period = periods[index];
    const std::string name = "p" + std::to_string(index);
    const int64_t seconds = static_cast<int64_t>(period.media.size()) * 2;
    total_seconds += seconds;
    const std::string offset =
        period.codec == penumbra::CodecId::kVp9
            ? absl::StrCat(" presentationTimeOffset='", kWebmFirstTicks, "'")
            : "";
    absl::StrAppend(
        &body, "<Period id='", name, "' duration='PT", seconds,
        "S'><AdaptationSet id='v' contentType='video' mimeType='",
        period.mime_type, "'><Representation id='v0' codecs='", period.codecs,
        "' bandwidth='100000' width='160' height='90'><SegmentTemplate "
        "timescale='1000' duration='2000' startNumber='1'",
        offset, " initialization='", name, "-init' media='", name,
        "-$Number$'/></Representation></AdaptationSet></Period>");
    transport->bodies["https://cdn.example/" + name + "-init"] = period.init;
    for (size_t segment = 0; segment < period.media.size(); ++segment) {
      transport->bodies["https://cdn.example/" + name + "-" +
                        std::to_string(segment + 1)] = period.media[segment];
    }
  }
  const std::string mpd = "<MPD type='static' mediaPresentationDuration='PT" +
                          std::to_string(total_seconds) + "S'>" + body +
                          "</MPD>";
  DashContainerPlayback result;
  auto parsed = manifest::ParseDashMpd(mpd, config.manifest_url);
  EXPECT_TRUE(parsed.ok()) << parsed.status();
  if (!parsed.ok()) {
    return result;
  }
  config.presentation =
      std::make_shared<const manifest::Presentation>(*std::move(parsed));
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  EXPECT_TRUE(created.ok()) << created.status();
  if (!created.ok()) {
    return result;
  }
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  for (int round = 0; round < 16; ++round) {
    transport->Pump();
    environment.RunUntilIdle();
    runner->PostTask([&source] {
      source->RequestSamples(1, 1, std::numeric_limits<size_t>::max());
    });
    environment.RunUntilIdle();
  }
  result.codecs.reserve(sink->samples.size());
  result.video.reserve(sink->samples.size());
  for (const penumbra::EncodedSample& sample : sink->samples) {
    result.codecs.push_back(sample.config_change != nullptr
                                ? sample.config_change->codec
                                : penumbra::CodecId::kUnknown);
    result.video.push_back(sample);
  }
  for (const penumbra::StreamConfig& stream : sink->description.streams) {
    if (stream.info.type() == penumbra::StreamType::kVideo) {
      result.opened_video = stream.info;
    }
  }
  result.ended = sink->ended;
  result.error = sink->error;
  runner->PostTask([&source] { source->Close(); });
  environment.RunUntilIdle();
  return result;
}

std::vector<int64_t> PresentationMicroseconds(
    const std::vector<penumbra::EncodedSample>& samples) {
  std::vector<int64_t> times;
  times.reserve(samples.size());
  for (const penumbra::EncodedSample& sample : samples) {
    const auto time =
        penumbra::ToMediaTime(sample.pts, penumbra::Rounding::kNearest);
    times.push_back(time.has_value() ? time->InMicroseconds() : -1);
  }
  return times;
}

std::vector<penumbra::CodecId> FourThenFour(penumbra::CodecId first,
                                            penumbra::CodecId second) {
  std::vector<penumbra::CodecId> codecs(4, first);
  codecs.insert(codecs.end(), 4, second);
  return codecs;
}

std::vector<int64_t> HalfSecondSteps(size_t count) {
  std::vector<int64_t> times;
  times.reserve(count);
  for (size_t index = 0; index < count; ++index) {
    times.push_back(static_cast<int64_t>(index) * 500000);
  }
  return times;
}

void CheckWebmSegmentBase(bool cues_at_end) {
  SCOPED_TRACE(cues_at_end ? "cues after clusters" : "cues before clusters");
  demux::test::MkvTrackSpec track;
  track.number = 1;
  track.codec = demux::test::MkvTestCodec::kVp9;
  track.default_duration_ns = 500000000;
  demux::test::MkvFileSpec file;
  file.tracks = {track};
  file.cues = true;
  file.cues_at_end = cues_at_end;
  file.duration = 8000.0;
  for (int segment = 0; segment < 4; ++segment) {
    demux::test::MkvClusterSpec cluster;
    cluster.timestamp = static_cast<uint64_t>(segment) * 2000;
    for (size_t index = 0; index < 4; ++index) {
      demux::test::MkvBlockSpec block;
      block.relative_ticks = static_cast<int16_t>(index * 500);
      block.key = index == 0;
      block.frames = {demux::test::FrameBytes(1, index, 100 + index)};
      cluster.blocks.push_back(std::move(block));
    }
    file.clusters.push_back(std::move(cluster));
  }
  const demux::test::BuiltMkv built = demux::test::BuildMkv(file);
  const uint64_t init_end =
      cues_at_end ? built.first_cluster_offset : built.cues_offset;
  const uint64_t index_end =
      cues_at_end ? built.bytes.size() : built.first_cluster_offset;
  const std::string mpd = absl::StrCat(
      "<MPD type='static' mediaPresentationDuration='PT8S'><Period>"
      "<AdaptationSet contentType='video' mimeType='video/webm'>"
      "<Representation id='v0' codecs='vp09.00.10.08' bandwidth='100000' "
      "width='160' height='90'><BaseURL>video.webm</BaseURL>"
      "<SegmentBase indexRange='",
      built.cues_offset, "-", index_end - 1, "'><Initialization range='0-",
      init_end - 1,
      "'/></SegmentBase></Representation></AdaptationSet></Period></MPD>");
  base::TestTaskEnvironment environment;
  AdaptiveSourceConfig config = MakeConfig(environment);
  auto parsed = manifest::ParseDashMpd(mpd, config.manifest_url);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  config.presentation =
      std::make_shared<const manifest::Presentation>(*std::move(parsed));
  auto transport = std::make_shared<RangedBodyTransport>(built.bytes);
  config.transport = transport;
  auto runner = config.runner;
  auto created = AdaptiveSource::Create(std::move(config));
  ASSERT_TRUE(created.ok()) << created.status();
  auto source = std::move(*created);
  auto sink = std::make_shared<RecordingSink>();
  runner->PostTask([&source, sink] { source->Open(sink); });
  environment.RunUntilIdle();
  const auto play = [&](penumbra::SeekTicket ticket) {
    for (int round = 0; round < 24; ++round) {
      transport->Pump();
      environment.RunUntilIdle();
      runner->PostTask([&source, ticket] {
        source->RequestSamples(ticket, 1, std::numeric_limits<size_t>::max());
      });
      environment.RunUntilIdle();
    }
  };
  play(1);
  EXPECT_EQ(PresentationMicroseconds(sink->samples), HalfSecondSteps(16));
  EXPECT_TRUE(sink->ended);
  sink->samples.clear();
  sink->position = penumbra::MediaTime::FromSeconds(4);
  sink->position_ticket = 2;
  runner->PostTask(
      [&source] { source->Seek(2, penumbra::MediaTime::FromSeconds(4)); });
  environment.RunUntilIdle();
  play(2);
  const std::vector<int64_t> resumed = PresentationMicroseconds(sink->samples);
  ASSERT_EQ(resumed.size(), 8U);
  EXPECT_EQ(resumed.front(), 4000000);
  EXPECT_EQ(resumed.back(), 7500000);
  EXPECT_FALSE(sink->error.has_value());
  runner->PostTask([&source] { source->Close(); });
  environment.RunUntilIdle();
}

TEST(AdaptiveSourceTest, PlaysAndSeeksWebmSegmentBaseWithCuesBeforeClusters) {
  CheckWebmSegmentBase(false);
}

TEST(AdaptiveSourceTest, PlaysAndSeeksWebmSegmentBaseWithCuesAfterClusters) {
  CheckWebmSegmentBase(true);
}

TEST(AdaptiveSourceTest, DashWebmSegmentsAreDemuxedAsMatroska) {
  const DashContainerPlayback played =
      PlayDashContainers({WebmVideoSegments(3)});
  ASSERT_FALSE(played.error.has_value());
  ASSERT_TRUE(played.opened_video.has_value());
  EXPECT_EQ(played.opened_video->codec, penumbra::CodecId::kVp9);
  EXPECT_EQ(PresentationMicroseconds(played.video), HalfSecondSteps(12));
  for (size_t index = 0; index < played.video.size(); ++index) {
    EXPECT_EQ(played.video[index].key_frame, index % 4 == 0) << index;
  }
  EXPECT_TRUE(played.ended);
}

TEST(AdaptiveSourceTest, DashWebmWithABareVp9CodecStringPlays) {
  ContainerSegments webm = WebmVideoSegments(3);
  webm.codecs = "vp9";
  const DashContainerPlayback played = PlayDashContainers({webm});
  ASSERT_FALSE(played.error.has_value());
  ASSERT_TRUE(played.opened_video.has_value());
  EXPECT_EQ(played.opened_video->codec, penumbra::CodecId::kVp9);
  EXPECT_EQ(PresentationMicroseconds(played.video), HalfSecondSteps(12));
  EXPECT_TRUE(played.ended);
}

TEST(AdaptiveSourceTest, DashPeriodChangingFromMp4ToWebmReplacesTheDemuxer) {
  const DashContainerPlayback played =
      PlayDashContainers({Mp4VideoSegments(), WebmVideoSegments(1)});
  ASSERT_FALSE(played.error.has_value());
  EXPECT_EQ(PresentationMicroseconds(played.video), HalfSecondSteps(8));
  EXPECT_EQ(played.codecs,
            FourThenFour(penumbra::CodecId::kH264, penumbra::CodecId::kVp9));
  EXPECT_TRUE(played.ended);
}

TEST(AdaptiveSourceTest, DashPeriodChangingFromWebmToMp4ReplacesTheDemuxer) {
  const DashContainerPlayback played =
      PlayDashContainers({WebmVideoSegments(1), Mp4VideoSegments()});
  ASSERT_FALSE(played.error.has_value());
  EXPECT_EQ(PresentationMicroseconds(played.video), HalfSecondSteps(8));
  EXPECT_EQ(played.codecs,
            FourThenFour(penumbra::CodecId::kVp9, penumbra::CodecId::kH264));
  EXPECT_TRUE(played.ended);
}

TEST(AdaptiveSourceTest, AudioSwitchReplacesAudioBufferedIntoALaterPeriod) {
  auto transport = std::make_shared<RoutingTransport>();
  ASSERT_EQ(LoadSwitchRenditions(*transport).size(), 2U);
  const std::vector<AudioLanguage> languages = LoadAudioLanguages(*transport);
  ASSERT_EQ(languages.size(), 2U);
  const std::vector<GoldenPacket>& english = languages[0].golden;
  const std::vector<GoldenPacket>& spanish = languages[1].golden;

  AudioSwitchHarness harness(transport, 30000, TwoSwitchPeriods());
  ASSERT_TRUE(harness.Start());
  harness.ReleaseAll();
  harness.StartPlayback();
  harness.ReleaseAll();
  ASSERT_EQ(std::ranges::count(transport->Released(),
                               "https://cdn.example/a-en/3.m4s"),
            1);
  harness.AllowTruncation();

  ASSERT_TRUE(harness.SelectAudio("dash/a-es/a-es"));
  for (int64_t position = 500; position <= 8000; position += 500) {
    harness.ReleaseAll();
    harness.Grant(position);
  }
  EXPECT_FALSE(harness.HasError());
  EXPECT_EQ(harness.SelectedAudio(), "dash/a-es/a-es");
  EXPECT_EQ(harness.Truncations(), 1U);

  const std::vector<penumbra::EncodedSample> samples =
      harness.Samples(kAudioPipelineTrackId);
  ASSERT_EQ(samples.size(), spanish.size());
  size_t first_spanish = samples.size();
  for (size_t index = 0; index < samples.size(); ++index) {
    SCOPED_TRACE(index);
    const auto pts = penumbra::ToMediaTime(samples.at(index).pts,
                                           penumbra::Rounding::kNearest);
    ASSERT_TRUE(pts.has_value());
    EXPECT_EQ((pts->InMicroseconds() * 48 + 500 * kAudioFrameTicks) /
                  (1000 * kAudioFrameTicks),
              static_cast<int64_t>(index));
    if (first_spanish == samples.size() &&
        samples.at(index).data.size() != english.at(index).size) {
      first_spanish = index;
    }
    EXPECT_EQ(samples.at(index).data.size(), index < first_spanish
                                                 ? english.at(index).size
                                                 : spanish.at(index).size);
  }
  EXPECT_LT(first_spanish, kAudioFramesPerSegment);
}

bool OpenTwoRenditionPeriods(RestartFixture& fixture,
                             const std::vector<SwitchPeriod>& periods) {
  const std::string url = "https://cdn.example/manifest.mpd";
  auto parsed = manifest::ParseDashMpd(
      AudioSwitchManifest(periods, {"low", "high"}, {}), url);
  if (!parsed.ok()) {
    ADD_FAILURE() << parsed.status();
    return false;
  }
  return fixture.Open(*std::move(parsed), url);
}

TEST(AdaptiveSourceRestartTest,
     ARestartReturnsToAnEarlierPeriodAndThenFollowsTheNextOne) {
  RestartFixture fixture;
  const std::vector<SwitchRendition> renditions =
      LoadSwitchRenditions(*fixture.transport);
  ASSERT_EQ(renditions.size(), 2U);
  ASSERT_TRUE(OpenTwoRenditionPeriods(fixture, TwoSwitchPeriods()));
  ASSERT_TRUE(fixture.SelectVideo("dash/v/low"));
  ASSERT_TRUE(fixture.ReleaseUntilOpened());
  fixture.ReleaseAll();
  ASSERT_EQ(fixture.DeliveredMatching("low/3.m4s").size(), 1U);
  fixture.Request(1, kSwitchFramesPerSegment);
  fixture.sink->samples.clear();
  fixture.sink->sample_track_ids.clear();
  const size_t delivered = fixture.transport->Delivered().size();

  ASSERT_TRUE(fixture.SelectVideo("dash/v/high"));
  ASSERT_TRUE(fixture.Restart(1, 3000, 8000));
  fixture.Request(1, 3 * kSwitchFramesPerSegment);
  fixture.ReleaseAll();

  const std::vector<penumbra::EncodedSample> samples = fixture.Take(1);
  ASSERT_EQ(samples.size(), 3 * kSwitchFramesPerSegment);
  ExpectRestartedVideo(samples, renditions[1], kSwitchFramesPerSegment);
  std::vector<std::string> media;
  for (const std::string& requested : fixture.DeliveredSince(delivered)) {
    if (requested.find("high/") != std::string::npos &&
        requested.ends_with(".m4s")) {
      media.push_back(requested);
    }
  }
  EXPECT_EQ(media,
            (std::vector<std::string>{"https://cdn.example/high/1.m4s",
                                      "https://cdn.example/high/2.m4s",
                                      "https://cdn.example/high/3.m4s"}));
  EXPECT_FALSE(fixture.sink->error.has_value());
}

TEST(AdaptiveSourceRestartTest, ARestartInAGapStartsAtTheBufferedPeriod) {
  RestartFixture fixture;
  const std::vector<SwitchRendition> renditions =
      LoadSwitchRenditions(*fixture.transport);
  ASSERT_EQ(renditions.size(), 2U);
  ASSERT_TRUE(OpenTwoRenditionPeriods(
      fixture, {{.start_s = 0, .first_segment = 0, .segments = 1},
                {.start_s = 4, .first_segment = 2, .segments = 2}}));
  ASSERT_TRUE(fixture.SelectVideo("dash/v/low"));
  ASSERT_TRUE(fixture.ReleaseUntilOpened());
  fixture.ReleaseAll();
  fixture.Request(1, kSwitchFramesPerSegment);
  fixture.sink->samples.clear();
  fixture.sink->sample_track_ids.clear();

  ASSERT_TRUE(fixture.SelectVideo("dash/v/high"));
  ASSERT_TRUE(fixture.Restart(1, 3000, 8000));
  fixture.Request(1, 2 * kSwitchFramesPerSegment);
  fixture.ReleaseAll();

  const std::vector<penumbra::EncodedSample> samples = fixture.Take(1);
  ASSERT_EQ(samples.size(), 2 * kSwitchFramesPerSegment);
  ExpectRestartedVideo(samples, renditions[1], 2 * kSwitchFramesPerSegment);
  EXPECT_FALSE(fixture.sink->error.has_value());
}

std::string InSecondPeriod(std::string xml, std::string_view from,
                           std::string_view to) {
  size_t at = xml.find("<Period id='p1'");
  while ((at = xml.find(from, at)) != std::string::npos) {
    xml.replace(at, from.size(), to);
    at += to.size();
  }
  return xml;
}

std::string WithoutInSecondPeriod(std::string xml, std::string_view open,
                                  std::string_view close) {
  const size_t begin = xml.find(open, xml.find("<Period id='p1'"));
  const size_t end = xml.find(close, begin) + close.size();
  xml.erase(begin, end - begin);
  return xml;
}

std::string WithoutSecondPeriodSpanish() {
  return WithoutInSecondPeriod(AudioSwitchManifest(TwoSwitchPeriods()),
                               "<AdaptationSet id='a-es'", "</AdaptationSet>");
}

std::string RenamedSecondPeriodAudio() {
  return InSecondPeriod(InSecondPeriod(AudioSwitchManifest(TwoSwitchPeriods()),
                                       "id='a-en'", "id='b-en'"),
                        "id='a-es'", "id='b-es'");
}

bool OpenPeriods(RestartFixture& fixture, const std::string& xml,
                 std::string_view held) {
  const std::string url = "https://cdn.example/manifest.mpd";
  auto parsed = manifest::ParseDashMpd(xml, url);
  if (!parsed.ok()) {
    ADD_FAILURE() << parsed.status();
    return false;
  }
  if (!fixture.Open(*std::move(parsed), url)) {
    return false;
  }
  fixture.ReleaseAllWithout(held);
  return fixture.sink->opened;
}

std::string SelectedAudioOf(RestartFixture& fixture) {
  std::string id;
  fixture.Post([&] { id = fixture.Source()->SelectedAudioTrackId(); });
  return id;
}

std::string SelectedVideoOf(RestartFixture& fixture) {
  std::string id;
  fixture.Post([&] { id = fixture.Source()->SelectedVideoTrackId(); });
  return id;
}

struct RestartedAudio {
  std::vector<penumbra::EncodedSample> samples;
  std::vector<std::string> requested;
};

RestartedAudio RestartAudioFromHalfASecond(RestartFixture& fixture) {
  fixture.Request(kAudioPipelineTrackId, 1);
  static_cast<void>(fixture.Take(kAudioPipelineTrackId));
  const size_t delivered = fixture.transport->Delivered().size();
  EXPECT_TRUE(fixture.Restart(kAudioPipelineTrackId, 500, 8000));
  fixture.Request(kAudioPipelineTrackId,
                  kSwitchSegments * kAudioFramesPerSegment);
  fixture.ReleaseAll();
  RestartedAudio audio;
  audio.samples = fixture.Take(kAudioPipelineTrackId);
  for (const std::string& url : fixture.DeliveredSince(delivered)) {
    if (url.ends_with(".m4s") && url.find("/a-") != std::string::npos) {
      audio.requested.push_back(url);
    }
  }
  return audio;
}

void ExpectAudio(const std::vector<penumbra::EncodedSample>& samples,
                 const AudioLanguage& first_period,
                 const AudioLanguage& second_period) {
  ASSERT_FALSE(samples.empty());
  size_t last = 0;
  for (const penumbra::EncodedSample& sample : samples) {
    const auto pts =
        penumbra::ToMediaTime(sample.pts, penumbra::Rounding::kNearest);
    ASSERT_TRUE(pts.has_value());
    const auto index = static_cast<size_t>(
        (pts->InMicroseconds() * 48 + 500 * kAudioFrameTicks) /
        (1000 * kAudioFrameTicks));
    SCOPED_TRACE(index);
    const AudioLanguage& language =
        index < 2 * kAudioFramesPerSegment ? first_period : second_period;
    EXPECT_EQ(sample.data.size(), language.golden.at(index).size);
    last = index;
  }
  EXPECT_EQ(last, first_period.golden.size() - 1);
}

std::vector<std::string> AudioSegments(std::string_view first,
                                       std::string_view second) {
  std::vector<std::string> urls;
  urls.reserve(kSwitchSegments);
  for (size_t segment = 0; segment < kSwitchSegments; ++segment) {
    urls.push_back(absl::StrCat("https://cdn.example/",
                                segment < 2 ? first : second, "/", segment,
                                ".m4s"));
  }
  return urls;
}

class AdaptiveSourceAheadStreamTest : public testing::Test {
 protected:
  void SetUp() override {
    fixture.max_concurrent_requests = 2;
    ASSERT_EQ(LoadSwitchRenditions(*fixture.transport).size(), 2U);
    languages = LoadAudioLanguages(*fixture.transport);
    ASSERT_EQ(languages.size(), 2U);
  }

  RestartFixture fixture;
  std::vector<AudioLanguage> languages;
};

TEST_F(AdaptiveSourceAheadStreamTest,
       SelectsAListedTrackWhoseRepresentationIdChangesInTheNextPeriod) {
  ASSERT_TRUE(OpenPeriods(fixture, RenamedSecondPeriodAudio(), "low/1.m4s"));
  ASSERT_EQ(fixture.DeliveredMatching("a-en/3.m4s").size(), 1U);
  ASSERT_TRUE(fixture.sink->track_updates.empty());
  EXPECT_EQ(SelectedAudioOf(fixture), "dash/a-en/a-en");

  ASSERT_TRUE(fixture.SelectAudio("dash/a-es/a-es"));
  EXPECT_EQ(SelectedAudioOf(fixture), "dash/a-es/a-es");
  const RestartedAudio audio = RestartAudioFromHalfASecond(fixture);

  EXPECT_EQ(audio.requested, AudioSegments("a-es", "a-es"));
  ExpectAudio(audio.samples, languages[1], languages[1]);
  ASSERT_FALSE(fixture.sink->track_updates.empty());
  const auto& listed = fixture.sink->track_updates.back().audio;
  ASSERT_EQ(listed.size(), 2U);
  EXPECT_EQ(listed[1].id, "dash/b-es/b-es");
  EXPECT_TRUE(listed[1].enabled);
  EXPECT_EQ(SelectedAudioOf(fixture), "dash/b-es/b-es");
  EXPECT_FALSE(fixture.sink->error.has_value());
}

TEST_F(AdaptiveSourceAheadStreamTest,
       PublishesTheDepartedTrackAsEnabledWhenAudioMovedAheadBeforeOpening) {
  const std::string url = "https://cdn.example/manifest.mpd";
  auto parsed = manifest::ParseDashMpd(RenamedSecondPeriodAudio(), url);
  ASSERT_TRUE(parsed.ok()) << parsed.status();
  fixture.max_concurrent_requests = 4;
  ASSERT_TRUE(fixture.Open(*std::move(parsed), url));
  fixture.ReleaseAllWithout("low/");
  ASSERT_FALSE(fixture.sink->opened);
  ASSERT_EQ(fixture.DeliveredMatching("a-en/3.m4s").size(), 1U);

  fixture.ReleaseAllWithout("low/1.m4s");
  ASSERT_TRUE(fixture.sink->opened);
  const auto& listed = fixture.sink->description.audio_tracks;
  ASSERT_EQ(listed.size(), 2U);
  EXPECT_EQ(listed[0].id, "dash/a-en/a-en");
  EXPECT_TRUE(listed[0].enabled);
  EXPECT_FALSE(listed[1].enabled);
  EXPECT_EQ(SelectedAudioOf(fixture), "dash/a-en/a-en");
}

TEST_F(AdaptiveSourceAheadStreamTest,
       SelectsAListedLanguageThatTheNextPeriodDoesNotCarry) {
  ASSERT_TRUE(OpenPeriods(fixture, WithoutSecondPeriodSpanish(), "low/1.m4s"));
  ASSERT_EQ(fixture.DeliveredMatching("a-en/3.m4s").size(), 1U);

  ASSERT_TRUE(fixture.SelectAudio("dash/a-es/a-es"));
  EXPECT_EQ(SelectedAudioOf(fixture), "dash/a-es/a-es");
  const RestartedAudio audio = RestartAudioFromHalfASecond(fixture);

  EXPECT_EQ(audio.requested, AudioSegments("a-es", "a-en"));
  ExpectAudio(audio.samples, languages[1], languages[0]);
  EXPECT_FALSE(fixture.sink->error.has_value());
}

TEST_F(AdaptiveSourceAheadStreamTest,
       ReportsTheListedSelectionWhileAudioPlaysAnotherLanguageAhead) {
  ASSERT_TRUE(OpenPeriods(fixture, WithoutSecondPeriodSpanish(), "/1.m4s"));
  ASSERT_TRUE(fixture.SelectAudio("dash/a-es/a-es"));
  fixture.ReleaseAllWithout("low/1.m4s");
  ASSERT_EQ(fixture.DeliveredMatching("a-en/3.m4s").size(), 1U);
  EXPECT_EQ(SelectedAudioOf(fixture), "dash/a-es/a-es");

  ASSERT_TRUE(fixture.SelectAudio("dash/a-en/a-en"));
  EXPECT_EQ(SelectedAudioOf(fixture), "dash/a-en/a-en");
  const RestartedAudio audio = RestartAudioFromHalfASecond(fixture);

  EXPECT_EQ(audio.requested, AudioSegments("a-en", "a-en"));
  ExpectAudio(audio.samples, languages[0], languages[0]);
  EXPECT_FALSE(fixture.sink->error.has_value());
}

TEST_F(AdaptiveSourceAheadStreamTest,
       SelectsFromALaterListWhileAudioHasReturnedToAnEarlierPeriod) {
  ASSERT_TRUE(OpenPeriods(fixture, RenamedSecondPeriodAudio(), "nothing held"));
  ASSERT_FALSE(fixture.sink->track_updates.empty());
  ASSERT_EQ(fixture.sink->track_updates.back().audio.front().id,
            "dash/b-en/b-en");
  ASSERT_TRUE(fixture.SelectAudio("dash/b-es/b-es"));
  fixture.Request(kAudioPipelineTrackId, 1);
  ASSERT_TRUE(fixture.Restart(kAudioPipelineTrackId, 500, 8000));
  EXPECT_EQ(SelectedAudioOf(fixture), "dash/b-es/b-es");

  ASSERT_TRUE(fixture.SelectAudio("dash/b-en/b-en"));
  EXPECT_EQ(SelectedAudioOf(fixture), "dash/b-en/b-en");
  const RestartedAudio audio = RestartAudioFromHalfASecond(fixture);

  EXPECT_EQ(audio.requested, AudioSegments("a-en", "a-en"));
  ExpectAudio(audio.samples, languages[0], languages[0]);
  EXPECT_FALSE(fixture.sink->error.has_value());
}

TEST_F(AdaptiveSourceAheadStreamTest,
       SelectsAListedVideoRepresentationThatTheNextPeriodDoesNotCarry) {
  const std::vector<SwitchRendition> renditions =
      LoadSwitchRenditions(*fixture.transport);
  const std::string xml = WithoutInSecondPeriod(
      AudioSwitchManifest(TwoSwitchPeriods(), {"low", "high"}, {"en"}),
      "<Representation id='high'", "</Representation>");
  ASSERT_TRUE(OpenPeriods(fixture, xml, "a-en/1.m4s"));
  ASSERT_EQ(fixture.DeliveredMatching("low/3.m4s").size(), 1U);
  ASSERT_TRUE(fixture.sink->track_updates.empty());
  fixture.Request(kVideoPipelineTrackId, 1);
  static_cast<void>(fixture.Take(kVideoPipelineTrackId));
  const size_t delivered = fixture.transport->Delivered().size();

  ASSERT_TRUE(fixture.SelectVideo("dash/v/high"));
  EXPECT_EQ(SelectedVideoOf(fixture), "dash/v/high");
  ASSERT_TRUE(fixture.Restart(kVideoPipelineTrackId, 2000, 8000));
  fixture.Request(kVideoPipelineTrackId, 3 * kSwitchFramesPerSegment);
  fixture.ReleaseAll();

  const std::vector<penumbra::EncodedSample> samples =
      fixture.Take(kVideoPipelineTrackId);
  ASSERT_EQ(samples.size(), 3 * kSwitchFramesPerSegment);
  const auto boundary =
      samples.begin() + static_cast<std::ptrdiff_t>(kSwitchFramesPerSegment);
  ExpectRestartedVideo({samples.begin(), boundary}, renditions[1],
                       kSwitchFramesPerSegment);
  ExpectRestartedVideo({boundary, samples.end()}, renditions[0],
                       2 * kSwitchFramesPerSegment);
  std::vector<std::string> media;
  for (const std::string& url : fixture.DeliveredSince(delivered)) {
    if (url.find("/a-") == std::string::npos && url.ends_with(".m4s")) {
      media.push_back(url);
    }
  }
  EXPECT_EQ(media, (std::vector<std::string>{"https://cdn.example/high/1.m4s",
                                             "https://cdn.example/low/2.m4s",
                                             "https://cdn.example/low/3.m4s"}));
  EXPECT_FALSE(fixture.sink->error.has_value());
}

}
}
