#include "umbra/pipeline/fallback_source.h"

#include <algorithm>
#include <cassert>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "absl/functional/any_invocable.h"
#include "absl/status/status.h"
#include "absl/status/statusor.h"
#include "penumbra/interface/encoded_sample.h"
#include "penumbra/interface/fallback_demuxer.h"
#include "penumbra/interface/media_time.h"
#include "penumbra/interface/port_types.h"
#include "penumbra/interface/rational.h"
#include "penumbra/interface/shared_bytes.h"
#include "penumbra/interface/stream_info.h"
#include "umbra/base/error_catalogue.h"
#include "umbra/base/error_detail.h"
#include "umbra/base/status.h"
#include "umbra/base/task_runner.h"
#include "umbra/pipeline/open_rejection.h"
#include "umbra/pipeline/sample_source.h"
#include "umbra/player/tracks.h"
#include "umbra/source/buffered_reader.h"
#include "umbra/source/data_source.h"
#include "umbra/source/read_request.h"

namespace umbra::pipeline {
namespace {

constexpr penumbra::SeekTicket kFirstDemuxerTicket = 1;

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

bool RejectsContainer(const absl::Status& status) {
  return status.code() == absl::StatusCode::kInvalidArgument ||
         status.code() == absl::StatusCode::kUnimplemented;
}

class ReaderByteSource final
    : public penumbra::FallbackByteSource,
      public std::enable_shared_from_this<ReaderByteSource> {
  struct Reply {
    std::optional<absl::StatusOr<penumbra::SharedBytes>> result;
  };

 public:
  ReaderByteSource(std::shared_ptr<source::BufferedReader> reader,
                   std::shared_ptr<base::SequencedTaskRunner> runner,
                   std::optional<uint64_t> size, bool seekable)
      : reader_(std::move(reader)),
        runner_(std::move(runner)),
        size_(size),
        seekable_(seekable) {}

  absl::StatusOr<size_t> ReadAt(uint64_t offset,
                                std::span<uint8_t> destination) override {
    const auto reply = std::make_shared<Reply>();
    const size_t wanted =
        std::min(destination.size(), source::kDefaultChunkBytes);
    const bool posted =
        runner_->PostTask([self = shared_from_this(), offset, wanted, reply] {
          self->Issue(offset, wanted, reply);
        });
    std::unique_lock lock(mutex_);
    changed_.wait(lock, [this, posted, &reply] {
      return !posted || cancelled_ || reply->result.has_value();
    });
    if (!posted || cancelled_ || !reply->result.has_value()) {
      return absl::CancelledError("the source was closed");
    }
    const absl::StatusOr<penumbra::SharedBytes>& result = *reply->result;
    if (!result.ok()) {
      return result.status();
    }
    const size_t count = std::min(result->size(), destination.size());
    if (count > 0) {
      std::memcpy(destination.data(), result->span().data(), count);
    }
    return count;
  }

  [[nodiscard]] std::optional<uint64_t> Size() const override { return size_; }
  [[nodiscard]] bool Seekable() const override { return seekable_; }

  void Cancel() {
    {
      const std::scoped_lock lock(mutex_);
      cancelled_ = true;
    }
    changed_.notify_all();
    if (request_ != nullptr) {
      request_->Cancel();
      request_.reset();
    }
    if (reader_ != nullptr) {
      reader_->Close();
      reader_.reset();
    }
  }

 private:
  void Issue(uint64_t offset, size_t size,
             const std::shared_ptr<Reply>& reply) {
    if (reader_ == nullptr) {
      return;
    }
    request_ = reader_->Read(offset, size,
                             [self = shared_from_this(), reply](
                                 absl::StatusOr<penumbra::SharedBytes> result) {
                               {
                                 const std::scoped_lock lock(self->mutex_);
                                 reply->result = std::move(result);
                               }
                               self->changed_.notify_all();
                             });
  }

  std::shared_ptr<source::BufferedReader> reader_;
  std::shared_ptr<source::ReadRequest> request_;
  const std::shared_ptr<base::SequencedTaskRunner> runner_;
  const std::optional<uint64_t> size_;
  const bool seekable_;
  std::mutex mutex_;
  std::condition_variable changed_;
  bool cancelled_ = false;
};

class FallbackSource final : public SampleSource {
  class Impl;

