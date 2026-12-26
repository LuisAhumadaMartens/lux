#include "umbra/pipeline/progressive_source.h"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/player.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra/interface/stream_info.h"
#include "umbra/base/error_catalogue.h"
#include "umbra/base/error_detail.h"
#include "umbra/base/status.h"
#include "umbra/base/task_runner.h"
#include "umbra/base/url_redactor.h"
#include "umbra/demux/demuxer.h"
#include "umbra/demux/progressive_demuxer_registry.h"
#include "umbra/observability/log.h"
#include "umbra/observability/trace.h"
#include "umbra/pipeline/open_rejection.h"
#include "umbra/pipeline/sample_source.h"
#include "umbra/pipeline/stream_configuration.h"
#include "umbra/player/tracks.h"
#include "umbra/source/buffered_reader.h"
#include "umbra/source/data_source.h"
#include "umbra/source/read_request.h"
#include "umbra/source/source_type.h"
#include "umbra/source/source_type_detector.h"

namespace umbra::pipeline {
namespace {

constexpr penumbra::TimeDelta kReplayMargin =
    penumbra::TimeDelta::FromMilliseconds(500);
constexpr penumbra::TimeDelta kReplayedTimeJitter =
    penumbra::TimeDelta::FromMilliseconds(1);

base::ErrorDetail ErrorFor(const absl::Status& status) {
  const auto attached = base::GetErrorDetail(status);
  if (attached.ok() && attached->has_value()) {
    base::ErrorDetail detail = **attached;
    detail.severity = base::ErrorSeverity::kFatal;
    detail.context.insert_or_assign(
        "status", std::string(absl::StatusCodeToString(status.code())));
    return detail;
  }
  base::ErrorCode code = base::ErrorCode::kSourceReadFailed;
  switch (status.code()) {
    case absl::StatusCode::kInvalidArgument:
    case absl::StatusCode::kFailedPrecondition:
    case absl::StatusCode::kDataLoss:
      code = base::ErrorCode::kMediaCorrupt;
      break;
    case absl::StatusCode::kUnimplemented:
      code = base::ErrorCode::kCodecUnsupported;
      break;
    default:
      break;
  }
  const base::ErrorCatalogueEntry* entry = base::FindError(code);
  assert(entry != nullptr);
  return {code,
          entry->category,
          base::ErrorSeverity::kFatal,
          entry->retryable,
          {{"status", std::string(absl::StatusCodeToString(status.code()))}},
          nullptr};
}

class StreamOutput final : public demux::DemuxerOutput {
 public:
  explicit StreamOutput(
      std::function<void(std::vector<penumbra::StreamInfo>)> on_streams,
      std::function<void(std::shared_ptr<const demux::SeekMap>)> on_seek_map,
      std::function<void(penumbra::EncodedSample)> on_sample,
      std::shared_ptr<ProgressiveTextObserver> text_observer)
      : on_streams_(std::move(on_streams)),
        on_seek_map_(std::move(on_seek_map)),
        on_sample_(std::move(on_sample)),
        text_observer_(std::move(text_observer)) {}

  void OnStreams(std::vector<penumbra::StreamInfo> streams) override {
    on_streams_(std::move(streams));
  }
  void OnFontAttachments(
      const std::vector<penumbra::SharedBytes>& fonts) override {
    if (text_observer_ != nullptr) {
      text_observer_->OnFontAttachments(fonts);
    }
  }
  void OnMetadataStream(const demux::MetadataStreamInfo& stream) override {
    if (text_observer_ != nullptr) {
      text_observer_->OnMetadataStream(stream);
    }
  }
  void OnSeekMap(std::shared_ptr<const demux::SeekMap> seek_map) override {
    on_seek_map_(std::move(seek_map));
  }
  void OnSample(penumbra::EncodedSample sample) override {
    on_sample_(std::move(sample));
  }
  void OnTimedMetadata(demux::TimedMetadataItem item) override {
    if (!suppress_timed_metadata_ && text_observer_ != nullptr) {
      text_observer_->OnTimedMetadata(std::move(item));
    }
  }
  void SuppressTimedMetadata(bool suppress) {
    suppress_timed_metadata_ = suppress;
  }
  void OnProducerReferenceTime(
      const demux::ProducerReferenceTime& reference) override {
    static_cast<void>(reference);
  }

