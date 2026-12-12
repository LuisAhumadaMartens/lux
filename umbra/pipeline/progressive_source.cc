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
#include <utility>
#include <vector>

#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra/interface/stream_info.h"
#include "umbra/base/error_catalogue.h"
#include "umbra/base/error_detail.h"
#include "umbra/base/task_runner.h"
#include "umbra/base/url_redactor.h"
#include "umbra/demux/demuxer.h"
#include "umbra/demux/progressive_demuxer_registry.h"
#include "umbra/pipeline/sample_source.h"
#include "umbra/source/buffered_reader.h"
#include "umbra/source/data_source.h"
#include "umbra/source/read_request.h"
#include "umbra/source/source_type.h"
#include "umbra/source/source_type_detector.h"

namespace umbra::pipeline {
namespace {

base::ErrorDetail ErrorFor(const absl::Status& status) {
  const base::ErrorCode code =
      status.code() == absl::StatusCode::kInvalidArgument ||
              status.code() == absl::StatusCode::kFailedPrecondition
          ? base::ErrorCode::kMediaCorrupt
          : base::ErrorCode::kSourceReadFailed;
  const base::ErrorCatalogueEntry* entry = base::FindError(code);
  assert(entry != nullptr);
  return {code,
          entry->category,
          entry->severity,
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
       std::shared_ptr<ProgressiveTextObserver> text_observer)
      : data_source_(std::move(data_source)),
        reader_(std::move(reader)),
        runner_(std::move(runner)),
        redactor_(std::move(redactor)),
        detector_(std::make_unique<source::SourceTypeDetector>(reader_.get(),
                                                               redactor_)),
        hints_(std::move(hints)),
        text_observer_(std::move(text_observer)) {}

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
          MaybeOpen();
        },
        [this](penumbra::EncodedSample sample) {
          const uint32_t track_id = sample.track_id;
          const auto text_stream = text_streams_.find(track_id);
          if (text_stream != text_streams_.end() && text_observer_ != nullptr) {
            if (!scan_.has_value()) {
              text_observer_->OnTextSample(text_stream->second,
                                           std::move(sample));
            }
            return;
          }
          if (sample.config_change != nullptr) {
            configurations_[track_id] = sample.config_change;
          }
          if (scan_.has_value()) {
            ObserveScanned(*scan_, sample);
            return;
          }
          if (const auto stated = configurations_.find(track_id);
              stated != configurations_.end()) {
            sample.config_change = stated->second;
          }
          samples_[track_id].push_back(std::move(sample));
          Deliver(track_id);
        },
        text_observer_);
    auto created = demux::CreateProgressiveDemuxer(result->type, *output_);
    if (!created.ok()) {
      Fail(created.status());
      return;
    }
    demuxer_ = std::move(*created);
    demuxer_->SetSourceInfo(data_source_->Info().size,
                            data_source_->Info().seekable);
    Pump();
  }

  void OnStreams(std::vector<penumbra::StreamInfo> streams) {
    stream_configs_.clear();
    text_streams_.clear();
    video_track_id_.reset();
    if (text_observer_ != nullptr) {
      text_observer_->OnTextStreams(streams);
    }
    for (penumbra::StreamInfo& stream : streams) {
      if (stream.type() == penumbra::StreamType::kText) {
        text_streams_.emplace(stream.track_id, stream);
        continue;
      }
      track_ids_.push_back(stream.track_id);
      if (stream.type() == penumbra::StreamType::kVideo &&
          !video_track_id_.has_value()) {
        video_track_id_ = stream.track_id;
      }
      configurations_[stream.track_id] =
          std::make_shared<const penumbra::StreamInfo>(stream);
      stream_configs_.push_back(
          {.info = std::move(stream),
           .encryption_scheme = std::nullopt,
           .output_mode = penumbra::OutputMode::kTexture});
    }
    MaybeOpen();
  }

  void MaybeOpen() {
    if (opened_ || stream_configs_.empty() || seek_map_ == nullptr ||
        sink_ == nullptr) {
      return;
    }
    SourceDescription description;
    description.streams = std::move(stream_configs_);
    if (seek_map_->Duration().is_finite()) {
      description.duration = penumbra::MediaTime::FromMicroseconds(
          seek_map_->Duration().InMicroseconds());
    }
    if (seek_map_->IsSeekable() && description.duration.is_finite()) {
      description.seekable_range = SeekableRange{
          .start = penumbra::MediaTime::Zero(), .end = description.duration};
    }
    opened_ = true;
    sink_->OnOpened(std::move(description));
  }

  bool HandleStepInterruption() {
    if (closed_) {
      demuxer_.reset();
      output_.reset();
      return true;
    }
    if (pending_scan_.has_value()) {
      Scan scan = std::move(*pending_scan_);
      pending_scan_.reset();
      BeginScan(std::move(scan));
      return true;
    }
    if (!pending_seek_.has_value()) {
      return false;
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
      auto step = demuxer_->Step();
      stepping_ = false;
      if (HandleStepInterruption()) {
        return;
      }
      if (!step.ok()) {
        Fail(step.status());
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

  void Read(uint64_t offset, size_t size) {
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
          self->demuxer_->EndOfInput();
        } else {
          const absl::Status status = self->demuxer_->Append(offset, *result);
          if (!status.ok()) {
            self->Fail(status);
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
      pending_seek_ = std::make_pair(ticket, position);
      output_->SuppressTimedMetadata(true);
      return;
    }
    if (Reposition(position)) {
      ticket_ = ticket;
      Pump();
    }
  }

  bool Reposition(penumbra::MediaTime position) {
    ++scan_generation_;
    scan_.reset();
    output_->SuppressTimedMetadata(false);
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
    ended_ = false;
    samples_.clear();
    grants_.clear();
    eos_sent_.clear();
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
    for (const uint32_t track_id : track_ids_) {
      if (grants_[track_id] != 0 && samples_[track_id].empty() &&
          eos_sent_.insert(track_id).second) {
        sink_->OnEndOfStream(ticket_, track_id);
      }
    }
  }

  void Fail(const absl::Status& status) {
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
  std::unique_ptr<StreamOutput> output_;
  std::unique_ptr<demux::Demuxer> demuxer_;
  std::shared_ptr<const demux::SeekMap> seek_map_;
  std::shared_ptr<source::ReadRequest> read_;
  std::optional<std::pair<penumbra::SeekTicket, penumbra::MediaTime>>
      pending_seek_;
  std::optional<Scan> scan_;
  std::optional<Scan> pending_scan_;
  uint64_t scan_generation_ = 0;
  std::optional<uint32_t> video_track_id_;
  bool stepping_ = false;
  std::vector<penumbra::StreamConfig> stream_configs_;
  std::vector<uint32_t> track_ids_;
  std::set<uint32_t> eos_sent_;
  std::map<uint32_t, std::deque<penumbra::EncodedSample>> samples_;
  std::map<uint32_t, std::shared_ptr<const penumbra::StreamInfo>>
      configurations_;
  std::map<uint32_t, size_t> grants_;
  penumbra::SeekTicket ticket_ = 0;
  bool opened_ = false;
  bool ended_ = false;
  bool closed_ = false;
  std::shared_ptr<ProgressiveTextObserver> text_observer_;
  std::map<uint32_t, penumbra::StreamInfo> text_streams_;
};

absl::StatusOr<std::unique_ptr<ProgressiveSource>> ProgressiveSource::Create(
    std::shared_ptr<source::DataSource> data_source,
    std::shared_ptr<base::SequencedTaskRunner> runner,
    std::shared_ptr<const base::UrlRedactor> redactor, source::SniffHints hints,
    source::BufferedReaderOptions reader_options,
    std::shared_ptr<ProgressiveTextObserver> text_observer) {
  if (data_source == nullptr || runner == nullptr || redactor == nullptr) {
    return absl::InvalidArgumentError(
        "progressive source dependencies must be provided");
  }
  auto reader =
      source::BufferedReader::Create(data_source, runner, reader_options);
  if (!reader.ok()) {
    return reader.status();
  }
  auto shared_reader =
      std::shared_ptr<source::BufferedReader>(std::move(*reader));
  auto impl = std::make_shared<Impl>(
      std::move(data_source), std::move(shared_reader), std::move(runner),
      std::move(redactor), std::move(hints), std::move(text_observer));
  return std::unique_ptr<ProgressiveSource>(
      new ProgressiveSource(std::move(impl)));
}

ProgressiveSource::ProgressiveSource(std::shared_ptr<Impl> impl)
    : impl_(std::move(impl)) {}
ProgressiveSource::~ProgressiveSource() { Close(); }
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
void ProgressiveSource::Close() { impl_->Close(); }

}