  class Relay final : public penumbra::FallbackDemuxerCallbacks {
   public:
    Relay(std::shared_ptr<base::SequencedTaskRunner> runner,
          std::weak_ptr<Impl> impl)
        : runner_(std::move(runner)), impl_(std::move(impl)) {}

    absl::Status OnOpen(penumbra::FallbackDemuxerInfo info) override {
      return Post([info = std::move(info)](Impl& impl) { impl.OnOpen(info); });
    }
    absl::Status OnSamples(
        penumbra::SeekTicket ticket, uint32_t track_id,
        std::vector<penumbra::EncodedSample> samples) override {
      return Post(
          [ticket, track_id, samples = std::move(samples)](Impl& impl) mutable {
            impl.OnSamples(ticket, track_id, std::move(samples));
          });
    }
    absl::Status OnEndOfStream(penumbra::SeekTicket ticket,
                               uint32_t track_id) override {
      return Post([ticket, track_id](Impl& impl) {
        impl.OnEndOfStream(ticket, track_id);
      });
    }
    absl::Status OnError(absl::Status error) override {
      return Post([error = std::move(error)](Impl& impl) { impl.Fail(error); });
    }

   private:
    absl::Status Post(absl::AnyInvocable<void(Impl&) &&> call) {
      const bool posted =
          runner_->PostTask([impl = impl_, call = std::move(call)]() mutable {
            if (const auto self = impl.lock()) {
              std::move(call)(*self);
            }
          });
      return posted ? absl::OkStatus()
                    : absl::UnavailableError("the control sequence stopped");
    }

    std::shared_ptr<base::SequencedTaskRunner> runner_;
    std::weak_ptr<Impl> impl_;
  };

  class Impl final : public std::enable_shared_from_this<Impl> {
    struct Track {
      std::shared_ptr<const penumbra::StreamInfo> info;
      size_t wanted = 0;
      bool granted = false;
      bool ended = false;
    };

   public:
    Impl(std::shared_ptr<penumbra::FallbackDemuxerProvider> provider,
         std::shared_ptr<base::SequencedTaskRunner> runner,
         std::shared_ptr<source::DataSource> data_source,
         std::shared_ptr<source::BufferedReader> reader, std::string name_hint,
         OpenRejectionHandler on_rejected)
        : provider_(std::move(provider)),
          runner_(std::move(runner)),
          data_source_(std::move(data_source)),
          reader_(std::move(reader)),
          name_hint_(std::move(name_hint)),
          on_rejected_(std::move(on_rejected)) {}

    void Open(std::shared_ptr<SampleSink> sink) {
      if (closed_) {
        return;
      }
      sink_ = std::move(sink);
      if (reader_ == nullptr) {
        auto created =
            source::BufferedReader::Create(data_source_, runner_, {});
        if (!created.ok()) {
          Fail(created.status());
          return;
        }
        reader_ = std::shared_ptr<source::BufferedReader>(std::move(*created));
      }
      bytes_ = std::make_shared<ReaderByteSource>(
          std::move(reader_), runner_, data_source_->Info().size,
          data_source_->Info().seekable);
      auto opened = provider_->OpenFallbackDemuxer(
          {.initial_ticket = kFirstDemuxerTicket, .name_hint = name_hint_},
          bytes_, std::make_shared<Relay>(runner_, weak_from_this()));
      if (!opened.ok()) {
        Fail(opened.status());
        return;
      }
      demuxer_ = std::move(*opened);
    }