 private:
  std::function<void(std::vector<penumbra::StreamInfo>)> on_streams_;
  std::function<void(std::shared_ptr<const demux::SeekMap>)> on_seek_map_;
  std::function<void(penumbra::EncodedSample)> on_sample_;
  std::shared_ptr<ProgressiveTextObserver> text_observer_;
  bool suppress_timed_metadata_ = false;
};

}

class ProgressiveSource::Impl final
    : public std::enable_shared_from_this<ProgressiveSource::Impl> {
  struct TrackRead {
    std::optional<penumbra::MediaTime> forwarded;
    std::optional<penumbra::MediaTime> skip_through;
    bool wait_for_key_frame = false;
  };

  struct Scan {
    penumbra::MediaTime target;
    bool nearest = false;
    std::function<void(SeekPoint)> resolved;
    std::optional<penumbra::MediaTime> before;
    std::optional<penumbra::MediaTime> after;
    bool complete = false;
  };

 public:
  Impl(std::shared_ptr<source::DataSource> data_source,
       std::shared_ptr<source::BufferedReader> reader,
       std::shared_ptr<base::SequencedTaskRunner> runner,
       std::shared_ptr<const base::UrlRedactor> redactor,
       source::SniffHints hints,
       std::shared_ptr<ProgressiveTextObserver> text_observer,
       std::shared_ptr<const penumbra::CapabilityProvider> capabilities)
      : data_source_(std::move(data_source)),
        reader_(std::move(reader)),
        runner_(std::move(runner)),
        redactor_(std::move(redactor)),
        detector_(std::make_unique<source::SourceTypeDetector>(reader_.get(),
                                                               redactor_)),
        hints_(std::move(hints)),
        text_observer_(std::move(text_observer)),
        capabilities_(std::move(capabilities)) {}

  void SetOpenRejectionHandler(OpenRejectionHandler handler) {
    on_rejected_ = std::move(handler);
  }

  void Open(std::shared_ptr<SampleSink> sink) {
    sink_ = std::move(sink);
    const std::weak_ptr<Impl> weak = shared_from_this();
    detector_->Start(hints_,
                     [weak](absl::StatusOr<source::DetectedType> result) {
                       if (const auto self = weak.lock()) {
                         self->OnDetected(std::move(result));
                       }
                     });
  }

  void OnDetected(absl::StatusOr<source::DetectedType> result) {
    if (closed_ || sink_ == nullptr) {
      return;
    }
    if (!result.ok()) {
      Fail(result.status());
      return;
    }
    output_ = std::make_unique<StreamOutput>(
        [this](std::vector<penumbra::StreamInfo> streams) {
          OnStreams(std::move(streams));
        },
        [this](std::shared_ptr<const demux::SeekMap> seek_map) {
          seek_map_ = std::move(seek_map);
          if (opened_) {
            RefineDuration();
          } else {
            MaybeOpen();
          }
        },
        [this](penumbra::EncodedSample sample) { OnSample(std::move(sample)); },
        text_observer_);
    auto created = demux::CreateProgressiveDemuxer(result->type, *output_);
    if (!created.ok()) {
      Reject(created.status());
      return;
    }
    demuxer_ = std::move(*created);
    demuxer_->SetSourceInfo(data_source_->Info().size,
                            data_source_->Info().seekable);
    if (result->type == source::SourceType::kMp4) {
      reader_->HoldForRewind(source::kRewindHoldBytes);
    }
    Pump();
  }

  void OnStreams(std::vector<penumbra::StreamInfo> streams) {
    if (!opened_) {
      stream_configs_.clear();
      track_ids_.clear();
      audio_tracks_.clear();
      video_tracks_.clear();
      audio_track_id_.reset();
      video_track_id_.reset();
      audio_input_.reset();
      video_input_.reset();
      SkipUndecodable(streams);
    }
    text_streams_.clear();
    if (text_observer_ != nullptr) {
      text_observer_->OnTextStreams(streams);
    }
    for (penumbra::StreamInfo& stream : streams) {
      if (stream.type() == penumbra::StreamType::kText) {
        text_streams_.emplace(stream.track_id, stream);
        continue;
      }
      if (skipped_tracks_.contains(stream.track_id)) {
        continue;
      }
      if (!opened_) {
        AddTrack(stream);
      }
      Configure(stream.track_id,
                std::make_shared<const penumbra::StreamInfo>(stream));
    }
    MaybeOpen();
  }

  void AddTrack(const penumbra::StreamInfo& stream) {
    std::optional<uint32_t>& pipeline = PipelineTrack(stream.type());
    const bool first = !pipeline.has_value();
    if (first) {
      pipeline = stream.track_id;
      InputTrack(stream.type()) = stream.track_id;
    }
    std::string id = std::to_string(stream.track_id);
    std::string language =
        stream.language == "und" ? std::string{} : stream.language;
    if (const auto* format = std::get_if<penumbra::VideoInfo>(&stream.format)) {
      video_tracks_.push_back(
          {.id = std::move(id),
           .kind = first ? umbra::player::VideoTrackKind::kMain
                         : umbra::player::VideoTrackKind::kAlternative,
           .label = {},
           .language = std::move(language),
           .selected = first,
           .height = format->display_height > 0 ? format->display_height
                                                : format->coded_height,
           .bitrate_bps = 0,
           .codec = stream.codec_string});
    } else {
      audio_tracks_.push_back(
          {.id = std::move(id),
           .kind = first ? umbra::player::AudioTrackKind::kMain
                         : umbra::player::AudioTrackKind::kAlternative,
           .label = {},
           .language = std::move(language),
           .enabled = first});
    }
    if (first) {
      track_ids_.push_back(stream.track_id);
      stream_configs_.push_back(
          {.info = stream,
           .encryption_scheme = std::nullopt,
           .output_mode = penumbra::OutputMode::kTexture});
    }
  }

  std::optional<uint32_t>& PipelineTrack(penumbra::StreamType type) {
    return type == penumbra::StreamType::kVideo ? video_track_id_
                                                : audio_track_id_;
  }

  std::optional<uint32_t>& InputTrack(penumbra::StreamType type) {
    return type == penumbra::StreamType::kVideo ? video_input_ : audio_input_;
  }

  void Configure(uint32_t input,
                 std::shared_ptr<const penumbra::StreamInfo> info) {
    const std::optional<uint32_t> pipeline = PipelineTrack(info->type());
    if (pipeline.has_value() && info->track_id != *pipeline) {
      auto relabelled = std::make_shared<penumbra::StreamInfo>(*info);
      relabelled->track_id = *pipeline;
      if (const auto first = configurations_.find(*pipeline);
          first != configurations_.end()) {
        relabelled->language = first->second->language;
      }
      info = std::move(relabelled);
    }
    configurations_[input] = std::move(info);
  }

  std::optional<uint32_t> PipelineTrackFor(uint32_t input) const {
    if (input == audio_input_) {
      return audio_track_id_;
    }
    if (input == video_input_) {
      return video_track_id_;
    }
    return std::nullopt;
  }

  void OnSample(penumbra::EncodedSample sample) {
    const uint32_t input = sample.track_id;
    const std::optional<penumbra::MediaTime> time =
        penumbra::ToMediaTime(sample.dts, penumbra::Rounding::kDown);
    EndReplayAfter(time);
    const auto text_stream = text_streams_.find(input);
    if (text_stream != text_streams_.end() && text_observer_ != nullptr) {
      if (!scan_.has_value() && Admit(input, time, sample.key_frame)) {
        text_observer_->OnTextSample(text_stream->second, std::move(sample));
      }
      return;
    }
    if (skipped_tracks_.contains(input)) {
      return;
    }
    if (sample.config_change != nullptr) {
      Configure(input, sample.config_change);
    }
    const std::optional<uint32_t> track_id = PipelineTrackFor(input);
    if (!track_id.has_value()) {
      return;
    }
    sample.track_id = *track_id;
    if (scan_.has_value()) {
      ObserveScanned(*scan_, sample);
      ObserveEnd(sample);
      return;
    }
    if (!Admit(*track_id, time, sample.key_frame)) {
      return;
    }
    if (const auto stated = configurations_.find(input);
        stated != configurations_.end()) {
      sample.config_change = stated->second;
    }
    ObserveEnd(sample);
    samples_[*track_id].push_back(std::move(sample));
    Deliver(*track_id);
  }

  bool Admit(uint32_t track_id, std::optional<penumbra::MediaTime> time,
             bool key_frame) {
    TrackRead& read = reads_[track_id];
    if (read.skip_through.has_value() && time.has_value()) {
      if (*time <= *read.skip_through + kReplayedTimeJitter) {
        return false;
      }
      read.skip_through.reset();
    }
    if (read.wait_for_key_frame) {
      if (!key_frame) {
        return false;
      }
      read.wait_for_key_frame = false;
    }
    if (time.has_value()) {
      read.forwarded = time;
    }
    return true;
  }

  void EndReplayAfter(std::optional<penumbra::MediaTime> time) {
    if (replay_through_.has_value() && time.has_value() &&
        *time > *replay_through_) {
      replay_through_.reset();
      output_->SuppressTimedMetadata(false);
    }
  }

  std::optional<uint32_t> FindTrack(std::string_view id,
                                    penumbra::StreamType type) const {
    for (const auto& [input, info] : configurations_) {
      if (info->type() == type && std::to_string(input) == id) {
        return input;
      }
    }
    return std::nullopt;
  }

  void SkipUndecodable(const std::vector<penumbra::StreamInfo>& streams) {
    skipped_tracks_.clear();
    const auto decodable = [this](const penumbra::StreamInfo& stream) {
      return stream.type() != penumbra::StreamType::kText &&
             PortDecodes(stream);
    };
    const bool any_decodable = std::ranges::any_of(streams, decodable);
    for (const penumbra::StreamInfo& stream : streams) {
      if (!any_decodable || stream.type() == penumbra::StreamType::kText ||
          decodable(stream)) {
        continue;
      }
      skipped_tracks_.insert(stream.track_id);
      LUX_LOG(kDecode, kWarning)
              .Field("track", stream.track_id)
              .Field("type", penumbra::StreamTypeName(stream.type()))
              .Field("codec", penumbra::CodecName(stream.codec))
              .Field("codec_string", stream.codec_string)
          << "skipping a track this device cannot decode";
    }
    if (demuxer_ != nullptr) {
      const std::vector<uint32_t> ignored(skipped_tracks_.begin(),
                                          skipped_tracks_.end());
      demuxer_->IgnoreTracks(ignored);
    }
  }

  bool PortDecodes(const penumbra::StreamInfo& stream) const {
    if (capabilities_ == nullptr) {
      return true;
    }
    penumbra::CapabilityRequest request;
    request.stream = stream;
    if (stream.type() == penumbra::StreamType::kVideo) {
      request.mime_type = "video/mp4";
    } else if (stream.codec == penumbra::CodecId::kMp3) {
      request.mime_type = "audio/mpeg";
    } else {
      request.mime_type = "audio/mp4";
    }
    const auto answer = capabilities_->QueryDecoding(request);
    return !answer.ok() || answer->supported;
  }

  bool Decodes(uint32_t input, uint32_t playing) const {
    const auto candidate = configurations_.find(input);
    const auto current = configurations_.find(playing);
    if (capabilities_ == nullptr || candidate == configurations_.end() ||
        current == configurations_.end() ||
        candidate->second->codec == current->second->codec) {
      return true;
    }
    penumbra::CapabilityRequest request;
    request.stream = *candidate->second;
    request.mime_type =
        candidate->second->type() == penumbra::StreamType::kVideo ? "video/mp4"
                                                                  : "audio/mp4";
    const auto answer = capabilities_->QueryDecoding(request);
    return !answer.ok() || answer->supported;
  }

  bool CanRefetch() const {
    return data_source_->Info().seekable && seek_map_ != nullptr &&
           seek_map_->IsSeekable();
  }

  bool MayRefetchLater() const {
    return data_source_->Info().seekable && (reads_.empty() || CanRefetch());
  }

  bool ContinuesInPlace(uint32_t input, uint32_t playing) const {
    const auto candidate = configurations_.find(input);
    const auto current = configurations_.find(playing);
    if (candidate == configurations_.end() ||
        current == configurations_.end() ||
        ContinuousStreamConfiguration(*current->second, *candidate->second)) {
      return true;
    }
    if (capabilities_ == nullptr) {
      return false;
    }
    const auto answer = capabilities_->CanChangeType(
        {.info = *current->second,
         .encryption_scheme = std::nullopt,
         .output_mode = penumbra::OutputMode::kTexture},
        {.info = *candidate->second,
         .encryption_scheme = std::nullopt,
         .output_mode = penumbra::OutputMode::kTexture});
    return answer.ok() && *answer;
  }

  bool SelectTrack(std::string_view id, penumbra::StreamType type) {
    if (closed_) {
      return false;
    }
    std::optional<uint32_t>& playing = InputTrack(type);
    const std::optional<uint32_t> input = FindTrack(id, type);
    if (!input.has_value() || !playing.has_value()) {
      return false;
    }
    if (*input == *playing) {
      return true;
    }
    if (!Decodes(*input, *playing) ||
        (!MayRefetchLater() && !ContinuesInPlace(*input, *playing))) {
      return false;
    }
    const std::optional<uint32_t> pipeline = PipelineTrack(type);
    if (!pipeline.has_value()) {
      return false;
    }
    playing = input;
    TrackRead& read = reads_[*pipeline];
    read.skip_through = read.forwarded;
    read.wait_for_key_frame = type == penumbra::StreamType::kVideo;
    return true;
  }

  std::string SelectedAudioTrackId() const {
    return audio_input_.has_value() ? std::to_string(*audio_input_)
                                    : std::string{};
  }

  std::string SelectedVideoTrackId() const {
    return video_input_.has_value() ? std::to_string(*video_input_)
                                    : std::string{};
  }

  bool RestartTrack(penumbra::SeekTicket ticket, uint32_t track_id,
                    const TrackRestart& window) {
    if (closed_ || demuxer_ == nullptr || seek_map_ == nullptr ||
        ticket != ticket_ || scan_.has_value() || pending_scan_.has_value() ||
        pending_seek_.has_value() || !window.earliest.is_finite() ||
        (track_id != audio_track_id_ && track_id != video_track_id_) ||
        !CanRefetch()) {
      return false;
    }
    const penumbra::MediaTime target = RestartTarget(track_id, window.earliest);
    if (!seek_map_->SeekPointFor(target).has_value()) {
      return false;
    }
    reads_[track_id] =
        TrackRead{.forwarded = std::nullopt,
                  .skip_through = std::nullopt,
                  .wait_for_key_frame = track_id == video_track_id_};
    samples_[track_id].clear();
    grants_[track_id] = 0;
    eos_sent_.erase(track_id);
    pending_restart_ = target;
    if (!stepping_) {
      Replay();
    }
    return true;
  }

  penumbra::MediaTime RestartTarget(uint32_t restarted,
                                    penumbra::MediaTime earliest) const {
    penumbra::MediaTime target = earliest;
    for (const auto& [id, read] : reads_) {
      if (id != restarted && (id == audio_track_id_ || id == video_track_id_) &&
          read.forwarded.has_value()) {
        target = std::min(target, *read.forwarded - kReplayMargin);
      }
    }
    return std::max(target, penumbra::MediaTime::Zero());
  }

  void Replay() {
    if (!pending_restart_.has_value()) {
      return;
    }
    const penumbra::MediaTime target = *pending_restart_;
    pending_restart_.reset();
    if (!MoveDemuxer(target)) {
      return;
    }
    ended_ = false;
    replay_through_.reset();
    for (auto& [id, read] : reads_) {
      read.skip_through = read.forwarded;
      if (read.forwarded.has_value() && (!replay_through_.has_value() ||
                                         *read.forwarded > *replay_through_)) {
        replay_through_ = read.forwarded;
      }
    }
    output_->SuppressTimedMetadata(replay_through_.has_value());
    Pump();
  }

  void MaybeOpen() {
    if (opened_ || stream_configs_.empty() || seek_map_ == nullptr ||
        sink_ == nullptr) {
      return;
    }
    SourceDescription description;
    description.streams = std::move(stream_configs_);
    description.audio_tracks = std::move(audio_tracks_);
    description.video_tracks = std::move(video_tracks_);
    if (seek_map_->Duration().is_finite()) {
      description.duration = penumbra::MediaTime::FromMicroseconds(
          seek_map_->Duration().InMicroseconds());
    }
    description.seekable_on_resume =
        data_source_->Info().seekable && seek_map_->IsSeekable() &&
        seek_map_->SeekPointFor(penumbra::MediaTime::Zero()).has_value();
    if (seek_map_->IsSeekable() && description.duration.is_finite()) {
      description.seekable_range = SeekableRange{
          .start = penumbra::MediaTime::Zero(), .end = description.duration};
    }
    opened_ = true;
    duration_announced_ = description.duration.is_finite();
    sink_->OnOpened(std::move(description));
  }

  void RefineDuration() {
    if (sink_ == nullptr || !seek_map_->RefinesDuration() ||
        !seek_map_->Duration().is_finite()) {
      return;
    }
    const auto duration = penumbra::MediaTime::FromMicroseconds(
        seek_map_->Duration().InMicroseconds());
    duration_announced_ = true;
    sink_->OnDurationChanged(duration);
    if (sink_ != nullptr && seek_map_->IsSeekable()) {
      sink_->OnSeekableRangeChanged(
          SeekableRange{.start = penumbra::MediaTime::Zero(), .end = duration});
    }
  }

  void ObserveEnd(const penumbra::EncodedSample& sample) {
    const auto start =
        penumbra::ToMediaTime(sample.pts, penumbra::Rounding::kUp);
    const auto length =
        penumbra::ToTimeDelta(sample.duration, penumbra::Rounding::kUp);
    if (!start.has_value() || !start->is_finite()) {
      return;
    }
    const penumbra::MediaTime end =
        length.has_value() && length->is_finite() ? *start + *length : *start;
    if (!end.is_finite()) {
      return;
    }
    sample_end_ = std::max(sample_end_, end);
    run_end_ = std::max(run_end_, end);
  }

  void AnnounceEndDuration() {
    if (duration_announced_ || sink_ == nullptr) {
      return;
    }
    penumbra::MediaTime duration = sample_end_;
    if (seek_map_->Duration().is_finite()) {
      duration =
          std::max(duration, penumbra::MediaTime::FromMicroseconds(
                                 seek_map_->Duration().InMicroseconds()));
    }
    if (duration > penumbra::MediaTime::Zero()) {
      AnnounceDuration(duration);
    }
  }

  void AnnounceDuration(penumbra::MediaTime duration) {
    if (sink_ == nullptr) {
      return;
    }
    duration_announced_ = true;
    sink_->OnDurationChanged(duration);
    if (sink_ != nullptr && data_source_->Info().seekable &&
        seek_map_->IsSeekable()) {
      sink_->OnSeekableRangeChanged(
          SeekableRange{.start = penumbra::MediaTime::Zero(), .end = duration});
    }
  }

  bool HandleStepInterruption() {
    if (closed_) {
      demuxer_.reset();
      output_.reset();
      return true;
    }
    if (pending_scan_.has_value()) {
      pending_restart_.reset();
      Scan scan = std::move(*pending_scan_);
      pending_scan_.reset();
      BeginScan(std::move(scan));
      return true;
    }
    if (!pending_seek_.has_value()) {
      if (!pending_restart_.has_value()) {
        return false;
      }
      Replay();
      return true;
    }
    const auto pending = pending_seek_.value();
    pending_seek_.reset();
    output_->SuppressTimedMetadata(false);
    Seek(pending.first, pending.second);
    return true;
  }

  void Pump() {
    if (closed_ || stepping_ || demuxer_ == nullptr || read_ != nullptr ||
        (scan_.has_value() && scan_->complete)) {
      return;
    }
    const auto keep_alive = shared_from_this();
    if (opened_ && !HasGrant() && !scan_.has_value()) {
      return;
    }
    for (size_t count = 0; count < 10000; ++count) {
      stepping_ = true;
      auto step = [this] {
        LUX_TRACE(kDemux, "demux_step");
        return demuxer_->Step();
      }();
      stepping_ = false;
      if (HandleStepInterruption()) {
        return;
      }
      if (!step.ok()) {
        StepFailed(step.status());
        return;
      }
      if (scan_.has_value() && scan_->complete) {
        FinishScan();
        return;
      }
      switch (step->kind) {
        case demux::StepKind::kYield: {
          const std::weak_ptr<Impl> weak = shared_from_this();
          runner_->PostTask([weak] {
            if (const auto self = weak.lock()) {
              self->Pump();
            }
          });
          return;
        }
        case demux::StepKind::kNeedMoreData:
          Read(step->byte_offset, step->wanted_bytes);
          return;
        case demux::StepKind::kSeek:
          Read(step->byte_offset, source::kDefaultChunkBytes);
          return;
        case demux::StepKind::kEndOfStream:
          End();
          return;
      }
      if (opened_ && !HasGrant() && !scan_.has_value()) {
        return;
      }
    }
    const std::weak_ptr<Impl> weak = shared_from_this();
    runner_->PostTask([weak] {
      if (const auto self = weak.lock()) {
        self->Pump();
      }
    });
  }

  [[nodiscard]] bool ResourceEndsShort(const absl::Status& status) const {
    if (status.code() != absl::StatusCode::kDataLoss || !opened_ ||
        sample_end_ <= penumbra::MediaTime::Zero() || !input_end_.has_value()) {
      return false;
    }
    const std::optional<uint64_t> size = data_source_->Info().size;
    return !size.has_value() || *input_end_ >= *size;
  }

  void StepFailed(const absl::Status& status) {
    if (!ResourceEndsShort(status)) {
      Reject(status);
      return;
    }
    if (!short_reported_ && !scan_.has_value() && sink_ != nullptr) {
      short_reported_ = true;
      base::ErrorDetail detail = ErrorFor(status);
      detail.severity = base::ErrorSeverity::kDegraded;
      sink_->OnSourceError(std::move(detail));
    }
    if (!scan_.has_value() && run_end_ > penumbra::MediaTime::Zero()) {
      AnnounceDuration(run_end_);
    }
    End();
  }

  void Read(uint64_t offset, size_t size) {
    input_end_.reset();
    const std::weak_ptr<Impl> weak = shared_from_this();
    read_ = reader_->Read(offset, size, [weak, offset](auto result) {
      if (const auto self = weak.lock()) {
        self->read_.reset();
        if (self->closed_) {
          return;
        }
        if (!result.ok()) {
          self->Fail(result.status());
          return;
        }
        if (result->empty()) {
          self->input_end_ = offset;
          self->demuxer_->EndOfInput();
        } else {
          const absl::Status status = self->demuxer_->Append(offset, *result);
          if (!status.ok()) {
            self->Reject(status);
            return;
          }
        }
        self->Pump();
      }
    });
  }

  bool HasGrant() const {
    return std::ranges::any_of(
        grants_, [](const auto& entry) { return entry.second != 0; });
  }

  void Deliver(uint32_t track_id) {
    if (sink_ == nullptr || !opened_ || grants_[track_id] == 0) {
      return;
    }
    auto found = samples_.find(track_id);
    if (found == samples_.end() || found->second.empty()) {
      return;
    }
    std::vector<penumbra::EncodedSample> batch;
    while (!found->second.empty() && grants_[track_id] != 0) {
      batch.push_back(std::move(found->second.front()));
      found->second.pop_front();
      --grants_[track_id];
    }
    sink_->OnSamples(ticket_, track_id, std::move(batch));
  }

  void RequestSamples(penumbra::SeekTicket ticket, uint32_t track_id,
                      size_t max_samples) {
    if (scan_.has_value() || pending_scan_.has_value()) {
      return;
    }
    if (pending_seek_.has_value() && pending_seek_->first == ticket) {
      held_grants_[track_id] += max_samples;
      return;
    }
    ticket_ = ticket;
    grants_[track_id] += max_samples;
    Deliver(track_id);
    if (ended_ && samples_[track_id].empty() && sink_ != nullptr &&
        eos_sent_.insert(track_id).second) {
      sink_->OnEndOfStream(ticket_, track_id);
    }
    Pump();
  }

  SeekPoint ResolveSeek(penumbra::MediaTime position, SeekMode mode,
                        FastSeekSnap snap) const {
    if (mode == SeekMode::kFast && seek_map_ != nullptr) {
      const auto access = seek_map_->VerifiedAccessPointFor(
          position, snap == FastSeekSnap::kNearest);
      if (access.has_value()) {
        return {.presentation_time = *access, .decode_time = *access};
      }
    }
    return {.presentation_time = position, .decode_time = position};
  }

  void Seek(penumbra::SeekTicket ticket, penumbra::MediaTime position) {
    if (closed_ || demuxer_ == nullptr || seek_map_ == nullptr) {
      return;
    }
    pending_scan_.reset();
    if (stepping_) {
      held_grants_.clear();
      pending_seek_ = std::make_pair(ticket, position);
      output_->SuppressTimedMetadata(true);
      return;
    }
    if (Reposition(position)) {
      ticket_ = ticket;
      grants_ = std::exchange(held_grants_, {});
      Pump();
    }
  }

  bool Reposition(penumbra::MediaTime position) {
    ++scan_generation_;
    scan_.reset();
    output_->SuppressTimedMetadata(false);
    if (!MoveDemuxer(position)) {
      return false;
    }
    ended_ = false;
    run_end_ = penumbra::MediaTime::Zero();
    samples_.clear();
    grants_.clear();
    eos_sent_.clear();
    reads_.clear();
    replay_through_.reset();
    pending_restart_.reset();
    return true;
  }

  bool MoveDemuxer(penumbra::MediaTime position) {
    const auto point = seek_map_->SeekPointFor(position);
    if (!point.has_value()) {
      Fail(absl::OutOfRangeError("the source cannot seek to this position"));
      return false;
    }
    auto offset = demuxer_->Seek(*point);
    if (!offset.ok()) {
      Fail(offset.status());
      return false;
    }
    if (read_ != nullptr) {
      read_->Cancel();
      read_.reset();
    }
    return true;
  }

  bool ScansForAccessPoints() const {
    return !closed_ && demuxer_ != nullptr && seek_map_ != nullptr &&
           video_track_id_.has_value() &&
           seek_map_->LocatesAccessPointsByScanning();
  }

  bool ResolveSeekByScanning(penumbra::MediaTime position, FastSeekSnap snap,
                             std::function<void(SeekPoint)> resolved) {
    if (!ScansForAccessPoints() || !position.is_finite() ||
        resolved == nullptr) {
      return false;
    }
    Scan scan{.target = position,
              .nearest = snap == FastSeekSnap::kNearest,
              .resolved = std::move(resolved),
              .before = std::nullopt,
              .after = std::nullopt,
              .complete = false};
    pending_seek_.reset();
    held_grants_.clear();
    if (stepping_) {
      pending_scan_ = std::move(scan);
      output_->SuppressTimedMetadata(true);
      return true;
    }
    BeginScan(std::move(scan));
    return true;
  }

  void BeginScan(Scan scan) {
    if (!Reposition(scan.target)) {
      return;
    }
    output_->SuppressTimedMetadata(true);
    scan_ = std::move(scan);
    Pump();
  }

  void ObserveScanned(Scan& scan, const penumbra::EncodedSample& sample) const {
    if (scan.complete || sample.track_id != video_track_id_ ||
        !sample.key_frame) {
      return;
    }
    const auto time =
        penumbra::ToMediaTime(sample.pts, penumbra::Rounding::kUp);
    if (!time.has_value() || !time->is_finite()) {
      return;
    }
    if (*time <= scan.target) {
      scan.before = *time;
      scan.complete = *time == scan.target;
    } else {
      scan.after = *time;
      scan.complete = true;
    }
  }

  void FinishScan() {
    if (!scan_.has_value()) {
      return;
    }
    Scan& scan = *scan_;
    SeekPoint point{.presentation_time = scan.target,
                    .decode_time = scan.target};
    const auto chosen =
        demux::ChooseAccessPoint(scan.target, scan.before, scan.after,
                                 scan.nearest, seek_map_->Duration());
    if (chosen.has_value()) {
      point = {.presentation_time = *chosen, .decode_time = *chosen};
    }
    const std::weak_ptr<Impl> weak = shared_from_this();
    runner_->PostTask([weak, generation = scan_generation_, point,
                       resolved = std::move(scan.resolved)] {
      const auto self = weak.lock();
      if (self != nullptr && !self->closed_ &&
          self->scan_generation_ == generation) {
        resolved(point);
      }
    });
  }

  void End() {
    if (scan_.has_value()) {
      scan_->complete = true;
      FinishScan();
      return;
    }
    if (ended_ || sink_ == nullptr) {
      return;
    }
    ended_ = true;
    AnnounceEndDuration();
    if (sink_ == nullptr || !ended_) {
      return;
    }
    for (const uint32_t track_id : track_ids_) {
      if (grants_[track_id] != 0 && samples_[track_id].empty() &&
          eos_sent_.insert(track_id).second) {
        sink_->OnEndOfStream(ticket_, track_id);
      }
    }
  }

  void Reject(const absl::Status& status) {
    const auto keep_alive = shared_from_this();
    if (!opened_ && !closed_ && on_rejected_ &&
        on_rejected_(status, ErrorFor(status))) {
      Close();
      return;
    }
    Fail(status);
  }

  void Fail(const absl::Status& status) {
    const auto keep_alive = shared_from_this();
    if (sink_ != nullptr && !closed_) {
      if (opened_) {
        sink_->OnSourceError(ErrorFor(status));
      } else {
        sink_->OnOpenFailed(ErrorFor(status));
      }
    }
    Close();
  }

  void Close() {
    if (closed_) {
      return;
    }
    closed_ = true;
    scan_.reset();
    pending_scan_.reset();
    detector_->Cancel();
    if (read_ != nullptr) {
      read_->Cancel();
      read_.reset();
    }
    reader_->Close();
    data_source_->Close();
    if (!stepping_) {
      demuxer_.reset();
      output_.reset();
    }
    sink_.reset();
  }

  std::shared_ptr<source::DataSource> data_source_;
  std::shared_ptr<source::BufferedReader> reader_;
  std::shared_ptr<base::SequencedTaskRunner> runner_;
  std::shared_ptr<const base::UrlRedactor> redactor_;
  std::unique_ptr<source::SourceTypeDetector> detector_;
  source::SniffHints hints_;
  std::shared_ptr<SampleSink> sink_;
  OpenRejectionHandler on_rejected_;
  std::unique_ptr<StreamOutput> output_;
  std::unique_ptr<demux::Demuxer> demuxer_;
  std::shared_ptr<const demux::SeekMap> seek_map_;
  std::shared_ptr<source::ReadRequest> read_;
  std::optional<std::pair<penumbra::SeekTicket, penumbra::MediaTime>>
      pending_seek_;
  std::optional<Scan> scan_;
  std::optional<Scan> pending_scan_;
  uint64_t scan_generation_ = 0;
  std::optional<uint32_t> audio_track_id_;
  std::optional<uint32_t> video_track_id_;
  std::optional<uint32_t> audio_input_;
  std::optional<uint32_t> video_input_;
  std::map<uint32_t, TrackRead> reads_;
  std::optional<penumbra::MediaTime> pending_restart_;
  std::optional<penumbra::MediaTime> replay_through_;
  std::vector<umbra::player::AudioTrack> audio_tracks_;
  std::vector<umbra::player::VideoTrack> video_tracks_;
  bool stepping_ = false;
  std::vector<penumbra::StreamConfig> stream_configs_;
  std::vector<uint32_t> track_ids_;
  std::set<uint32_t> eos_sent_;
  std::map<uint32_t, std::deque<penumbra::EncodedSample>> samples_;
  std::map<uint32_t, std::shared_ptr<const penumbra::StreamInfo>>
      configurations_;
  std::map<uint32_t, size_t> grants_;
  std::map<uint32_t, size_t> held_grants_;
  penumbra::SeekTicket ticket_ = 0;
  bool opened_ = false;
  bool ended_ = false;
  bool duration_announced_ = false;
  bool short_reported_ = false;
  std::optional<uint64_t> input_end_;
  penumbra::MediaTime sample_end_ = penumbra::MediaTime::Zero();
  penumbra::MediaTime run_end_ = penumbra::MediaTime::Zero();
  bool closed_ = false;
  std::shared_ptr<ProgressiveTextObserver> text_observer_;
  std::shared_ptr<const penumbra::CapabilityProvider> capabilities_;
  std::map<uint32_t, penumbra::StreamInfo> text_streams_;
  std::set<uint32_t> skipped_tracks_;
};

absl::StatusOr<std::unique_ptr<ProgressiveSource>> ProgressiveSource::Create(
    std::shared_ptr<source::DataSource> data_source,
    std::shared_ptr<base::SequencedTaskRunner> runner,
    std::shared_ptr<const base::UrlRedactor> redactor, source::SniffHints hints,
    source::BufferedReaderOptions reader_options,
    std::shared_ptr<ProgressiveTextObserver> text_observer,
    std::shared_ptr<source::BufferedReader> reader,
    std::shared_ptr<const penumbra::CapabilityProvider> capabilities) {
  if (data_source == nullptr || runner == nullptr || redactor == nullptr) {
    return absl::InvalidArgumentError(
        "progressive source dependencies must be provided");
  }
  std::shared_ptr<source::BufferedReader> shared_reader = std::move(reader);
  if (shared_reader == nullptr) {
    auto created =
        source::BufferedReader::Create(data_source, runner, reader_options);
    if (!created.ok()) {
      return created.status();
    }
    shared_reader =
        std::shared_ptr<source::BufferedReader>(std::move(*created));
  }
  auto impl = std::make_shared<Impl>(
      std::move(data_source), std::move(shared_reader), std::move(runner),
      std::move(redactor), std::move(hints), std::move(text_observer),
      std::move(capabilities));
  return std::unique_ptr<ProgressiveSource>(
      new ProgressiveSource(std::move(impl)));
}

ProgressiveSource::ProgressiveSource(std::shared_ptr<Impl> impl)
    : impl_(std::move(impl)) {}
ProgressiveSource::~ProgressiveSource() { Close(); }
void ProgressiveSource::SetOpenRejectionHandler(OpenRejectionHandler handler) {
  impl_->SetOpenRejectionHandler(std::move(handler));
}
void ProgressiveSource::Open(std::shared_ptr<SampleSink> sink) {
  impl_->Open(std::move(sink));
}
void ProgressiveSource::RequestSamples(penumbra::SeekTicket ticket,
                                       uint32_t track_id, size_t max_samples) {
  impl_->RequestSamples(ticket, track_id, max_samples);
}
SeekPoint ProgressiveSource::ResolveSeek(penumbra::MediaTime position,
                                         SeekMode mode,
                                         FastSeekSnap snap) const {
  return impl_->ResolveSeek(position, mode, snap);
}
bool ProgressiveSource::ScansForAccessPoints() const {
  return impl_->ScansForAccessPoints();
}
bool ProgressiveSource::ResolveSeekByScanning(
    penumbra::MediaTime position, FastSeekSnap snap,
    std::function<void(SeekPoint)> resolved) {
  return impl_->ResolveSeekByScanning(position, snap, std::move(resolved));
}
void ProgressiveSource::Seek(penumbra::SeekTicket ticket,
                             penumbra::MediaTime decode_position) {
  impl_->Seek(ticket, decode_position);
}
bool ProgressiveSource::SelectAudioTrack(std::string_view id) {
  return impl_->SelectTrack(id, penumbra::StreamType::kAudio);
}
bool ProgressiveSource::SelectVideoTrack(std::string_view id) {
  return impl_->SelectTrack(id, penumbra::StreamType::kVideo);
}
bool ProgressiveSource::CanRefetch() const { return impl_->CanRefetch(); }
bool ProgressiveSource::RestartTrack(penumbra::SeekTicket ticket,
                                     uint32_t track_id,
                                     const TrackRestart& window) {
  return impl_->RestartTrack(ticket, track_id, window);
}
std::string ProgressiveSource::SelectedAudioTrackId() const {
  return impl_->SelectedAudioTrackId();
}
std::string ProgressiveSource::SelectedVideoTrackId() const {
  return impl_->SelectedVideoTrackId();
}
void ProgressiveSource::Close() { impl_->Close(); }

}