    void OnOpen(const penumbra::FallbackDemuxerInfo& info) {
      if (closed_ || opened_ || sink_ == nullptr) {
        return;
      }
      SourceDescription description;
      for (const penumbra::StreamInfo& stream : info.streams) {
        if (stream.codec == penumbra::CodecId::kUnknown ||
            stream.type() == penumbra::StreamType::kText) {
          continue;
        }
        const bool video = stream.type() == penumbra::StreamType::kVideo;
        std::string& selected = video ? video_id_ : audio_id_;
        if (!selected.empty()) {
          continue;
        }
        selected = std::to_string(stream.track_id);
        AddTrack(stream, description);
      }
      if (tracks_.empty()) {
        Fail(absl::UnimplementedError("no stream has a supported codec"));
        return;
      }
      seekable_ = info.seekable;
      if (info.duration.is_finite() &&
          info.duration > penumbra::TimeDelta::FromMicroseconds(0)) {
        description.duration = penumbra::MediaTime::FromMicroseconds(
            info.duration.InMicroseconds());
        duration_announced_ = true;
      }
      description.seekable_on_resume = seekable_;
      if (seekable_ && duration_announced_) {
        description.seekable_range = SeekableRange{
            .start = penumbra::MediaTime::Zero(), .end = description.duration};
      }
      opened_ = true;
      sink_->OnOpened(std::move(description));
    }

    void RequestSamples(penumbra::SeekTicket ticket, uint32_t track_id,
                        size_t max_samples) {
      const auto found = tracks_.find(track_id);
      if (closed_ || !opened_ || found == tracks_.end()) {
        return;
      }
      ticket_ = ticket;
      Track& track = found->second;
      if (track.ended) {
        if (sink_ != nullptr) {
          sink_->OnEndOfStream(ticket_, track_id);
        }
        return;
      }
      track.wanted += max_samples;
      Grant(track_id, track);
    }

    void OnSamples(penumbra::SeekTicket ticket, uint32_t track_id,
                   std::vector<penumbra::EncodedSample> samples) {
      const auto found = tracks_.find(track_id);
      if (closed_ || sink_ == nullptr || ticket != demuxer_ticket_ ||
          found == tracks_.end()) {
        return;
      }
      Track& track = found->second;
      track.granted = false;
      track.wanted -= std::min(track.wanted, samples.size());
      for (penumbra::EncodedSample& sample : samples) {
        if (sample.config_change != nullptr) {
          track.info = sample.config_change;
        }
        sample.config_change = track.info;
        ObserveEnd(sample);
      }
      const auto keep_alive = shared_from_this();
      sink_->OnSamples(ticket_, track_id, std::move(samples));
      if (!closed_) {
        Grant(track_id, track);
      }
    }

    void OnEndOfStream(penumbra::SeekTicket ticket, uint32_t track_id) {
      const auto found = tracks_.find(track_id);
      if (closed_ || sink_ == nullptr || ticket != demuxer_ticket_ ||
          found == tracks_.end()) {
        return;
      }
      found->second.granted = false;
      found->second.ended = true;
      found->second.wanted = 0;
      const auto keep_alive = shared_from_this();
      AnnounceEndDuration();
      if (!closed_ && sink_ != nullptr) {
        sink_->OnEndOfStream(ticket_, track_id);
      }
    }

    void Seek(penumbra::SeekTicket ticket, penumbra::MediaTime position) {
      if (closed_ || !opened_ || demuxer_ == nullptr) {
        return;
      }
      if (!seekable_) {
        if (position > penumbra::MediaTime::Zero() || delivered_) {
          Fail(absl::OutOfRangeError("the source cannot seek"));
          return;
        }
        ticket_ = ticket;
        return;
      }
      const absl::Status status = demuxer_->Seek(++demuxer_ticket_, position);
      if (!status.ok()) {
        Fail(status);
        return;
      }
      ticket_ = ticket;
      for (auto& [id, track] : tracks_) {
        track.wanted = 0;
        track.granted = false;
        track.ended = false;
      }
    }

    void Fail(const absl::Status& status) {
      if (closed_) {
        return;
      }
      const auto keep_alive = shared_from_this();
      const base::ErrorDetail detail = ErrorFor(status);
      if (sink_ != nullptr) {
        if (opened_) {
          sink_->OnSourceError(detail);
        } else if (!on_rejected_ || !RejectsContainer(status) ||
                   !on_rejected_(status, detail)) {
          sink_->OnOpenFailed(detail);
        }
      }
      Close();
    }

    void Close() {
      if (closed_) {
        return;
      }
      closed_ = true;
      if (bytes_ != nullptr) {
        bytes_->Cancel();
      }
      if (demuxer_ != nullptr) {
        static_cast<void>(demuxer_->Stop());
        demuxer_.reset();
      }
      if (reader_ != nullptr) {
        reader_->Close();
        reader_.reset();
      }
      data_source_->Close();
      sink_.reset();
    }

    [[nodiscard]] const std::string& AudioId() const { return audio_id_; }
    [[nodiscard]] const std::string& VideoId() const { return video_id_; }

   private:
    void AddTrack(const penumbra::StreamInfo& stream,
                  SourceDescription& description) {
      std::string id = std::to_string(stream.track_id);
      std::string language =
          stream.language == "und" ? std::string{} : stream.language;
      if (const auto* format =
              std::get_if<penumbra::VideoInfo>(&stream.format)) {
        description.video_tracks.push_back(
            {.id = std::move(id),
             .kind = umbra::player::VideoTrackKind::kMain,
             .label = {},
             .language = std::move(language),
             .selected = true,
             .height = penumbra::UprightHeight(*format) > 0
                           ? penumbra::UprightHeight(*format)
                           : format->coded_height,
             .bitrate_bps = 0,
             .codec = stream.codec_string});
      } else {
        description.audio_tracks.push_back(
            {.id = std::move(id),
             .kind = umbra::player::AudioTrackKind::kMain,
             .label = {},
             .language = std::move(language),
             .enabled = true});
      }
      description.streams.push_back(
          {.info = stream,
           .encryption_scheme = std::nullopt,
           .output_mode = penumbra::OutputMode::kTexture});
      tracks_[stream.track_id] =
          Track{.info = std::make_shared<const penumbra::StreamInfo>(stream),
                .wanted = 0,
                .granted = false,
                .ended = false};
    }

    void Grant(uint32_t track_id, Track& track) {
      if (demuxer_ == nullptr || track.granted || track.ended ||
          track.wanted == 0) {
        return;
      }
      track.granted = true;
      const absl::Status status =
          demuxer_->RequestSamples(demuxer_ticket_, track_id, track.wanted);
      if (!status.ok()) {
        Fail(status);
      }
    }

    void ObserveEnd(const penumbra::EncodedSample& sample) {
      delivered_ = true;
      const auto start =
          penumbra::ToMediaTime(sample.pts, penumbra::Rounding::kUp);
      const auto length =
          penumbra::ToTimeDelta(sample.duration, penumbra::Rounding::kUp);
      if (!start.has_value() || !start->is_finite()) {
        return;
      }
      const penumbra::MediaTime end =
          length.has_value() && length->is_finite() ? *start + *length : *start;
      if (end.is_finite()) {
        sample_end_ = std::max(sample_end_, end);
      }
    }

    void AnnounceEndDuration() {
      const bool all_ended = std::ranges::all_of(
          tracks_, [](const auto& entry) { return entry.second.ended; });
      if (!all_ended || duration_announced_ || sink_ == nullptr ||
          sample_end_ <= penumbra::MediaTime::Zero()) {
        return;
      }
      duration_announced_ = true;
      sink_->OnDurationChanged(sample_end_);
      if (sink_ != nullptr && seekable_) {
        sink_->OnSeekableRangeChanged(SeekableRange{
            .start = penumbra::MediaTime::Zero(), .end = sample_end_});
      }
    }

    std::shared_ptr<penumbra::FallbackDemuxerProvider> provider_;
    std::shared_ptr<base::SequencedTaskRunner> runner_;
    std::shared_ptr<source::DataSource> data_source_;
    std::shared_ptr<source::BufferedReader> reader_;
    std::string name_hint_;
    OpenRejectionHandler on_rejected_;
    std::shared_ptr<ReaderByteSource> bytes_;
    std::unique_ptr<penumbra::FallbackDemuxer> demuxer_;
    std::shared_ptr<SampleSink> sink_;
    std::map<uint32_t, Track> tracks_;
    std::string audio_id_;
    std::string video_id_;
    penumbra::SeekTicket ticket_ = 0;
    penumbra::SeekTicket demuxer_ticket_ = kFirstDemuxerTicket;
    penumbra::MediaTime sample_end_ = penumbra::MediaTime::Zero();
    bool seekable_ = false;
    bool opened_ = false;
    bool delivered_ = false;
    bool duration_announced_ = false;
    bool closed_ = false;
  };

 public:
  FallbackSource(std::shared_ptr<penumbra::FallbackDemuxerProvider> provider,
                 std::shared_ptr<base::SequencedTaskRunner> runner,
                 std::shared_ptr<source::DataSource> data_source,
                 std::shared_ptr<source::BufferedReader> reader,
                 std::string name_hint, OpenRejectionHandler on_rejected)
      : impl_(std::make_shared<Impl>(
            std::move(provider), std::move(runner), std::move(data_source),
            std::move(reader), std::move(name_hint), std::move(on_rejected))) {}
  FallbackSource(const FallbackSource&) = delete;
  FallbackSource& operator=(const FallbackSource&) = delete;
  ~FallbackSource() override { impl_->Close(); }

  void Open(std::shared_ptr<SampleSink> sink) override {
    impl_->Open(std::move(sink));
  }
  void RequestSamples(penumbra::SeekTicket ticket, uint32_t track_id,
                      size_t max_samples) override {
    impl_->RequestSamples(ticket, track_id, max_samples);
  }
  [[nodiscard]] SeekPoint ResolveSeek(penumbra::MediaTime position,
                                      SeekMode mode,
                                      FastSeekSnap snap) const override {
    static_cast<void>(mode);
    static_cast<void>(snap);
    return {.presentation_time = position, .decode_time = position};
  }
  void Seek(penumbra::SeekTicket ticket,
            penumbra::MediaTime decode_position) override {
    impl_->Seek(ticket, decode_position);
  }
  [[nodiscard]] bool SelectAudioTrack(std::string_view id) override {
    return !id.empty() && id == impl_->AudioId();
  }
  [[nodiscard]] bool SelectVideoTrack(std::string_view id) override {
    return !id.empty() && id == impl_->VideoId();
  }
  [[nodiscard]] bool CanRefetch() const override { return false; }
  [[nodiscard]] std::string SelectedAudioTrackId() const override {
    return impl_->AudioId();
  }
  [[nodiscard]] std::string SelectedVideoTrackId() const override {
    return impl_->VideoId();
  }
  void Close() override { impl_->Close(); }

 private:
  std::shared_ptr<Impl> impl_;
};

class PortFallbackSlot final : public FallbackSlot {
 public:
  PortFallbackSlot(std::shared_ptr<penumbra::FallbackDemuxerProvider> provider,
                   std::shared_ptr<base::SequencedTaskRunner> runner)
      : provider_(std::move(provider)), runner_(std::move(runner)) {}

  [[nodiscard]] bool Accepts(std::span<const uint8_t> window,
                             std::string_view name_hint) const override {
    const auto probe = provider_->ProbeFallbackDemuxer(window, name_hint);
    return probe.ok() && probe->supported;
  }

  [[nodiscard]] std::unique_ptr<SampleSource> CreateSource(
      std::shared_ptr<source::DataSource> data_source,
      std::shared_ptr<source::BufferedReader> reader, std::string name_hint,
      OpenRejectionHandler on_rejected) override {
    return std::make_unique<FallbackSource>(
        provider_, runner_, std::move(data_source), std::move(reader),
        std::move(name_hint), std::move(on_rejected));
  }

 private:
  std::shared_ptr<penumbra::FallbackDemuxerProvider> provider_;
  std::shared_ptr<base::SequencedTaskRunner> runner_;
};

}

std::shared_ptr<FallbackSlot> CreateFallbackSlot(
    std::shared_ptr<penumbra::FallbackDemuxerProvider> provider,
    std::shared_ptr<base::SequencedTaskRunner> runner) {
  if (provider == nullptr || runner == nullptr) {
    return nullptr;
  }
  return std::make_shared<PortFallbackSlot>(std::move(provider),
                                            std::move(runner));
}

}
